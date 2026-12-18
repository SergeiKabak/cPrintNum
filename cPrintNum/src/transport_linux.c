/* transport_linux.c — Linux transport for PrintNum TSPL (libusb-1.0). */
#include "transport.h"

#include <libusb-1.0/libusb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PN_USB_TIMEOUT_MS 5000
#define PN_USB_WRITE_CHUNK 4096

static char g_last_error[256];
static int g_inited = 0;

static void set_error(const char *msg) {
    if (!msg) msg = "";
    snprintf(g_last_error, sizeof(g_last_error), "%s", msg);
}

static void set_libusb_error(const char *prefix, int rc) {
    const char *name = libusb_error_name(rc);
    snprintf(g_last_error, sizeof(g_last_error), "%s: %s (%d)",
             prefix, name ? name : "libusb error", rc);
}

void transport_init(void) {
    if (!g_inited) {
        int rc = libusb_init(NULL);
        if (rc == 0) g_inited = 1;
    }
}

void transport_shutdown(void) {
    if (g_inited) {
        libusb_exit(NULL);
        g_inited = 0;
    }
}

const char *transport_last_error(void) {
    return g_last_error;
}

/* Returns interface number with a bulk OUT endpoint for printer-class device,
 * or -1 if the device is not a USB printer. endpoint/alt are filled. */
static int find_printer_interface(libusb_device *dev, int *out_iface,
                                  unsigned char *out_ep, int *out_alt) {
    struct libusb_config_descriptor *cfg = NULL;
    int rc = libusb_get_active_config_descriptor(dev, &cfg);
    if (rc != 0 || !cfg) {
        rc = libusb_get_config_descriptor(dev, 0, &cfg);
    }
    if (rc != 0 || !cfg) return -1;

    int found = -1;
    for (int i = 0; i < cfg->bNumInterfaces && found < 0; i++) {
        const struct libusb_interface *iface = &cfg->interface[i];
        for (int s = 0; s < iface->num_altsetting; s++) {
            const struct libusb_interface_descriptor *al = &iface->altsetting[s];
            /* Standard printer class (7); some thermal printers use vendor
             * specific class 0xFF with subclass 1. Only accept class 7 here
             * to avoid claiming arbitrary USB devices. */
            if (al->bInterfaceClass != LIBUSB_CLASS_PRINTER) continue;
            for (int e = 0; e < al->bNumEndpoints; e++) {
                const struct libusb_endpoint_descriptor *ep = &al->endpoint[e];
                int is_out = (ep->bEndpointAddress & LIBUSB_ENDPOINT_DIR_MASK) ==
                             LIBUSB_ENDPOINT_OUT;
                int is_bulk = (ep->bmAttributes & LIBUSB_TRANSFER_TYPE_MASK) ==
                              LIBUSB_TRANSFER_TYPE_BULK;
                if (is_out && is_bulk) {
                    if (out_iface) *out_iface = i;
                    if (out_ep) *out_ep = ep->bEndpointAddress;
                    if (out_alt) *out_alt = s;
                    found = i;
                    break;
                }
            }
            if (found >= 0) break;
        }
    }
    libusb_free_config_descriptor(cfg);
    return found;
}

static void device_id_string(libusb_device *dev, libusb_device_handle *h,
                             const struct libusb_device_descriptor *desc,
                             char *out, size_t out_len) {
    char serial[128] = "";
    if (h && desc->iSerialNumber) {
        if (libusb_get_string_descriptor_ascii(h, desc->iSerialNumber,
                                               (unsigned char *)serial,
                                               sizeof(serial)) < 0) {
            serial[0] = 0;
        }
    }
    if (serial[0]) {
        snprintf(out, out_len, "usb:%04x:%04x:%s", desc->idVendor,
                 desc->idProduct, serial);
    } else {
        snprintf(out, out_len, "usb:%04x:%04x:bus%d_addr%d",
                 desc->idVendor, desc->idProduct,
                 libusb_get_bus_number(dev), libusb_get_device_address(dev));
    }
}

static void device_name(libusb_device_handle *h,
                        const struct libusb_device_descriptor *desc,
                        char *out, size_t out_len) {
    char prod[128] = "";
    if (h && desc->iProduct) {
        if (libusb_get_string_descriptor_ascii(h, desc->iProduct,
                                               (unsigned char *)prod,
                                               sizeof(prod)) < 0) {
            prod[0] = 0;
        }
    }
    if (prod[0]) snprintf(out, out_len, "%s", prod);
    else snprintf(out, out_len, "USB Printer %04x:%04x", desc->idVendor,
                  desc->idProduct);
}

int transport_list_printers(PrinterDevice *out_list, int max_count) {
    if (!out_list || max_count <= 0) return 0;
    transport_init();

    libusb_device **devs = NULL;
    ssize_t cnt = libusb_get_device_list(NULL, &devs);
    if (cnt < 0) {
        set_libusb_error("get device list", (int)cnt);
        return -1;
    }

    int found = 0;
    for (ssize_t i = 0; i < cnt && found < max_count; i++) {
        libusb_device *dev = devs[i];
        int iface = -1;
        unsigned char ep = 0;
        int alt = 0;
        if (find_printer_interface(dev, &iface, &ep, &alt) < 0) continue;

        struct libusb_device_descriptor desc;
        if (libusb_get_device_descriptor(dev, &desc) != 0) continue;

        libusb_device_handle *h = NULL;
        int rc = libusb_open(dev, &h);
        if (rc != 0) h = NULL;

        PrinterDevice *pd = &out_list[found];
        memset(pd, 0, sizeof(*pd));
        device_id_string(dev, h, &desc, pd->id, sizeof(pd->id));
        device_name(h, &desc, pd->name, sizeof(pd->name));
        if (h) libusb_close(h);
        found++;
    }
    libusb_free_device_list(devs, 1);
    return found;
}

static int parse_device_id(const char *id, unsigned *vid, unsigned *pid,
                           char *rest, size_t rest_len) {
    if (!id || strncmp(id, "usb:", 4) != 0) return 0;
    unsigned v = 0, p = 0;
    char tmp[256] = "";
    int n = sscanf(id + 4, "%4x:%4x:%255s", &v, &p, tmp);
    if (n < 2) return 0;
    *vid = v;
    *pid = p;
    if (rest && rest_len) {
        if (n >= 3) snprintf(rest, rest_len, "%s", tmp);
        else rest[0] = 0;
    }
    return 1;
}

static int device_matches(libusb_device *dev, libusb_device_handle *h,
                          const struct libusb_device_descriptor *desc,
                          unsigned vid, unsigned pid, const char *want_rest) {
    if (desc->idVendor != vid || desc->idProduct != pid) return 0;
    if (!want_rest || !want_rest[0]) return 1;
    char idbuf[256];
    device_id_string(dev, h, desc, idbuf, sizeof(idbuf));
    const char *rest = strchr(idbuf + 4, ':');
    if (rest) rest = strchr(rest + 1, ':');
    if (rest) rest++;
    if (rest && strcmp(rest, want_rest) == 0) return 1;
    /* Also accept bus/addr form even if a serial was present. */
    char busy[64];
    snprintf(busy, sizeof(busy), "bus%d_addr%d", libusb_get_bus_number(dev),
             libusb_get_device_address(dev));
    return strcmp(busy, want_rest) == 0;
}

int transport_send_raw(const char *device_id, const uint8_t *data, size_t len) {
    if (!data || len == 0) {
        set_error("empty data");
        return -1;
    }
    transport_init();

    char id[256];
    if (!device_id || !device_id[0]) {
        PrinterDevice list[1];
        int n = transport_list_printers(list, 1);
        if (n <= 0) {
            if (n < 0 && g_last_error[0]) return -1;
            set_error("no USB printer found");
            return -1;
        }
        snprintf(id, sizeof(id), "%s", list[0].id);
    } else {
        snprintf(id, sizeof(id), "%s", device_id);
    }

    unsigned vid = 0, pid = 0;
    char rest[256] = "";
    if (!parse_device_id(id, &vid, &pid, rest, sizeof(rest))) {
        set_error("unsupported device id (expected usb:VID:PID:...)");
        return -1;
    }

    libusb_device **devs = NULL;
    ssize_t cnt = libusb_get_device_list(NULL, &devs);
    if (cnt < 0) {
        set_libusb_error("get device list", (int)cnt);
        return -1;
    }

    libusb_device *target = NULL;
    struct libusb_device_descriptor target_desc;
    memset(&target_desc, 0, sizeof(target_desc));
    for (ssize_t i = 0; i < cnt; i++) {
        struct libusb_device_descriptor desc;
        if (libusb_get_device_descriptor(devs[i], &desc) != 0) continue;
        if (desc.idVendor != vid || desc.idProduct != pid) continue;
        libusb_device_handle *tmp = NULL;
        int opened = (libusb_open(devs[i], &tmp) == 0);
        int ok = device_matches(devs[i], opened ? tmp : NULL, &desc,
                                vid, pid, rest);
        if (ok) {
            target = devs[i];
            target_desc = desc;
            /* keep tmp? close and reopen below for simplicity */
        }
        if (opened && tmp) libusb_close(tmp);
        if (target) break;
    }
    if (!target) {
        libusb_free_device_list(devs, 1);
        set_error("USB printer not found");
        return -1;
    }

    int iface = -1, alt = 0;
    unsigned char ep = 0;
    if (find_printer_interface(target, &iface, &ep, &alt) < 0) {
        libusb_free_device_list(devs, 1);
        set_error("printer interface with bulk OUT endpoint not found");
        return -1;
    }

    libusb_device_handle *h = NULL;
    int rc = libusb_open(target, &h);
    if (rc != 0 || !h) {
        libusb_free_device_list(devs, 1);
        set_libusb_error("open USB device", rc);
        return -1;
    }
    /* Allow detaching usblp kernel driver automatically (libusb >= 1.0.9). */
    (void)libusb_set_auto_detach_kernel_driver(h, 1);
    rc = libusb_claim_interface(h, iface);
    if (rc == LIBUSB_ERROR_BUSY) {
        (void)libusb_detach_kernel_driver(h, iface);
        rc = libusb_claim_interface(h, iface);
    }
    if (rc != 0) {
        libusb_close(h);
        libusb_free_device_list(devs, 1);
        set_libusb_error("claim interface (check permissions/udev rules)", rc);
        return -1;
    }
    if (alt != 0) {
        rc = libusb_set_interface_alt_setting(h, iface, alt);
        if (rc != 0) {
            (void)libusb_release_interface(h, iface);
            libusb_close(h);
            libusb_free_device_list(devs, 1);
            set_libusb_error("set alternate setting", rc);
            return -1;
        }
    }

    size_t off = 0;
    int ok = 0;
    while (off < len) {
        int chunk = (int)(len - off);
        if (chunk > PN_USB_WRITE_CHUNK) chunk = PN_USB_WRITE_CHUNK;
        int transferred = 0;
        rc = libusb_bulk_transfer(h, ep, (unsigned char *)data + off,
                                  chunk, &transferred, PN_USB_TIMEOUT_MS);
        if (rc != 0) {
            set_libusb_error("bulk transfer", rc);
            break;
        }
        if (transferred <= 0) {
            set_error("bulk transfer: no bytes written");
            break;
        }
        off += (size_t)transferred;
        if (off >= len) { ok = 1; break; }
    }

    (void)libusb_release_interface(h, iface);
    libusb_close(h);
    libusb_free_device_list(devs, 1);
    (void)target_desc;
    return ok ? 0 : -1;
}
