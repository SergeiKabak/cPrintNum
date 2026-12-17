/* transport_win.c — Windows-транспорт для PrintNum (MinGW-w64, Win7+).
 *
 * Два бэкенда:
 *   1. USB-принтеры напрямую через SetupAPI (GUID_DEVINTERFACE_USBPRINT) и
 *      CreateFileA("\\?\usb#...") — id вида "\\?\usb#vid_...".
 *   2. Спулер Windows (RAW) через OpenPrinterA/StartDocPrinterA — id вида
 *      "spooler:<имя принтера>".
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>
#include <winspool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "transport.h"

/* {28d78fad-5a12-11d1-ae5b-0000f803a8c2} — GUID_DEVINTERFACE_USBPRINT.
 * Определяем сами, чтобы не зависеть от версии заголовков MinGW. */
static const GUID kUsbPrintGuid = {
    0x28d78fad, 0x5a12, 0x11d1,
    { 0xae, 0x5b, 0x00, 0x00, 0xf8, 0x03, 0xa8, 0xc2 }
};

static char g_last_error[512] = "";

/* ---------- утилиты ---------- */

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

static void err_set_sys(const char *what, DWORD code)
{
    char msgbuf[256];
    DWORD n;
    size_t len;

    msgbuf[0] = '\0';
    n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                       NULL, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                       msgbuf, (DWORD)sizeof(msgbuf), NULL);
    if (n > 0) {
        len = strlen(msgbuf);
        while (len > 0 && (msgbuf[len - 1] == '\r' || msgbuf[len - 1] == '\n' ||
                           msgbuf[len - 1] == ' ')) {
            msgbuf[--len] = '\0';
        }
        snprintf(g_last_error, sizeof(g_last_error), "%s: %s (error %lu)",
                 what, msgbuf, (unsigned long)code);
    } else {
        snprintf(g_last_error, sizeof(g_last_error), "%s: error %lu",
                 what, (unsigned long)code);
    }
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

static int has_prefix_nocase(const char *s, const char *prefix)
{
    size_t n;
    if (!s || !prefix) {
        return 0;
    }
    n = strlen(prefix);
    if (strlen(s) < n) {
        return 0;
    }
    return _strnicmp(s, prefix, n) == 0;
}

static int is_usb_id(const char *id)
{
    if (!id) {
        return 0;
    }
    return starts_with(id, "\\\\?\\") || has_prefix_nocase(id, "usb#") ||
           has_prefix_nocase(id, "\\\\?\\usb#");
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
    /* Не дублировать по id. */
    for (i = 0; i < count; i++) {
        if (ascii_strcasecmp(out_list[i].id, id) == 0) {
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

/* ---------- публичный API ---------- */

void transport_init(void)
{
    err_clear();
}

void transport_shutdown(void)
{
    /* Нечего освобождать: WSA не используется. */
}

const char *transport_last_error(void)
{
    return g_last_error;
}

/* Перечисление USB-принтеров через SetupAPI. Добавляет в out_list. */
static int enum_usb_printers(PrinterDevice *out_list, int max_count, int count)
{
    HDEVINFO dev_info_set;
    SP_DEVICE_INTERFACE_DATA iface_data;
    DWORD idx = 0;

    dev_info_set = SetupDiGetClassDevsA(&kUsbPrintGuid, NULL, NULL,
                                        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (dev_info_set == INVALID_HANDLE_VALUE) {
        return count;
    }

    memset(&iface_data, 0, sizeof(iface_data));
    iface_data.cbSize = sizeof(iface_data);

    for (idx = 0; SetupDiEnumDeviceInterfaces(dev_info_set, NULL, &kUsbPrintGuid,
                                              idx, &iface_data); idx++) {
        DWORD required = 0;
        SP_DEVICE_INTERFACE_DETAIL_DATA_A *detail = NULL;
        SP_DEVINFO_DATA devinfo_data;
        HANDLE h = INVALID_HANDLE_VALUE;
        char name[256];
        char fallback_name[64];
        char *path;

        SetupDiGetDeviceInterfaceDetailA(dev_info_set, &iface_data, NULL, 0,
                                         &required, NULL);
        if (required == 0) {
            continue;
        }
        detail = (SP_DEVICE_INTERFACE_DETAIL_DATA_A *)HeapAlloc(
            GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)required);
        if (!detail) {
            continue;
        }
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);

        memset(&devinfo_data, 0, sizeof(devinfo_data));
        devinfo_data.cbSize = sizeof(devinfo_data);

        if (!SetupDiGetDeviceInterfaceDetailA(dev_info_set, &iface_data, detail,
                                              required, NULL, &devinfo_data)) {
            HeapFree(GetProcessHeap(), 0, detail);
            continue;
        }
        path = detail->DevicePath;

        /* Проверяем, что устройство реально открывается на запись/чтение. */
        h = CreateFileA(path, GENERIC_WRITE | GENERIC_READ,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                        OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            h = CreateFileA(path, GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                            OPEN_EXISTING, 0, NULL);
        }
        if (h == INVALID_HANDLE_VALUE) {
            HeapFree(GetProcessHeap(), 0, detail);
            continue;
        }
        CloseHandle(h);

        name[0] = '\0';
        {
            DWORD reg_type = 0;
            DWORD reg_size = 0;
            if (SetupDiGetDeviceRegistryPropertyA(dev_info_set, &devinfo_data,
                                                  SPDRP_FRIENDLYNAME, &reg_type,
                                                  (PBYTE)name, (DWORD)sizeof(name),
                                                  &reg_size)) {
                name[sizeof(name) - 1] = '\0';
            } else if (SetupDiGetDeviceRegistryPropertyA(dev_info_set, &devinfo_data,
                                                         SPDRP_DEVICEDESC, &reg_type,
                                                         (PBYTE)name,
                                                         (DWORD)sizeof(name),
                                                         &reg_size)) {
                name[sizeof(name) - 1] = '\0';
            }
        }
        if (name[0] == '\0') {
            snprintf(fallback_name, sizeof(fallback_name), "USB Printer %d",
                     count + 1);
            snprintf(name, sizeof(name), "%s", fallback_name);
        }

        count = add_device(out_list, max_count, count, path, name);
        HeapFree(GetProcessHeap(), 0, detail);
        if (count >= max_count) {
            break;
        }
    }

    SetupDiDestroyDeviceInfoList(dev_info_set);
    return count;
}

/* Перечисление принтеров спулера (уровень 4, при неудаче — уровень 2). */
static int enum_spooler_printers(PrinterDevice *out_list, int max_count, int count)
{
    DWORD needed = 0;
    DWORD returned = 0;
    BYTE *buf = NULL;
    DWORD level = 4;
    BOOL ok;

    ok = EnumPrintersA(PRINTER_ENUM_LOCAL | PRINTER_ENUM_CONNECTIONS, NULL,
                       level, NULL, 0, &needed, &returned);
    if (!ok && GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        level = 2;
        needed = 0;
        returned = 0;
        ok = EnumPrintersA(PRINTER_ENUM_LOCAL | PRINTER_ENUM_CONNECTIONS, NULL,
                           level, NULL, 0, &needed, &returned);
    }
    if (!ok && GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        return count;
    }
    if (needed == 0) {
        return count;
    }

    buf = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)needed);
    if (!buf) {
        return count;
    }

    returned = 0;
    if (EnumPrintersA(PRINTER_ENUM_LOCAL | PRINTER_ENUM_CONNECTIONS, NULL,
                      level, buf, needed, &needed, &returned)) {
        DWORD i;
        for (i = 0; i < returned; i++) {
            const char *pname = NULL;
            char id[256];
            if (level == 4) {
                PRINTER_INFO_4A *pi = (PRINTER_INFO_4A *)buf;
                pname = pi[i].pPrinterName;
            } else {
                PRINTER_INFO_2A *pi = (PRINTER_INFO_2A *)buf;
                pname = pi[i].pPrinterName;
            }
            if (!pname || !*pname) {
                continue;
            }
            if (snprintf(id, sizeof(id), "spooler:%s", pname) >= (int)sizeof(id)) {
                continue;
            }
            /* USB-устройство с тем же именем уже в списке — не дублируем. */
            {
                int k;
                int dup = 0;
                for (k = 0; k < count; k++) {
                    if (ascii_strcasecmp(out_list[k].name, pname) == 0) {
                        dup = 1;
                        break;
                    }
                }
                if (dup) {
                    continue;
                }
            }
            count = add_device(out_list, max_count, count, id, pname);
            if (count >= max_count) {
                break;
            }
        }
    }

    HeapFree(GetProcessHeap(), 0, buf);
    return count;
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
        count = enum_spooler_printers(out_list, max_count, count);
    }
    return count;
}

/* ---------- отправка ---------- */

static int send_via_spooler(const char *printer_name, const uint8_t *data,
                            size_t len)
{
    HANDLE h_printer = NULL;
    DOC_INFO_1A doc_info;
    DWORD job_id;
    size_t total = 0;
    int rc = -1;

    if (!printer_name || !*printer_name) {
        err_set("spooler: empty printer name");
        return -1;
    }
    if (!OpenPrinterA((LPSTR)printer_name, &h_printer, NULL)) {
        err_set_sys("OpenPrinter", GetLastError());
        return -1;
    }

    memset(&doc_info, 0, sizeof(doc_info));
    doc_info.pDocName = (LPSTR)"PrintNum TSPL";
    doc_info.pOutputFile = NULL;
    doc_info.pDatatype = (LPSTR)"RAW";

    job_id = StartDocPrinterA(h_printer, 1, (LPBYTE)&doc_info);
    if (job_id == 0) {
        err_set_sys("StartDocPrinter", GetLastError());
        ClosePrinter(h_printer);
        return -1;
    }

    if (!StartPagePrinter(h_printer)) {
        err_set_sys("StartPagePrinter", GetLastError());
        EndDocPrinter(h_printer);
        ClosePrinter(h_printer);
        return -1;
    }

    while (total < len) {
        DWORD chunk = (DWORD)((len - total) > 65536u ? 65536u : (len - total));
        DWORD written = 0;
        if (!WritePrinter(h_printer, (LPVOID)(data + total), chunk, &written)) {
            err_set_sys("WritePrinter", GetLastError());
            goto done;
        }
        if (written == 0) {
            err_set("WritePrinter: 0 bytes written");
            goto done;
        }
        total += (size_t)written;
    }
    rc = 0;

done:
    if (!EndPagePrinter(h_printer)) {
        if (rc == 0) {
            err_set_sys("EndPagePrinter", GetLastError());
            rc = -1;
        }
    }
    if (!EndDocPrinter(h_printer)) {
        if (rc == 0) {
            err_set_sys("EndDocPrinter", GetLastError());
            rc = -1;
        }
    }
    ClosePrinter(h_printer);
    return rc;
}

static int send_via_usb(const char *path, const uint8_t *data, size_t len)
{
    HANDLE h;
    size_t total = 0;
    int rc = -1;

    h = CreateFileA(path, GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        /* Некоторые устройства требуют также GENERIC_READ. */
        h = CreateFileA(path, GENERIC_WRITE | GENERIC_READ,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                        OPEN_EXISTING, 0, NULL);
    }
    if (h == INVALID_HANDLE_VALUE) {
        err_set_sys("CreateFile(USB printer)", GetLastError());
        return -1;
    }

    while (total < len) {
        DWORD chunk = (DWORD)((len - total) > 4096u ? 4096u : (len - total));
        DWORD written = 0;
        if (!WriteFile(h, data + total, chunk, &written, NULL)) {
            err_set_sys("WriteFile(USB printer)", GetLastError());
            goto done;
        }
        if (written == 0) {
            err_set("WriteFile(USB printer): 0 bytes written");
            goto done;
        }
        total += (size_t)written;
    }
    rc = 0;

done:
    CloseHandle(h);
    return rc;
}

static int get_default_printer(char *buf, size_t bufsize)
{
    DWORD needed = (DWORD)bufsize;
    if (GetDefaultPrinterA(buf, &needed)) {
        return 0;
    }
    return -1;
}

int transport_send_raw(const char *device_id, const uint8_t *data, size_t len)
{
    char name[256];
    const char *id = device_id;

    err_clear();

    if (!data && len > 0) {
        err_set("send_raw: data is NULL");
        return -1;
    }

    /* Пустой id: сначала первый USB-принтер, иначе принтер по умолчанию. */
    if (!id || !*id) {
        PrinterDevice list[32];
        int n = transport_list_printers(list, 32);
        int i;
        int found = -1;
        for (i = 0; i < n; i++) {
            if (is_usb_id(list[i].id)) {
                found = i;
                break;
            }
        }
        if (found >= 0) {
            id = list[found].id;
            if (is_usb_id(id)) {
                return send_via_usb(id, data, len);
            }
        }
        name[0] = '\0';
        if (get_default_printer(name, sizeof(name)) == 0 && name[0]) {
            return send_via_spooler(name, data, len);
        }
        if (n > 0) {
            const char *sid = list[0].id;
            if (starts_with(sid, "spooler:")) {
                return send_via_spooler(sid + 8, data, len);
            }
        }
        err_set("no USB printer and no default printer");
        return -1;
    }

    if (starts_with(id, "spooler:")) {
        return send_via_spooler(id + 8, data, len);
    }
    if (starts_with(id, "winspool:")) {
        return send_via_spooler(id + 9, data, len);
    }
    if (is_usb_id(id)) {
        return send_via_usb(id, data, len);
    }

    /* Имя принтера спулера без префикса. */
    return send_via_spooler(id, data, len);
}
