/* transport_mac.c — macOS-транспорт для PrintNum (IOKit USB + CUPS RAW). */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/usb/IOUSBLib.h>
#include <cups/cups.h>
#include <Availability.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "transport.h"

/* На macOS 12+ kIOMasterPortDefault объявлен устаревшим. */
#if defined(MAC_OS_VERSION_12_0) && defined(__MAC_OS_X_VERSION_MAX_ALLOWED) && \
    __MAC_OS_X_VERSION_MAX_ALLOWED >= MAC_OS_VERSION_12_0
#define PN_IO_MAIN_PORT kIOMainPortDefault
#else
#define PN_IO_MAIN_PORT kIOMasterPortDefault
#endif

static char g_last_error[512] = "";

static void err_clear(void)
{
    g_last_error[0] = '\0';
}

static void err_set(const char *msg)
{
    if (!msg) {
        msg = "unknown error";
    }
    snprintf(g_last_error, sizeof(g_last_error), "%s", msg);
}

static void err_set_io(const char *what, kern_return_t kr)
{
    snprintf(g_last_error, sizeof(g_last_error), "%s: IOKit error 0x%08x",
             what, (unsigned int)kr);
}

static int ascii_strcasecmp(const char *a, const char *b)
{
    unsigned char ca, cb;
    while (*a && *b) {
        ca = (unsigned char)*a++;
        cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) {
            return (int)ca - (int)cb;
        }
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static int starts_with(const char *s, const char *prefix)
{
    if (!s || !prefix) {
        return 0;
    }
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

static int add_device(PrinterDevice *out_list, int max_count, int count,
                      const char *id, const char *name)
{
    int i;

    if (!out_list || max_count <= 0 || count >= max_count) {
        return count;
    }
    if (!id || !*id) {
        return count;
    }
    for (i = 0; i < count; i++) {
        if (ascii_strcasecmp(out_list[i].id, id) == 0) {
            return count;
        }
        if (name && *name && ascii_strcasecmp(out_list[i].name, name) == 0) {
            return count;
        }
    }
    if (strlen(id) >= sizeof(out_list[count].id)) {
        return count;
    }
    snprintf(out_list[count].id, sizeof(out_list[count].id), "%s", id);
    snprintf(out_list[count].name, sizeof(out_list[count].name), "%s",
             (name && *name) ? name : id);
    return count + 1;
}

/* ---------- IOKit USB ---------- */

/* Создаёт IOCFPlugInInterface и получает IOUSBInterfaceInterface (base v1). */
static int open_interface_plugin(io_service_t service,
                                 IOUSBInterfaceInterface ***out_intf)
{
    IOCFPlugInInterface **plug = NULL;
    IOUSBInterfaceInterface **intf = NULL;
    SInt32 score = 0;
    kern_return_t kr;
    HRESULT hr;

    if (!out_intf) {
        return -1;
    }
    *out_intf = NULL;

    kr = IOCreatePlugInInterfaceForService(service,
                                           kIOUSBInterfaceUserClientTypeID,
                                           kIOCFPlugInInterfaceID,
                                           &plug, &score);
    if (kr != kIOReturnSuccess || !plug) {
        return -1;
    }
    hr = (*plug)->QueryInterface(plug,
                                 CFUUIDGetUUIDBytes(kIOUSBInterfaceInterfaceID),
                                 (void **)&intf);
    (*plug)->Release(plug);
    if (hr != S_OK || !intf) {
        return -1;
    }
    *out_intf = intf;
    return 0;
}

static void usb_get_name(IOUSBInterfaceInterface **intf, io_service_t service,
                         UInt16 vid, UInt16 pid, char *out, size_t out_size)
{
    CFTypeRef ref = NULL;
    io_service_t device = 0;

    out[0] = '\0';
    ref = IORegistryEntryCreateCFProperty(service, CFSTR("USB Product Name"),
                                          kCFAllocatorDefault, 0);
    if (!ref) {
        if ((*intf)->GetDevice(intf, &device) == kIOReturnSuccess && device) {
            ref = IORegistryEntryCreateCFProperty(device,
                                                  CFSTR("USB Product Name"),
                                                  kCFAllocatorDefault, 0);
        }
    }
    if (ref) {
        if (CFGetTypeID(ref) == CFStringGetTypeID()) {
            CFStringGetCString((CFStringRef)ref, out, (CFIndex)out_size,
                               kCFStringEncodingUTF8);
            out[out_size - 1] = '\0';
        }
        CFRelease(ref);
    }
    if (device) {
        IOObjectRelease(device);
    }
    if (!out[0]) {
        snprintf(out, out_size, "USB Printer %04x:%04x",
                 (unsigned int)vid, (unsigned int)pid);
    }
}

static int find_bulk_out_pipe(IOUSBInterfaceInterface **intf, UInt8 *out_pipe,
                              UInt16 *out_maxpacket)
{
    UInt8 num_endpoints = 0;
    UInt8 i;
    kern_return_t kr;

    kr = (*intf)->GetNumEndpoints(intf, &num_endpoints);
    if (kr != kIOReturnSuccess) {
        return -1;
    }
    for (i = 1; i <= num_endpoints; i++) {
        UInt8 direction = 0;
        UInt8 number = 0;
        UInt8 transfer_type = 0;
        UInt16 max_packet = 0;
        UInt8 interval = 0;
        kr = (*intf)->GetPipeProperties(intf, i, &direction, &number,
                                        &transfer_type, &max_packet, &interval);
        if (kr != kIOReturnSuccess) {
            continue;
        }
        /* direction 0 = OUT (host -> device), transfer_type 2 = bulk. */
        if (direction == 0 && transfer_type == 2) {
            if (out_pipe) *out_pipe = i;
            if (out_maxpacket) *out_maxpacket = max_packet;
            return 0;
        }
    }
    return -1;
}

/* Открывает интерфейс, передаёт data и закрывает. Возвращает 0/-1. */
static int usb_write_interface(IOUSBInterfaceInterface **intf,
                               const uint8_t *data, size_t len)
{
    UInt8 pipe = 0;
    UInt16 max_packet = 0;
    kern_return_t kr;
    size_t offset = 0;
    size_t chunk;
    int rc = -1;

    if (find_bulk_out_pipe(intf, &pipe, &max_packet) != 0) {
        err_set("USB: bulk OUT endpoint not found");
        return -1;
    }

    kr = (*intf)->USBInterfaceOpen(intf);
    if (kr != kIOReturnSuccess) {
        err_set_io("USBInterfaceOpen", kr);
        return -1;
    }

    /* Пишем кусками <= wMaxPacketSize (но не больше 4096). */
    if (max_packet == 0 || max_packet > 4096) {
        chunk = 4096;
    } else {
        chunk = (size_t)max_packet;
    }
    if (chunk == 0) {
        chunk = 64;
    }

    while (offset < len) {
        size_t n = len - offset;
        if (n > chunk) {
            n = chunk;
        }
        kr = (*intf)->WritePipe(intf, pipe, (void *)(data + offset),
                                (UInt32)n);
        if (kr != kIOReturnSuccess) {
            err_set_io("WritePipe", kr);
            goto done;
        }
        offset += n;
    }
    rc = 0;

done:
    {
        kern_return_t kr_close = (*intf)->USBInterfaceClose(intf);
        if (rc == 0 && kr_close != kIOReturnSuccess) {
            err_set_io("USBInterfaceClose", kr_close);
            rc = -1;
        }
    }
    return rc;
}

static int enum_usb_printers(PrinterDevice *out_list, int max_count, int count)
{
    CFMutableDictionaryRef matching;
    io_iterator_t iter = 0;
    kern_return_t kr;
    io_service_t service;

    matching = IOServiceMatching(kIOUSBInterfaceClassName);
    if (!matching) {
        return count;
    }
    kr = IOServiceGetMatchingServices(PN_IO_MAIN_PORT, matching, &iter);
    if (kr != kIOReturnSuccess || !iter) {
        return count;
    }

    while ((service = IOIteratorNext(iter)) != 0) {
        IOUSBInterfaceInterface **intf = NULL;
        if (open_interface_plugin(service, &intf) == 0 && intf) {
            UInt8 cls = 0;
            UInt8 sub = 0;
            (*intf)->GetInterfaceClass(intf, &cls);
            (*intf)->GetInterfaceSubClass(intf, &sub);

            /* Класс 7 = printer; subclass 1 = printer (в т.ч. vendor-specific
             * устройства, у которых subclass совпадает). Также принимаем
             * устройства по известному VID/PID IPRT LABELPrinter
             * (0x3555:0x1145), даже если bInterfaceClass != 7.
             * Принтер подключён по USB-C, macOS может не экспонировать
             * интерфейс как класс Printer. */
            {
                UInt32 loc = 0;
                UInt16 vid = 0;
                UInt16 pid = 0;
                UInt8 pipe = 0;
                UInt16 max_packet = 0;
                char name[256];
                char id[128];
                int is_printer_iface = (cls == 7 || sub == 1);
                int is_iprt = (vid == 0x3555 && pid == 0x1145);

                (*intf)->GetLocationID(intf, &loc);
                (*intf)->GetDeviceVendor(intf, &vid);
                (*intf)->GetDeviceProduct(intf, &pid);
                is_iprt = (vid == 0x3555 && pid == 0x1145);
                usb_get_name(intf, service, vid, pid, name, sizeof(name));
                if ((is_printer_iface || is_iprt) &&
                    find_bulk_out_pipe(intf, &pipe, &max_packet) == 0) {
                    snprintf(id, sizeof(id), "usb:%08x:%04x:%04x",
                             (unsigned int)loc, (unsigned int)vid,
                             (unsigned int)pid);
                    count = add_device(out_list, max_count, count, id, name);
                }
            }
            (*intf)->Release(intf);
        }
        IOObjectRelease(service);
        if (count >= max_count) {
            break;
        }
    }
    IOObjectRelease(iter);
    return count;
}

static int usb_find_service(const char *usb_id, io_service_t *out_service,
                            IOUSBInterfaceInterface ***out_intf)
{
    unsigned int want_loc = 0, want_vid = 0, want_pid = 0;
    CFMutableDictionaryRef matching;
    io_iterator_t iter = 0;
    kern_return_t kr;
    io_service_t service;
    int found = -1;

    if (!usb_id || sscanf(usb_id, "usb:%x:%x:%x", &want_loc, &want_vid,
                          &want_pid) != 3) {
        err_set("USB: invalid device id");
        return -1;
    }

    matching = IOServiceMatching(kIOUSBInterfaceClassName);
    if (!matching) {
        err_set("USB: IOServiceMatching failed");
        return -1;
    }
    kr = IOServiceGetMatchingServices(PN_IO_MAIN_PORT, matching, &iter);
    if (kr != kIOReturnSuccess || !iter) {
        err_set_io("IOServiceGetMatchingServices", kr);
        return -1;
    }

    while ((service = IOIteratorNext(iter)) != 0) {
        if (found == 0) {
            IOObjectRelease(service);
            continue;
        }
        {
            IOUSBInterfaceInterface **intf = NULL;
            if (open_interface_plugin(service, &intf) == 0 && intf) {
                UInt8 cls = 0;
                UInt8 sub = 0;
                UInt16 vid = 0;
                UInt16 pid = 0;
                (*intf)->GetInterfaceClass(intf, &cls);
                (*intf)->GetInterfaceSubClass(intf, &sub);
                (*intf)->GetDeviceVendor(intf, &vid);
                (*intf)->GetDeviceProduct(intf, &pid);
                int is_printer_iface = (cls == 7 || sub == 1);
                int is_iprt = (vid == 0x3555 && pid == 0x1145);
                UInt32 loc = 0;
                UInt8 pipe = 0;
                UInt16 max_packet = 0;
                (*intf)->GetLocationID(intf, &loc);
                if ((is_printer_iface || is_iprt) &&
                    loc == (UInt32)want_loc &&
                    vid == (UInt16)want_vid &&
                    pid == (UInt16)want_pid &&
                    find_bulk_out_pipe(intf, &pipe, &max_packet) == 0) {
                    *out_service = service;
                    *out_intf = intf;
                    found = 0;
                    continue;
                }
                (*intf)->Release(intf);
            }
        }
        IOObjectRelease(service);
    }
    IOObjectRelease(iter);
    if (found != 0) {
        err_set("USB: device not found");
    }
    return found;
}

static int send_via_usb(const char *usb_id, const uint8_t *data, size_t len)
{
    io_service_t service = 0;
    IOUSBInterfaceInterface **intf = NULL;
    int rc;

    if (usb_find_service(usb_id, &service, &intf) != 0) {
        return -1;
    }
    rc = usb_write_interface(intf, data, len);
    (*intf)->Release(intf);
    if (service) {
        IOObjectRelease(service);
    }
    return rc;
}

/* ---------- CUPS RAW ---------- */

static int send_via_cups(const char *printer_name, const uint8_t *data,
                         size_t len)
{
    int job_id;
    http_status_t st;
    ipp_status_t fin;
    const char *title = "PrintNum TSPL";

    if (!printer_name || !*printer_name) {
        err_set("CUPS: empty printer name");
        return -1;
    }

    job_id = cupsCreateJob(CUPS_HTTP_DEFAULT, printer_name, title, 0, NULL);
    if (job_id <= 0) {
        const char *es = cupsLastErrorString();
        snprintf(g_last_error, sizeof(g_last_error), "cupsCreateJob: %s",
                 es ? es : "unknown error");
        return -1;
    }

    st = cupsStartDocument(CUPS_HTTP_DEFAULT, printer_name, job_id, title,
                           CUPS_FORMAT_RAW, 1);
    if (st != HTTP_CONTINUE && st != HTTP_OK) {
        const char *es = cupsLastErrorString();
        snprintf(g_last_error, sizeof(g_last_error), "cupsStartDocument: %s",
                 es ? es : "unknown error");
        cupsCancelJob(printer_name, job_id);
        return -1;
    }

    if (len > 0) {
        st = cupsWriteRequestData(CUPS_HTTP_DEFAULT, (const char *)data, len);
        if (st != HTTP_CONTINUE && st != HTTP_OK) {
            const char *es = cupsLastErrorString();
            snprintf(g_last_error, sizeof(g_last_error),
                     "cupsWriteRequestData: %s", es ? es : "unknown error");
            cupsFinishDocument(CUPS_HTTP_DEFAULT, printer_name);
            return -1;
        }
    }

    fin = cupsFinishDocument(CUPS_HTTP_DEFAULT, printer_name);
    if (fin != IPP_STATUS_OK) {
        const char *es = cupsLastErrorString();
        snprintf(g_last_error, sizeof(g_last_error), "cupsFinishDocument: %s",
                 es ? es : "unknown error");
        return -1;
    }
    return 0;
}

static int enum_cups_printers(PrinterDevice *out_list, int max_count, int count)
{
    cups_dest_t *dests = NULL;
    int num_dests;
    int i;

    num_dests = cupsGetDests(&dests);
    if (num_dests <= 0 || !dests) {
        if (dests) {
            cupsFreeDests(num_dests > 0 ? num_dests : 0, dests);
        }
        return count;
    }
    for (i = 0; i < num_dests; i++) {
        const char *name = dests[i].name;
        char id[256];
        if (!name || !*name) {
            continue;
        }
        if (snprintf(id, sizeof(id), "cups:%s", name) >= (int)sizeof(id)) {
            continue;
        }
        count = add_device(out_list, max_count, count, id, name);
        if (count >= max_count) {
            break;
        }
    }
    cupsFreeDests(num_dests, dests);
    return count;
}

/* ---------- публичный API ---------- */

void transport_init(void)
{
    err_clear();
}

void transport_shutdown(void)
{
    /* Нечего освобождать. */
}

const char *transport_last_error(void)
{
    return g_last_error;
}

int transport_list_printers(PrinterDevice *out_list, int max_count)
{
    int count = 0;

    err_clear();
    if (!out_list || max_count <= 0) {
        return 0;
    }

    count = enum_usb_printers(out_list, max_count, count);
    if (count < max_count) {
        count = enum_cups_printers(out_list, max_count, count);
    }
    return count;
}

int transport_send_raw(const char *device_id, const uint8_t *data, size_t len)
{
    const char *id = device_id;

    err_clear();

    if (!data && len > 0) {
        err_set("send_raw: data is NULL");
        return -1;
    }

    if (!id || !*id) {
        PrinterDevice list[32];
        int n = transport_list_printers(list, 32);
        int i;
        const char *default_name = NULL;
        char name_buf[256];
        cups_dest_t *dests = NULL;
        int num_dests;

        /* Сначала USB-принтер (прямая запись), иначе default CUPS. */
        for (i = 0; i < n; i++) {
            if (starts_with(list[i].id, "usb:")) {
                return send_via_usb(list[i].id, data, len);
            }
        }

        num_dests = cupsGetDests(&dests);
        if (num_dests > 0 && dests) {
            cups_dest_t *def = cupsGetDest(NULL, NULL, num_dests, dests);
            if (def && def->name) {
                snprintf(name_buf, sizeof(name_buf), "%s", def->name);
                default_name = name_buf;
            }
            if (default_name) {
                int rc = send_via_cups(default_name, data, len);
                cupsFreeDests(num_dests, dests);
                return rc;
            }
            cupsFreeDests(num_dests, dests);
        }
        {
            const char *def2 = cupsGetDefault2(CUPS_HTTP_DEFAULT);
            if (def2 && *def2) {
                return send_via_cups(def2, data, len);
            }
        }
        if (n > 0) {
            if (starts_with(list[0].id, "cups:")) {
                return send_via_cups(list[0].id + 5, data, len);
            }
        }
        err_set("no USB printer and no default CUPS printer");
        return -1;
    }

    if (starts_with(id, "usb:")) {
        return send_via_usb(id, data, len);
    }
    if (starts_with(id, "cups:")) {
        return send_via_cups(id + 5, data, len);
    }
    /* Имя принтера CUPS без префикса. */
    return send_via_cups(id, data, len);
}
