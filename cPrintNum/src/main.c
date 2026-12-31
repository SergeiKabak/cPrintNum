// PrintNum cross-platform service (Windows / macOS / Linux).
//
// HTTP API (127.0.0.1:5000, single-threaded accept loop):
//   GET  /                  -> {"status": true}
//   GET  /config            -> full config + "features"
//   GET  /papers            -> {"papers":[...]}
//   GET  /listPrinters      -> {"listPrinters":[...]}
//   GET  /status-printer    -> {"printerOnline": true|false}
//   GET  /service           -> {"installed": true|false} (Windows: задача планировщика)
//   POST /config            -> partial JSON, returns full config + features
//   POST /print-number      -> text "OK" ({"text":"163-1","qr":"ii..."} )
//   POST /print             -> alias of /print-number (plan compatibility)
//   POST /print-barcode     -> text "OK" ({"text":"ii..."} )
//   POST /service/install   -> {"ok": true, "path": "Task Scheduler: PrintNum (...)"}
//   POST /service/uninstall -> {"ok": true}
//   OPTIONS *               -> 204 + CORS headers
//
// CLI:
//   --tspl-dump <text> <qr|-> <out.tspl>
//   --pbm <text> <qr|-> <out.pbm>
//   --list-printers
//   (no args or --service)  -> run HTTP server
//
// Config directory:
//   Windows: %APPDATA%\PrintNum
//   macOS:   ~/Library/Application Support/PrintNum
//   Linux:   ~/.config/PrintNum
//   Override: PRINTNUM_CONFIG_DIR (used as-is).
// Log: <config dir>/log.txt

#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winsvc.h>
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <dirent.h>
#include <errno.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>

#include "qr.h"
#include "canvas.h"
#include "tspl.h"
#include "transport.h"

#define DEFAULT_PORT 5000
#define MAX_PAPERS   16
#define JSON_CAP     32768
#define BODY_MAX     8192
#define HEADER_MAX   8192
#define REQ_MAX      (HEADER_MAX + BODY_MAX + 1)
#define PATH_CAP     1024

#ifdef _WIN32
typedef SOCKET pn_socket_t;
#define PN_INVALID_SOCKET INVALID_SOCKET
#define pn_closesocket closesocket
#define PN_PATH_SEP '\\'
#else
typedef int pn_socket_t;
#define PN_INVALID_SOCKET (-1)
#define pn_closesocket close
#define PN_PATH_SEP '/'
#endif

#ifdef _WIN32
#define PN_SERVICE_NAME L"PrintNum"

static int  g_is_service = 0;      /* процесс запущен SCM */
static LONG g_stop_flag = 0;       /* Interlocked: 1 = пора завершать accept */
static SERVICE_STATUS_HANDLE g_svc_handle = NULL;
static SERVICE_STATUS g_svc_status;

static void run_server(void);
static int pn_service_installed(void);
static int pn_service_register(int start_now);
static int pn_service_unregister(int stop_first);
static void pn_service_cleanup_legacy(void);
#endif

// ============================================================
// Small string / buffer helpers
// ============================================================

static void str_copy(char *dst, size_t cap, const char *src) {
    size_t i = 0;
    if (cap == 0) return;
    if (src) {
        for (; i + 1 < cap && src[i]; i++) dst[i] = src[i];
    }
    dst[i] = 0;
}

static void str_append(char *dst, size_t cap, const char *src) {
    size_t n, i = 0;
    if (cap == 0 || !src) return;
    n = strlen(dst);
    if (n >= cap) return;
    for (; n + i + 1 < cap && src[i]; i++) dst[n + i] = src[i];
    dst[n + i] = 0;
}

static void str_append_char(char *dst, size_t cap, char ch) {
    size_t n;
    if (cap == 0) return;
    n = strlen(dst);
    if (n + 1 < cap) {
        dst[n] = ch;
        dst[n + 1] = 0;
    }
}

static void append_uint(char *dst, size_t cap, unsigned long long v) {
    char rev[32];
    size_t n = 0;
    if (v == 0) {
        str_append_char(dst, cap, '0');
        return;
    }
    while (v > 0 && n < sizeof(rev)) {
        rev[n++] = (char)('0' + (int)(v % 10ULL));
        v /= 10ULL;
    }
    while (n > 0) {
        n--;
        str_append_char(dst, cap, rev[n]);
    }
}

static void append_uint_pad(char *dst, size_t cap, unsigned long long v, int width) {
    char tmp[32];
    int n = 0;
    if (v == 0) {
        tmp[n++] = '0';
    } else {
        char rev[32];
        int r = 0;
        while (v > 0 && r < (int)sizeof(rev)) {
            rev[r++] = (char)('0' + (int)(v % 10ULL));
            v /= 10ULL;
        }
        while (r > 0) tmp[n++] = rev[--r];
    }
    for (int i = n; i < width; i++) str_append_char(dst, cap, '0');
    for (int i = 0; i < n; i++) str_append_char(dst, cap, tmp[i]);
}

static void append_ll(char *dst, size_t cap, long long v) {
    int neg = v < 0;
    unsigned long long uv;
    if (neg) {
        uv = (unsigned long long)(-(v + 1)) + 1ULL;
        str_append_char(dst, cap, '-');
    } else {
        uv = (unsigned long long)v;
    }
    append_uint(dst, cap, uv);
}

static int ascii_ieq_n(const char *a, const char *b, int n) {
    int i;
    for (i = 0; i < n; i++) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + 32);
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + 32);
        if (ca != cb) return 0;
    }
    return 1;
}

// ============================================================
// JSON writer buffer
// ============================================================

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
} Jb;

static void jb_init(Jb *j, char *buf, size_t cap) {
    j->buf = buf;
    j->cap = cap;
    j->len = 0;
    if (cap > 0) buf[0] = 0;
}

static void jb_putc(Jb *j, char c) {
    if (j->len + 1 < j->cap) {
        j->buf[j->len++] = c;
        j->buf[j->len] = 0;
    }
}

static void jb_puts(Jb *j, const char *s) {
    while (*s) jb_putc(j, *s++);
}

static void jb_put_json_str(Jb *j, const char *s) {
    static const char hex[] = "0123456789abcdef";
    const unsigned char *p = (const unsigned char *)s;
    jb_putc(j, '"');
    for (; *p; p++) {
        unsigned char c = *p;
        switch (c) {
            case '"':  jb_puts(j, "\\\""); break;
            case '\\': jb_puts(j, "\\\\"); break;
            case '\b': jb_puts(j, "\\b"); break;
            case '\f': jb_puts(j, "\\f"); break;
            case '\n': jb_puts(j, "\\n"); break;
            case '\r': jb_puts(j, "\\r"); break;
            case '\t': jb_puts(j, "\\t"); break;
            default:
                if (c < 0x20) {
                    char esc[7];
                    esc[0] = '\\';
                    esc[1] = 'u';
                    esc[2] = '0';
                    esc[3] = '0';
                    esc[4] = hex[(c >> 4) & 0x0F];
                    esc[5] = hex[c & 0x0F];
                    esc[6] = 0;
                    jb_puts(j, esc);
                } else {
                    jb_putc(j, (char)c);
                }
                break;
        }
    }
    jb_putc(j, '"');
}

static void jb_put_bool(Jb *j, int v) {
    jb_puts(j, v ? "true" : "false");
}

static void jb_put_ll(Jb *j, long long v) {
    char tmp[32];
    tmp[0] = 0;
    append_ll(tmp, sizeof(tmp), v);
    jb_puts(j, tmp);
}

// ============================================================
// Mini JSON reader (UTF-8 char)
// ============================================================

static const char *json_key(const char *json, const char *key) {
    size_t klen;
    const char *p;
    if (!json || !key) return NULL;
    klen = strlen(key);
    for (p = json; *p; p++) {
        size_t i;
        const char *q;
        if (*p != '"') continue;
        for (i = 0; i < klen; i++) {
            if (p[1 + i] != key[i]) break;
        }
        if (i != klen || p[1 + klen] != '"') continue;
        q = p + 1 + klen + 1;
        while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
        if (*q != ':') continue;
        q++;
        while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
        return q;
    }
    return NULL;
}

static int json_hex4(const char *p, unsigned *out) {
    unsigned v = 0;
    int k;
    for (k = 0; k < 4; k++) {
        char h = p[k];
        unsigned d;
        if (!h) return 0;
        if (h >= '0' && h <= '9') d = (unsigned)(h - '0');
        else if (h >= 'a' && h <= 'f') d = (unsigned)(h - 'a' + 10);
        else if (h >= 'A' && h <= 'F') d = (unsigned)(h - 'A' + 10);
        else return 0;
        v = v * 16u + d;
    }
    *out = v;
    return 1;
}

// Parses a JSON string starting at *pp (which must point at '"').
// Writes UTF-8 into out (NUL-terminated) and advances *pp past closing quote.
static int parse_json_string(const char **pp, char *out, size_t cap) {
    const char *p = *pp;
    size_t n = 0;
    if (!p || *p != '"' || cap == 0) return 0;
    p++;
    while (*p) {
        unsigned char bytes[4];
        size_t blen = 0;
        if (*p == '"') {
            out[n] = 0;
            *pp = p + 1;
            return 1;
        }
        if (*p == '\\') {
            char e = p[1];
            if (!e) return 0;
            p += 2;
            switch (e) {
                case '\\': bytes[0] = '\\'; blen = 1; break;
                case '"':  bytes[0] = '"';  blen = 1; break;
                case '/':  bytes[0] = '/';  blen = 1; break;
                case 'b':  bytes[0] = '\b'; blen = 1; break;
                case 'f':  bytes[0] = '\f'; blen = 1; break;
                case 'n':  bytes[0] = '\n'; blen = 1; break;
                case 'r':  bytes[0] = '\r'; blen = 1; break;
                case 't':  bytes[0] = '\t'; blen = 1; break;
                case 'u': {
                    unsigned cp = 0;
                    if (!json_hex4(p, &cp)) return 0;
                    p += 4;
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        unsigned lo = 0;
                        if (p[0] == '\\' && p[1] == 'u' &&
                            json_hex4(p + 2, &lo) &&
                            lo >= 0xDC00u && lo <= 0xDFFFu) {
                            cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                            p += 6;
                        } else {
                            return 0;
                        }
                    } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                        return 0;
                    }
                    if (cp == 0) return 0; // can't store embedded NUL in C string
                    if (cp < 0x80u) {
                        bytes[0] = (unsigned char)cp;
                        blen = 1;
                    } else if (cp < 0x800u) {
                        bytes[0] = (unsigned char)(0xC0u | (cp >> 6));
                        bytes[1] = (unsigned char)(0x80u | (cp & 0x3Fu));
                        blen = 2;
                    } else if (cp < 0x10000u) {
                        bytes[0] = (unsigned char)(0xE0u | (cp >> 12));
                        bytes[1] = (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu));
                        bytes[2] = (unsigned char)(0x80u | (cp & 0x3Fu));
                        blen = 3;
                    } else {
                        bytes[0] = (unsigned char)(0xF0u | (cp >> 18));
                        bytes[1] = (unsigned char)(0x80u | ((cp >> 12) & 0x3Fu));
                        bytes[2] = (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu));
                        bytes[3] = (unsigned char)(0x80u | (cp & 0x3Fu));
                        blen = 4;
                    }
                    break;
                }
                default: bytes[0] = (unsigned char)e; blen = 1; break;
            }
        } else {
            bytes[0] = (unsigned char)*p++;
            blen = 1;
        }
        if (n + blen >= cap) return 0;
        memcpy(out + n, bytes, blen);
        n += blen;
    }
    return 0; // unterminated string
}

static int json_str(const char *json, const char *key, char *out, size_t cap) {
    const char *p = json_key(json, key);
    if (!p || *p != '"' || cap == 0) return 0;
    return parse_json_string(&p, out, cap);
}

static int json_bool(const char *json, const char *key, int *out) {
    const char *p = json_key(json, key);
    if (!p) return 0;
    if (strncmp(p, "true", 4) == 0) {
        char d = p[4];
        if (d == 0 || d == ',' || d == '}' || d == ']' ||
            d == ' ' || d == '\t' || d == '\r' || d == '\n') {
            *out = 1;
            return 1;
        }
        return 0;
    }
    if (strncmp(p, "false", 5) == 0) {
        char d = p[5];
        if (d == 0 || d == ',' || d == '}' || d == ']' ||
            d == ' ' || d == '\t' || d == '\r' || d == '\n') {
            *out = 0;
            return 1;
        }
    }
    return 0;
}

static int json_long(const char *json, const char *key, long *out) {
    const char *p = json_key(json, key);
    long long v = 0;
    int quoted = 0;
    const long long lim = 2147483647LL;
    if (!p) return 0;
    if (*p == '"') {
        quoted = 1;
        p++;
    }
    if (*p < '0' || *p > '9') return 0;
    while (*p >= '0' && *p <= '9') {
        int d = (int)(*p - '0');
        if (v > (lim - d) / 10) return 0;
        v = v * 10 + d;
        p++;
    }
    if (quoted) {
        if (*p != '"') return 0;
        p++;
    }
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p && *p != ',' && *p != '}' && *p != ']' && *p != '"') return 0;
    *out = (long)v;
    return 1;
}

// ============================================================
// Config
// ============================================================

typedef struct {
    char printer[256];
    char paper[32];
    int id_num;
    int end_line;
    int hybrid;
    int checker;
    long checker_mm_x10;
    int outline;
    long outline_mm_x100;
    long expand;
    int running;
    int qr_with_number;
    long qr_module_px;
    char printer_mode[16];
    long label_gap_mm_x10;
    long raw_x_offset_mm_x10;
    char raw_transport[16];
    char raw_host[64];
    long raw_port;
    char raw_init_hex[256];
    char preview_dir[PATH_CAP];
    char tspl_font[16];      /* "raster" (default) or native TSPL font "1".."8" ("7"=OCR-B) */
    char papers[MAX_PAPERS][32];
    int papers_count;
} Config;

static Config g_cfg;

static void cfg_defaults(Config *c) {
    static const char *def[] = {
        "43*25", "30*20", "40*30", "50*70",
        "58*40", "60*40", "75*120", "100*150"
    };
    memset(c, 0, sizeof(*c));
    str_copy(c->paper, sizeof(c->paper), "43*25");
    c->id_num = 0;
    c->end_line = 0;
    c->hybrid = 0;
    c->checker = 1;
    c->checker_mm_x10 = 10;
    c->outline = 1;
    c->outline_mm_x100 = 5;
    c->expand = 500;
    c->running = 1;
    c->qr_with_number = 1;
    c->qr_module_px = 3; /* 3 px = 0.375 мм при 203 dpi */
    str_copy(c->printer_mode, sizeof(c->printer_mode), "gdi");
    c->label_gap_mm_x10 = 30; /* 3 mm default for TSPL GAP */
    c->raw_x_offset_mm_x10 = 0;
    str_copy(c->raw_transport, sizeof(c->raw_transport), "spooler");
    c->raw_host[0] = 0;
    c->raw_port = 9100;
    c->raw_init_hex[0] = 0;
    c->preview_dir[0] = 0;
    str_copy(c->tspl_font, sizeof(c->tspl_font), "raster");
    c->papers_count = 8;
    for (int i = 0; i < c->papers_count; i++) {
        str_copy(c->papers[i], sizeof(c->papers[i]), def[i]);
    }
}

static int json_papers(const char *json, Config *c) {
    const char *p = json_key(json, "papers");
    int count = 0;
    if (!p || *p != '[') return 0;
    p++;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',') p++;
        if (*p == ']' || !*p) break;
        if (*p == '"') {
            const char *q = p;
            if (count >= MAX_PAPERS) {
                char dummy[32];
                if (!parse_json_string(&q, dummy, sizeof(dummy))) break;
                p = q;
                continue;
            }
            if (!parse_json_string(&q, c->papers[count], sizeof(c->papers[count]))) break;
            p = q;
            count++;
        } else {
            p++;
        }
    }
    if (count > 0) c->papers_count = count;
    return 1;
}

static void apply_config_json(const char *json, Config *c) {
    char tmp[PATH_CAP];
    long v;

    if (json_str(json, "printer", tmp, sizeof(c->printer)))
        str_copy(c->printer, sizeof(c->printer), tmp);
    if (json_str(json, "paper", tmp, sizeof(c->paper)))
        str_copy(c->paper, sizeof(c->paper), tmp);
    json_bool(json, "idNum", &c->id_num);
    json_bool(json, "endLine", &c->end_line);
    json_bool(json, "hybrid", &c->hybrid);
    json_bool(json, "checker", &c->checker);
    v = c->checker_mm_x10;
    if (json_long(json, "checkerMm", &v)) {
        if (v < 1) v = 1;
        if (v > 5000) v = 5000;
        c->checker_mm_x10 = v;
    }
    json_bool(json, "outline", &c->outline);
    v = c->outline_mm_x100;
    if (json_long(json, "outlineMm", &v)) {
        if (v < 0) v = 0;
        if (v > 5000) v = 5000;
        c->outline_mm_x100 = v;
    }
    json_bool(json, "running", &c->running);
    json_bool(json, "qrWithNumber", &c->qr_with_number);
    v = c->qr_module_px;
    if (json_long(json, "qrModulePx", &v)) {
        if (v < 0) v = 0;
        if (v > 8) v = 8;
        c->qr_module_px = v;
    }
    if (json_str(json, "printerMode", tmp, sizeof(c->printer_mode)))
        str_copy(c->printer_mode, sizeof(c->printer_mode), tmp);
    if (json_str(json, "rawTransport", tmp, sizeof(c->raw_transport)))
        str_copy(c->raw_transport, sizeof(c->raw_transport), tmp);
    if (json_str(json, "rawHost", tmp, sizeof(c->raw_host)))
        str_copy(c->raw_host, sizeof(c->raw_host), tmp);
    if (json_str(json, "rawInitHex", tmp, sizeof(c->raw_init_hex)))
        str_copy(c->raw_init_hex, sizeof(c->raw_init_hex), tmp);
    if (json_str(json, "previewDir", tmp, sizeof(c->preview_dir)))
        str_copy(c->preview_dir, sizeof(c->preview_dir), tmp);
    if (json_str(json, "tsplFont", tmp, sizeof(c->tspl_font)))
        str_copy(c->tspl_font, sizeof(c->tspl_font), tmp);
    v = c->label_gap_mm_x10;
    if (json_long(json, "labelGapMm", &v)) {
        if (v < 0) v = 0;
        if (v > 5000) v = 5000;
        c->label_gap_mm_x10 = v;
    }
    v = c->raw_x_offset_mm_x10;
    if (json_long(json, "rawXOffsetMm", &v)) {
        if (v < 0) v = 0;
        if (v > 5000) v = 5000;
        c->raw_x_offset_mm_x10 = v;
    }
    v = c->raw_port;
    if (json_long(json, "rawPort", &v) && v >= 1 && v <= 65535) c->raw_port = v;
    v = c->expand;
    if (json_long(json, "expand", &v)) {
        if (v < 1) v = 1;
        if (v > 1000000000L) v = 1000000000L;
        c->expand = v;
    }
    json_papers(json, c);
}

static void cfg_to_json_jb(Jb *j, const Config *c, int with_features) {
    jb_puts(j, "{\"printer\":"); jb_put_json_str(j, c->printer);
    jb_puts(j, ",\"paper\":"); jb_put_json_str(j, c->paper);
    jb_puts(j, ",\"idNum\":"); jb_put_bool(j, c->id_num);
    jb_puts(j, ",\"endLine\":"); jb_put_bool(j, c->end_line);
    jb_puts(j, ",\"hybrid\":"); jb_put_bool(j, c->hybrid);
    jb_puts(j, ",\"checker\":"); jb_put_bool(j, c->checker);
    jb_puts(j, ",\"checkerMm\":"); jb_put_ll(j, c->checker_mm_x10);
    jb_puts(j, ",\"outline\":"); jb_put_bool(j, c->outline);
    jb_puts(j, ",\"outlineMm\":"); jb_put_ll(j, c->outline_mm_x100);
    jb_puts(j, ",\"expand\":"); jb_put_ll(j, c->expand);
    jb_puts(j, ",\"running\":"); jb_put_bool(j, c->running);
    jb_puts(j, ",\"qrWithNumber\":"); jb_put_bool(j, c->qr_with_number);
    jb_puts(j, ",\"qrModulePx\":"); jb_put_ll(j, c->qr_module_px);
    jb_puts(j, ",\"printerMode\":"); jb_put_json_str(j, c->printer_mode);
    jb_puts(j, ",\"rawTransport\":"); jb_put_json_str(j, c->raw_transport);
    jb_puts(j, ",\"rawHost\":"); jb_put_json_str(j, c->raw_host);
    jb_puts(j, ",\"rawInitHex\":"); jb_put_json_str(j, c->raw_init_hex);
    jb_puts(j, ",\"previewDir\":"); jb_put_json_str(j, c->preview_dir);
    jb_puts(j, ",\"tsplFont\":"); jb_put_json_str(j, c->tspl_font);
    jb_puts(j, ",\"labelGapMm\":"); jb_put_ll(j, c->label_gap_mm_x10);
    jb_puts(j, ",\"rawXOffsetMm\":"); jb_put_ll(j, c->raw_x_offset_mm_x10);
    jb_puts(j, ",\"rawPort\":"); jb_put_ll(j, c->raw_port);
    jb_puts(j, ",\"papers\":[");
    for (int i = 0; i < c->papers_count; i++) {
        if (i) jb_putc(j, ',');
        jb_put_json_str(j, c->papers[i]);
    }
    jb_puts(j, "]");
    if (with_features) {
        jb_puts(j, ",\"features\":[\"shelf-dash\",\"qr-number\","
                   "\"qr-module-px\",\"tspl-raw\",\"tspl-font\"]");
    }
    jb_puts(j, "}");
}

// ============================================================
// Platform filesystem helpers (UTF-8 paths; UTF-16 on Windows)
// ============================================================

#ifdef _WIN32
static int utf8_to_wide(const char *src, wchar_t *dst, int dst_cap) {
    int n;
    if (!src || dst_cap <= 0) return -1;
    n = MultiByteToWideChar(CP_UTF8, 0, src, -1, dst, dst_cap);
    if (n <= 0) return -1;
    dst[dst_cap - 1] = 0;
    return 0;
}

static int wide_to_utf8(const wchar_t *src, char *dst, int dst_cap) {
    int n;
    if (!src || dst_cap <= 0) return -1;
    n = WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, dst_cap, NULL, NULL);
    if (n <= 0) return -1;
    dst[dst_cap - 1] = 0;
    return 0;
}
#endif

static void get_config_dir(char *out, size_t cap) {
    const char *env = getenv("PRINTNUM_CONFIG_DIR");
    if (env && env[0]) {
        str_copy(out, cap, env);
        return;
    }
#ifdef _WIN32
    if (g_is_service) {
        /* Служба Windows (LOCAL SYSTEM) не имеет пользовательского APPDATA —
           общий конфиг и лог держим в %ProgramData%\PrintNum. */
        wchar_t wpd[PATH_CAP];
        DWORD n = GetEnvironmentVariableW(L"ProgramData", wpd, (DWORD)PATH_CAP);
        if (n > 0 && n < (DWORD)PATH_CAP) {
            char pd[PATH_CAP];
            if (wide_to_utf8(wpd, pd, (int)sizeof(pd)) == 0) {
                str_copy(out, cap, pd);
                str_append(out, cap, "\\PrintNum");
                return;
            }
        }
        str_copy(out, cap, "C:\\ProgramData\\PrintNum");
        return;
    }
    {
        wchar_t wapp[PATH_CAP];
        DWORD n = GetEnvironmentVariableW(L"APPDATA", wapp, (DWORD)PATH_CAP);
        if (n > 0 && n < (DWORD)PATH_CAP) {
            char app[PATH_CAP];
            if (wide_to_utf8(wapp, app, (int)sizeof(app)) == 0) {
                str_copy(out, cap, app);
                str_append(out, cap, "\\PrintNum");
                return;
            }
        }
        str_copy(out, cap, "PrintNum");
    }
#elif defined(__APPLE__)
    {
        const char *home = getenv("HOME");
        if (home && home[0]) {
            str_copy(out, cap, home);
            str_append(out, cap, "/Library/Application Support/PrintNum");
        } else {
            str_copy(out, cap, "./PrintNum");
        }
    }
#else
    {
        const char *home = getenv("HOME");
        if (home && home[0]) {
            str_copy(out, cap, home);
            str_append(out, cap, "/.config/PrintNum");
        } else {
            str_copy(out, cap, "./PrintNum");
        }
    }
#endif
}

static void join_path(char *out, size_t cap, const char *dir, const char *name) {
    size_t n;
    str_copy(out, cap, dir);
    n = strlen(out);
    if (n > 0 && out[n - 1] != '/' && out[n - 1] != '\\') {
        str_append_char(out, cap, PN_PATH_SEP);
    }
    str_append(out, cap, name);
}

static int mkdir_p(const char *path) {
#ifdef _WIN32
    wchar_t wpath[PATH_CAP];
    size_t len;
    if (!path || !path[0]) return -1;
    if (utf8_to_wide(path, wpath, (int)(sizeof(wpath) / sizeof(wpath[0]))) != 0)
        return -1;
    len = 0;
    while (wpath[len]) len++;
    while (len > 1 && (wpath[len - 1] == L'\\' || wpath[len - 1] == L'/')) {
        wpath[--len] = 0;
    }
    for (size_t i = 1; i < len; i++) {
        if (wpath[i] == L'\\' || wpath[i] == L'/') {
            wchar_t saved = wpath[i];
            wpath[i] = 0;
            if (!(i == 2 && wpath[1] == L':') && wpath[0] != 0) {
                if (!CreateDirectoryW(wpath, NULL)) {
                    DWORD e = GetLastError();
                    if (e != ERROR_ALREADY_EXISTS && e != ERROR_ACCESS_DENIED) {
                        wpath[i] = saved;
                        return -1;
                    }
                }
            }
            wpath[i] = saved;
        }
    }
    if (wpath[0] != 0 && !CreateDirectoryW(wpath, NULL)) {
        DWORD e = GetLastError();
        if (e != ERROR_ALREADY_EXISTS && e != ERROR_ACCESS_DENIED) return -1;
    }
    return 0;
#else
    char tmp[PATH_CAP];
    size_t len;
    if (!path || !path[0]) return -1;
    str_copy(tmp, sizeof(tmp), path);
    len = strlen(tmp);
    while (len > 1 && tmp[len - 1] == '/') tmp[--len] = 0;
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
    return 0;
#endif
}

static int read_text_file(const char *path, char *out, size_t cap) {
#ifdef _WIN32
    wchar_t wpath[PATH_CAP];
    HANDLE h;
    DWORD got = 0;
    BOOL ok;
    if (cap == 0) return -1;
    if (utf8_to_wide(path, wpath, (int)(sizeof(wpath) / sizeof(wpath[0]))) != 0)
        return -1;
    h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    ok = ReadFile(h, out, (DWORD)(cap - 1), &got, NULL);
    CloseHandle(h);
    if (!ok || got > cap - 1) return -1;
    out[got] = 0;
    return 0;
#else
    FILE *f;
    size_t got;
    if (cap == 0) return -1;
    f = fopen(path, "rb");
    if (!f) return -1;
    got = fread(out, 1, cap - 1, f);
    out[got] = 0;
    fclose(f);
    return 0;
#endif
}

static int write_bytes_file(const char *path, const void *data, size_t len) {
#ifdef _WIN32
    wchar_t wpath[PATH_CAP];
    HANDLE h;
    const unsigned char *p = (const unsigned char *)data;
    size_t off = 0;
    if (utf8_to_wide(path, wpath, (int)(sizeof(wpath) / sizeof(wpath[0]))) != 0)
        return -1;
    h = CreateFileW(wpath, GENERIC_WRITE, 0, NULL,
                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    while (off < len) {
        DWORD chunk = (DWORD)((len - off) > 65536u ? 65536u : (len - off));
        DWORD wrote = 0;
        if (!WriteFile(h, p + off, chunk, &wrote, NULL) || wrote == 0) {
            CloseHandle(h);
            return -1;
        }
        off += wrote;
    }
    CloseHandle(h);
    return 0;
#else
    FILE *f = fopen(path, "wb");
    size_t wrote;
    if (!f) return -1;
    wrote = len ? fwrite(data, 1, len, f) : 0;
    if (fclose(f) != 0) return -1;
    return wrote == len ? 0 : -1;
#endif
}

static int write_text_file(const char *path, const char *text) {
    return write_bytes_file(path, text, strlen(text));
}

static int append_bytes_file(const char *path, const void *data, size_t len) {
#ifdef _WIN32
    wchar_t wpath[PATH_CAP];
    HANDLE h;
    const unsigned char *p = (const unsigned char *)data;
    size_t off = 0;
    if (utf8_to_wide(path, wpath, (int)(sizeof(wpath) / sizeof(wpath[0]))) != 0)
        return -1;
    h = CreateFileW(wpath, FILE_APPEND_DATA, FILE_SHARE_READ, NULL,
                    OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    while (off < len) {
        DWORD chunk = (DWORD)((len - off) > 65536u ? 65536u : (len - off));
        DWORD wrote = 0;
        if (!WriteFile(h, p + off, chunk, &wrote, NULL) || wrote == 0) {
            CloseHandle(h);
            return -1;
        }
        off += wrote;
    }
    CloseHandle(h);
    return 0;
#else
    FILE *f = fopen(path, "ab");
    size_t wrote;
    if (!f) return -1;
    wrote = len ? fwrite(data, 1, len, f) : 0;
    if (fclose(f) != 0) return -1;
    return wrote == len ? 0 : -1;
#endif
}

static void log_line(const char *msg) {
    char dir[PATH_CAP];
    char path[PATH_CAP + 32];
    char line[1200];
    unsigned long hr = 0, mn = 0, sc = 0, day = 0, mon = 0, yr = 0;
    if (!msg) msg = "";
    get_config_dir(dir, sizeof(dir));
    if (!dir[0]) return;
    (void)mkdir_p(dir);
    join_path(path, sizeof(path), dir, "log.txt");
#ifdef _WIN32
    {
        SYSTEMTIME st;
        GetLocalTime(&st);
        yr = st.wYear; mon = st.wMonth; day = st.wDay;
        hr = st.wHour; mn = st.wMinute; sc = st.wSecond;
    }
#else
    {
        time_t now = time(NULL);
        struct tm tmv;
        if (localtime_r(&now, &tmv)) {
            yr = (unsigned long)(tmv.tm_year + 1900);
            mon = (unsigned long)(tmv.tm_mon + 1);
            day = (unsigned long)tmv.tm_mday;
            hr = (unsigned long)tmv.tm_hour;
            mn = (unsigned long)tmv.tm_min;
            sc = (unsigned long)tmv.tm_sec;
        }
    }
#endif
    line[0] = 0;
    str_append_char(line, sizeof(line), '[');
    append_uint_pad(line, sizeof(line), day, 2);
    str_append_char(line, sizeof(line), '.');
    append_uint_pad(line, sizeof(line), mon, 2);
    str_append_char(line, sizeof(line), '.');
    append_uint_pad(line, sizeof(line), yr, 4);
    str_append_char(line, sizeof(line), ' ');
    append_uint_pad(line, sizeof(line), hr, 2);
    str_append_char(line, sizeof(line), ':');
    append_uint_pad(line, sizeof(line), mn, 2);
    str_append_char(line, sizeof(line), ':');
    append_uint_pad(line, sizeof(line), sc, 2);
    str_append(line, sizeof(line), "] ");
    str_append(line, sizeof(line), msg);
    str_append(line, sizeof(line), "\r\n");
    (void)append_bytes_file(path, line, strlen(line));
}

static void cfg_path(char *out, size_t cap) {
    char dir[PATH_CAP];
    get_config_dir(dir, sizeof(dir));
    join_path(out, cap, dir, "config.json");
}

static void cfg_load(void) {
    char path[PATH_CAP];
    static char json[JSON_CAP];
    cfg_defaults(&g_cfg);
    cfg_path(path, sizeof(path));
    if (read_text_file(path, json, sizeof(json)) != 0) {
        log_line("cfg_load: failed to read config.json (using defaults)");
        return;
    }
    apply_config_json(json, &g_cfg);
}

static int cfg_save(void) {
    char path[PATH_CAP];
    char dir[PATH_CAP];
    static char json[JSON_CAP];
    Jb jb;
    char tmp_path[PATH_CAP];
    get_config_dir(dir, sizeof(dir));
    (void)mkdir_p(dir);
    cfg_path(tmp_path, sizeof(tmp_path));
    str_copy(path, sizeof(path), tmp_path);
    jb_init(&jb, json, sizeof(json));
    cfg_to_json_jb(&jb, &g_cfg, 0);
    return write_text_file(path, json);
}

#ifdef _WIN32
// ============================================================
// Windows service (SCM)
// ============================================================

static int pn_stop_requested(void) {
    return InterlockedCompareExchange(&g_stop_flag, 0, 0) != 0;
}

static BOOL pn_run_cmd_wait(char *cmdline, DWORD *out_code) {
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    BOOL ok = CreateProcessA(NULL, cmdline, NULL, NULL, FALSE,
                             CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    if (!ok) return FALSE;
    DWORD wait = WaitForSingleObject(pi.hProcess, 15000);
    DWORD code = 1;
    if (wait == WAIT_OBJECT_0) {
        GetExitCodeProcess(pi.hProcess, &code);
    } else {
        TerminateProcess(pi.hProcess, 1);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (out_code) *out_code = code;
    return wait == WAIT_OBJECT_0;
}

/* Убирает старую автозагрузку v2.6.0 (задача планировщика PrintNum). */
static void pn_service_cleanup_legacy(void) {
    char cmd[512];
    DWORD code = 1;
    str_copy(cmd, sizeof(cmd), "schtasks.exe /Query /TN \"PrintNum\"");
    if (!pn_run_cmd_wait(cmd, &code) || code != 0) return;
    str_copy(cmd, sizeof(cmd), "schtasks.exe /Delete /TN \"PrintNum\" /F");
    pn_run_cmd_wait(cmd, &code);
}

static int pn_service_installed(void) {
    SC_HANDLE mgr = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!mgr) return 0;
    SC_HANDLE svc = OpenServiceW(mgr, PN_SERVICE_NAME, SERVICE_QUERY_STATUS);
    int ok = (svc != NULL);
    if (svc) CloseServiceHandle(svc);
    CloseServiceHandle(mgr);
    return ok;
}

static void pn_build_bin_path(wchar_t *out, size_t cap, const wchar_t *exe) {
    size_t n = 0;
    out[0] = 0;
    if (cap < 4) return;
    out[n++] = L'"';
    for (size_t i = 0; exe[i] && n + 14 < cap; i++) out[n++] = exe[i];
    out[n++] = L'"';
    {
        static const wchar_t suffix[] = L" --service";
        for (size_t i = 0; suffix[i] && n + 1 < cap; i++) out[n++] = suffix[i];
    }
    out[n] = 0;
}

static int pn_service_register(int start_now) {
    wchar_t exe[PATH_CAP];
    DWORD n = GetModuleFileNameW(NULL, exe, PATH_CAP);
    if (n == 0 || n >= PATH_CAP) {
        log_line("service_register: GetModuleFileNameW failed");
        return 0;
    }

    wchar_t bin[PATH_CAP + 64];
    pn_build_bin_path(bin, PATH_CAP + 64, exe);

    SC_HANDLE mgr = OpenSCManagerW(NULL, NULL,
                                   SC_MANAGER_CREATE_SERVICE |
                                   SC_MANAGER_CONNECT);
    if (!mgr) {
        log_line("service_register: OpenSCManager failed (нужны права администратора)");
        return 0;
    }

    SC_HANDLE svc = OpenServiceW(mgr, PN_SERVICE_NAME, SERVICE_ALL_ACCESS);
    int ok = 0;
    if (svc) {
        ok = ChangeServiceConfigW(svc, SERVICE_WIN32_OWN_PROCESS,
                                  SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
                                  bin, NULL, NULL, NULL, NULL, NULL,
                                  L"PrintNum") != 0;
    } else {
        svc = CreateServiceW(mgr, PN_SERVICE_NAME, L"PrintNum",
                             SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS,
                             SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
                             bin, NULL, NULL, NULL, NULL, NULL);
        ok = (svc != NULL);
    }
    if (!ok) {
        log_line("service_register: не удалось создать/обновить службу PrintNum");
        if (svc) CloseServiceHandle(svc);
        CloseServiceHandle(mgr);
        return 0;
    }

    SERVICE_DESCRIPTIONW desc;
    desc.lpDescription =
        L"PrintNum — служба печати этикеток ячеек и QR (HTTP 127.0.0.1:5000)";
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_DESCRIPTION, &desc);

    if (start_now) {
        if (!StartServiceW(svc, 0, NULL)) {
            if (GetLastError() != ERROR_SERVICE_ALREADY_RUNNING)
                log_line("service_register: служба установлена, но не запущена");
        }
    }

    CloseServiceHandle(svc);
    CloseServiceHandle(mgr);
    pn_service_cleanup_legacy();
    log_line("service_register: служба PrintNum установлена (автозапуск)");
    return 1;
}

static int pn_service_unregister(int stop_first) {
    SC_HANDLE mgr = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!mgr) {
        log_line("service_unregister: OpenSCManager failed (нужны права администратора)");
        return 0;
    }
    SC_HANDLE svc = OpenServiceW(mgr, PN_SERVICE_NAME,
                                 SERVICE_STOP | DELETE | SERVICE_QUERY_STATUS);
    if (!svc) {
        DWORD e = GetLastError();
        CloseServiceHandle(mgr);
        return e == ERROR_SERVICE_DOES_NOT_EXIST;
    }
    if (stop_first) {
        SERVICE_STATUS st;
        if (ControlService(svc, SERVICE_CONTROL_STOP, &st)) {
            for (int i = 0; i < 60; i++) {
                SERVICE_STATUS cur;
                if (!QueryServiceStatus(svc, &cur)) break;
                if (cur.dwCurrentState == SERVICE_STOPPED) break;
                Sleep(100);
            }
        }
    }
    int ok = DeleteService(svc) != 0;
    if (!ok && GetLastError() == ERROR_SERVICE_MARKED_FOR_DELETE) ok = 1;
    CloseServiceHandle(svc);
    CloseServiceHandle(mgr);
    if (ok) log_line("service_unregister: служба PrintNum удалена");
    return ok;
}

static VOID WINAPI service_ctrl_handler(DWORD ctrl) {
    switch (ctrl) {
        case SERVICE_CONTROL_STOP:
        case SERVICE_CONTROL_SHUTDOWN:
            if (g_svc_status.dwCurrentState != SERVICE_STOP_PENDING) {
                g_svc_status.dwCurrentState = SERVICE_STOP_PENDING;
                g_svc_status.dwControlsAccepted = 0;
                g_svc_status.dwCheckPoint = 0;
                g_svc_status.dwWaitHint = 8000;
                SetServiceStatus(g_svc_handle, &g_svc_status);
                InterlockedExchange(&g_stop_flag, 1);
            }
            break;
        case SERVICE_CONTROL_INTERROGATE:
            SetServiceStatus(g_svc_handle, &g_svc_status);
            break;
        default:
            break;
    }
}

static VOID WINAPI service_main(DWORD argc, LPWSTR *argv) {
    (void)argc;
    (void)argv;
    g_is_service = 1;
    InterlockedExchange(&g_stop_flag, 0);

    g_svc_handle = RegisterServiceCtrlHandlerW(PN_SERVICE_NAME,
                                               service_ctrl_handler);
    if (!g_svc_handle) return;

    memset(&g_svc_status, 0, sizeof(g_svc_status));
    g_svc_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_svc_status.dwCurrentState = SERVICE_START_PENDING;
    g_svc_status.dwCheckPoint = 1;
    g_svc_status.dwWaitHint = 3000;
    SetServiceStatus(g_svc_handle, &g_svc_status);

    log_line("=== PrintNum service starting ===");

    g_svc_status.dwCurrentState = SERVICE_RUNNING;
    g_svc_status.dwControlsAccepted =
        SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    g_svc_status.dwCheckPoint = 0;
    g_svc_status.dwWaitHint = 0;
    SetServiceStatus(g_svc_handle, &g_svc_status);

    run_server();

    g_svc_status.dwCurrentState = SERVICE_STOPPED;
    g_svc_status.dwControlsAccepted = 0;
    g_svc_status.dwCheckPoint = 0;
    g_svc_status.dwWaitHint = 0;
    SetServiceStatus(g_svc_handle, &g_svc_status);
}

static int start_service_dispatcher(void) {
    SERVICE_TABLE_ENTRYW table[2];
    table[0].lpServiceName = (LPWSTR)PN_SERVICE_NAME;
    table[0].lpServiceProc = service_main;
    table[1].lpServiceName = NULL;
    table[1].lpServiceProc = NULL;
    if (StartServiceCtrlDispatcherW(table)) return 1;
    g_is_service = 0;
    return 0;
}
#endif /* _WIN32 */

// ============================================================
// Paper / label layout
// ============================================================

typedef struct {
    int has_qr;
    int qr_size;       // modules per side (without quiet zone)
    int qr_module_px;
    int qr_side_px;    // (qr_size + 8) * qr_module_px
    int has_native_text;
    char native_text[256];
    char native_font[16];
    int native_x, native_y;
    int native_xmul, native_ymul;
} LabelInfo;

static int parse_paper(const char *s, int *w_mm, int *h_mm) {
    int wv = 0, hv = 0;
    const char *p = s;
    if (!s) return 0;
    if (*p < '0' || *p > '9') return 0;
    while (*p >= '0' && *p <= '9') {
        wv = wv * 10 + (int)(*p - '0');
        if (wv > 500) return 0;
        p++;
    }
    if (*p != '*') return 0;
    p++;
    if (*p < '0' || *p > '9') return 0;
    while (*p >= '0' && *p <= '9') {
        hv = hv * 10 + (int)(*p - '0');
        if (hv > 500) return 0;
        p++;
    }
    if (*p != 0) return 0;
    if (wv < 1 || hv < 1 || wv > 500 || hv > 500) return 0;
    *w_mm = wv;
    *h_mm = hv;
    return 1;
}

static int paper_to_px(const Config *c, int *w_px, int *h_px,
                       int *w_mm, int *h_mm) {
    int wm = 0, hm = 0, wp, hp;
    if (!parse_paper(c->paper, &wm, &hm)) return -1;
    wp = (int)((double)wm * 203.0 / 25.4 + 0.5);
    hp = (int)((double)hm * 203.0 / 25.4 + 0.5);
    if (wp < 1 || hp < 1 || wp > 4096 || hp > 4096) return -1;
    if (w_px) *w_px = wp;
    if (h_px) *h_px = hp;
    if (w_mm) *w_mm = wm;
    if (h_mm) *h_mm = hm;
    return 0;
}

static int count_digits(const char *s) {
    int n = 0;
    for (; *s; s++) {
        if (*s >= '0' && *s <= '9') n++;
    }
    return n;
}

static int number_is_bold(const Config *c, const char *text) {
    long long val = 0;
    int seen = 0;
    const char *p = text;
    if (!c->hybrid) return 0;
    if (*p == '-') p++;
    while (*p >= '0' && *p <= '9') {
        if (val < 1000000000LL) val = val * 10 + (long long)(*p - '0');
        seen = 1;
        p++;
    }
    if (!seen) return 0;
    return val >= (long long)c->expand;
}

static int fit_text_size(const char *text, int max_w, int max_h, int bold,
                         int start) {
    int sz = start;
    if (sz > 200) sz = 200;
    if (sz < 8) sz = 8;
    while (sz > 8) {
        int tw = canvas_text_width(text, sz, bold);
        int th = canvas_text_height(sz);
        if (tw <= max_w && th <= max_h) break;
        sz--;
    }
    return sz;
}

/* Checkerboard cell size for text with given digit count (old GDI parity). */
static int checker_cell_px_cfg(const Config *c, int digits) {
    double mm;
    int cell, cfg;
    if (digits <= 1) mm = 0.5;
    else if (digits == 2) mm = 0.25;
    else if (digits == 3) mm = 0.125;
    else mm = 0.05;
    cell = (int)(mm / 25.4 * 203.0 + 0.5);
    if (cell < 2) cell = 2;
    cfg = (int)(((double)c->checker_mm_x10 / 10.0) / 25.4 * 203.0 + 0.5);
    if (cfg >= 1 && cell > cfg) cell = cfg;
    return cell;
}

/* Contour thickness in pixels (outlineMm stored in 0.01 mm). */
static int outline_pen_px_cfg(const Config *c) {
    int pen = (int)(((double)c->outline_mm_x100 / 100.0) / 25.4 * 203.0 + 0.5);
    if (c->outline_mm_x100 > 0 && pen < 1) pen = 1;
    if (pen < 0) pen = 0;
    if (pen > 32) pen = 32;
    return pen;
}

static void draw_text_cfg(Canvas *c, const Config *cfg, int x, int y,
                          const char *text, int size, int bold) {
    if (!text || !text[0]) return;
    if (cfg && cfg->checker) {
        int cell = checker_cell_px_cfg(cfg, count_digits(text));
        int pen = cfg->outline ? outline_pen_px_cfg(cfg) : 0;
        canvas_draw_text_checker(c, x, y, text, size, bold, cell, pen);
    } else {
        canvas_draw_text(c, x, y, text, size, bold);
    }
}

static void draw_centered_text(Canvas *c, const Config *cfg, const char *text,
                               int x, int y, int w, int h,
                               int bold, int underline, int start_size) {
    int sz, tw, th, tx, ty;
    if (w < 1 || h < 1 || !text[0]) return;
    sz = fit_text_size(text, w, h, bold, start_size);
    tw = canvas_text_width(text, sz, bold);
    th = canvas_text_height(sz);
    tx = x + (w - tw) / 2;
    ty = y + (h - th) / 2;
    if (tx < 0) tx = 0;
    if (ty < 0) ty = 0;
    if (tx >= c->width_px) tx = c->width_px - 1;
    if (ty >= c->height_px) ty = c->height_px - 1;
    draw_text_cfg(c, cfg, tx, ty, text, sz, bold);
    if (underline) {
        int lw = tw;
        int lh = th / 12;
        int ly = ty + th + th / 10;
        int lx = tx;
        if (lh < 1) lh = 1;
        if (lw < 1) lw = 1;
        if (ly + lh > c->height_px) ly = c->height_px - lh;
        if (ly < 0) ly = 0;
        if (lx + lw > c->width_px) lw = c->width_px - lx;
        if (lw > 0) canvas_fill_rect(c, lx, ly, lw, lh, 1);
    }
}

typedef struct {
    char main_text[256];
    char header_text[256];
    int show_header;
    int force_left_header;
    int underline;
    int bold;
} TsplLabelText;

static int all_digits_str(const char *s) {
    if (!s || !s[0]) return 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return 0;
    }
    return 1;
}

/* Повторяет prepare_label_data() из GDI-сборки: idNum/endLine/hybrid. */
static void prepare_tspl_label_text(const Config *c, const char *text,
                                    TsplLabelText *out) {
    const char *dash;
    char raw_main[256];
    char raw_header[256];
    memset(out, 0, sizeof(*out));
    if (!text) text = "";

    if (text[0] == '-' && all_digits_str(text + 1)) {
        str_copy(out->main_text, sizeof(out->main_text), text);
        out->bold = number_is_bold(c, text);
        out->underline = c->end_line;
        if (!c->end_line) str_append(out->main_text, sizeof(out->main_text), ".");
        return;
    }

    raw_main[0] = 0;
    raw_header[0] = 0;
    dash = text;
    while (*dash && *dash != '-') dash++;
    if (*dash == '-') {
        size_t n = (size_t)(dash - text);
        if (n > 255) n = 255;
        memcpy(raw_main, text, n);
        raw_main[n] = 0;
        str_copy(raw_header, sizeof(raw_header), dash + 1);
    } else {
        str_copy(raw_main, sizeof(raw_main), text);
    }

    {
        int bold = number_is_bold(c, text);
        if (bold && raw_header[0]) {
            /* hybrid: мелкая первая часть с дефисом, крупная — вторая */
            str_copy(out->header_text, sizeof(out->header_text), raw_main);
            str_copy(out->main_text, sizeof(out->main_text), raw_header);
            out->force_left_header = 1;
            out->show_header = 1;
        } else {
            str_copy(out->main_text, sizeof(out->main_text), raw_main);
            out->show_header = raw_header[0] && c->id_num;
            if (out->show_header) {
                str_copy(out->header_text, sizeof(out->header_text), raw_header);
            }
        }
        out->bold = bold;
    }

    if (out->show_header && out->header_text[0]) {
        char tmp[260];
        tmp[0] = 0;
        if (out->force_left_header) {
            str_append(tmp, sizeof(tmp), out->header_text);
            str_append(tmp, sizeof(tmp), "-");
        } else {
            str_append(tmp, sizeof(tmp), "-");
            str_append(tmp, sizeof(tmp), out->header_text);
        }
        str_copy(out->header_text, sizeof(out->header_text), tmp);
    }

    out->underline = c->end_line;
    if (!c->end_line) str_append(out->main_text, sizeof(out->main_text), ".");
}

/* Мелкий колонтитул (idNum/hybrid) в правом верхнем углу области номера. */
static void draw_tspl_header(Canvas *out, const Config *c, const char *header,
                             int area_x, int area_w, int area_y, int h) {
    int start, sz, tw, tx, ty;
    if (!header || !header[0] || area_w < 8) return;
    start = h * 20 / 100;
    if (start < 8) start = 8;
    sz = fit_text_size(header, area_w, h / 3, 0, start);
    tw = canvas_text_width(header, sz, 0);
    tx = area_x + area_w - tw;
    if (tx < area_x) tx = area_x;
    ty = area_y < 0 ? 0 : area_y;
    draw_text_cfg(out, c, tx, ty, header, sz, 0);
}

/* TSPL built-in font cell sizes at multiplier 1 (from TSPL/TSPL2 manual). */
static int tspl_font_cell(const char *font, int *cw, int *ch) {
    if (!font || !font[0]) return 0;
    if (strcmp(font, "1") == 0) { *cw = 8;  *ch = 12; return 1; }
    if (strcmp(font, "2") == 0) { *cw = 12; *ch = 20; return 1; }
    if (strcmp(font, "3") == 0) { *cw = 16; *ch = 24; return 1; }
    if (strcmp(font, "4") == 0) { *cw = 24; *ch = 32; return 1; }
    if (strcmp(font, "5") == 0) { *cw = 32; *ch = 48; return 1; }
    if (strcmp(font, "6") == 0) { *cw = 14; *ch = 19; return 1; }
    if (strcmp(font, "7") == 0) { *cw = 21; *ch = 27; return 1; } /* OCR-B */
    if (strcmp(font, "8") == 0) { *cw = 21; *ch = 27; return 1; }
    return 0;
}

static int tspl_font_is_native(const Config *c) {
    if (!c || !c->tspl_font[0]) return 0;
    if (strcmp(c->tspl_font, "raster") == 0) return 0;
    if (strcmp(c->tspl_font, "0") == 0) return 0;
    {
        int cw, ch;
        return tspl_font_cell(c->tspl_font, &cw, &ch);
    }
}

/* Fits native TSPL TEXT into an area with integer multipliers and centers it.
 * Returns 1 if layout stored in info, 0 if it does not fit (raster fallback). */
static int layout_native_text(LabelInfo *info, const Config *c,
                              const char *text, int area_x, int area_y,
                              int area_w, int area_h) {
    int cw = 0, ch = 0, n, mx, my, m, tw, th, x, y;
    long long base_w;
    if (!info || !text || !text[0] || area_w <= 0 || area_h <= 0) return 0;
    if (!tspl_font_cell(c->tspl_font, &cw, &ch)) return 0;
    n = (int)strlen(text);
    if (n <= 0 || n > 200) return 0;
    base_w = (long long)n * (long long)cw;
    mx = (int)((long long)area_w / base_w);
    my = area_h / ch;
    m = mx < my ? mx : my;
    if (m < 1) return 0;
    if (m > 8) m = 8;
    tw = (int)base_w * m;
    th = ch * m;
    x = area_x + (area_w - tw) / 2;
    y = area_y + (area_h - th) / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    info->has_native_text = 1;
    str_copy(info->native_text, sizeof(info->native_text), text);
    str_copy(info->native_font, sizeof(info->native_font), c->tspl_font);
    info->native_x = x;
    info->native_y = y;
    info->native_xmul = m;
    info->native_ymul = m;
    return 1;
}

// Builds the "cell number + optional QR" label.
static int build_number_label(const Config *c, const char *text,
                              const char *qr_text, Canvas *out,
                              LabelInfo *info) {
    int w = 0, h = 0;
    const char *use_qr;
    if (info) memset(info, 0, sizeof(*info));
    if (paper_to_px(c, &w, &h, NULL, NULL) != 0) return -1;
    if (canvas_init(out, w, h) != 0) return -1;
    canvas_clear(out);

    TsplLabelText lt;
    prepare_tspl_label_text(c, text, &lt);

    use_qr = (c->qr_with_number && qr_text && qr_text[0]) ? qr_text : NULL;
    if (use_qr) {
        QrMatrix qr;
        int modules, margin_x, margin_y, avail_h, gap, digits, module_px;
        int side, qr_x, qr_y, text_w;
        if (qr_encode_text(use_qr, &qr) != 0) {
            canvas_free(out);
            return -1;
        }
        modules = qr.size + 8; // quiet zone 4 modules on every side
        margin_x = w * 5 / 100;
        margin_y = h * 5 / 100;
        if (margin_x < 1) margin_x = 1;
        if (margin_y < 1) margin_y = 1;
        avail_h = h - 2 * margin_y;
        if (avail_h < 1) avail_h = 1;
        gap = (int)(1.0 / 25.4 * 203.0 + 0.5); // ~1 mm = 8 px
        if (gap < 4) gap = 4;
        digits = count_digits(text);

        if (c->qr_module_px > 0) {
            int avail_w, max_by_h, max_by_w;
            module_px = (int)c->qr_module_px;
            if (module_px > 8) module_px = 8;
            max_by_h = avail_h / modules;
            avail_w = w - 2 * margin_x - gap - 24; // leave room for text
            max_by_w = avail_w > 0 ? avail_w / modules : 0;
            if (module_px > max_by_h) module_px = max_by_h;
            if (module_px > max_by_w) module_px = max_by_w;
            if (module_px < 1) module_px = 1;
        } else {
            int qr_percent = digits <= 3 ? 40 : 48;
            int target = (w - 2 * margin_x) * qr_percent / 100;
            if (target > avail_h) target = avail_h;
            module_px = target / modules;
            if (module_px < 1) module_px = 1;
        }
        if (module_px < 2) {
            log_line("WARNING: QR module_px < 2, may be unreadable");
        }

        side = modules * module_px;
        qr_x = w - margin_x - side;
        qr_y = (h - side) / 2;
        if (qr_x < 0) qr_x = 0;
        if (qr_y < 0) qr_y = 0;

        canvas_draw_qr(out, &qr,
                       qr_x + 4 * module_px, qr_y + 4 * module_px, module_px);
        if (info) {
            info->has_qr = 1;
            info->qr_size = qr.size;
            info->qr_module_px = module_px;
            info->qr_side_px = side;
        }

        text_w = qr_x - gap;
        if (text_w > 8) {
            int area_x = 4;
            int area_w = text_w - 8;
            int area_y = margin_y;
            int area_h = h - 2 * margin_y;
            if (area_h < 1) {
                area_y = 0;
                area_h = h;
            }
            if (area_w < 1) {
                area_x = 0;
                area_w = text_w;
            }
            if (!(tspl_font_is_native(c) &&
                  layout_native_text(info, c, lt.main_text, area_x, area_y,
                                     area_w, area_h))) {
                draw_centered_text(out, c, lt.main_text, area_x, area_y, area_w, area_h,
                                   lt.bold, lt.underline, area_h);
            }
            if (lt.show_header) {
                draw_tspl_header(out, c, lt.header_text, area_x, area_w, area_y, h);
            }
        }
    } else {
        int margin_x = w * 5 / 100;
        int margin_y = h * 5 / 100;
        int area_w, area_h;
        if (margin_x < 4) margin_x = 4;
        if (margin_y < 4) margin_y = 4;
        area_w = w - 2 * margin_x;
        area_h = h - 2 * margin_y;
        if (area_w < 1) {
            margin_x = 0;
            area_w = w;
        }
        if (area_h < 1) {
            margin_y = 0;
            area_h = h;
        }
        if (!(tspl_font_is_native(c) &&
              layout_native_text(info, c, lt.main_text, margin_x, margin_y,
                                 area_w, area_h))) {
            draw_centered_text(out, c, lt.main_text, margin_x, margin_y, area_w, area_h,
                               lt.bold, lt.underline, area_h);
        }
        if (lt.show_header) {
            draw_tspl_header(out, c, lt.header_text, margin_x, area_w, margin_y, h);
        }
    }
    return 0;
}

// Builds the combined QR label for /print-barcode, matching the old GDI
// draw_qr_label_core layout: two QR codes (left and right), text centered
// between them in two lines — the last 4 chars are bold.
static int build_barcode_label(const Config *c, const char *text,
                               Canvas *out, LabelInfo *info) {
    int w = 0, h = 0;
    QrMatrix qr;
    int qr_modules, margin_x, gap_between, prefix_size, suffix_size;
    int module_px, qr_side, left_x, right_x, qr_y;
    int n, split, quiet_px, text_gap, center_left, center_right, center_w, cx;
    char prefix[256], suffix[256];
    if (info) memset(info, 0, sizeof(*info));
    if (paper_to_px(c, &w, &h, NULL, NULL) != 0) return -1;
    if (qr_encode_text(text, &qr) != 0) return -1;
    if (canvas_init(out, w, h) != 0) return -1;
    canvas_clear(out);

    qr_modules = qr.size + 8; /* quiet zone 4 modules on each side */
    margin_x = (int)(0.5 / 25.4 * 203.0 + 0.5);          /* 0.5 mm = 4 px */
    if (margin_x < 1) margin_x = 1;
    gap_between = (int)(0.125 / 25.4 * 203.0 + 0.5);     /* 0.125 mm = 1 px */
    if (gap_between < 0) gap_between = 0;
    prefix_size = (int)(4.0 / 25.4 * 203.0 + 0.5);       /* 4 mm = 32 px */
    suffix_size = (int)(6.0 / 25.4 * 203.0 + 0.5);       /* 6 mm = 48 px */
    if (prefix_size < 8) prefix_size = 8;
    if (suffix_size < 10) suffix_size = 10;

    /* Module size: configured qrModulePx (clamped to fit), or 0 = auto. */
    if (c->qr_module_px > 0) {
        module_px = (int)c->qr_module_px;
        if (module_px > 8) module_px = 8;
    } else {
        const int min_text_w = 88;
        int avail_w = w - 2 * margin_x - min_text_w;
        int avail_h = h - 4;
        int by_w = avail_w > 0 ? avail_w / (2 * qr_modules) : 0;
        int by_h = avail_h > 0 ? avail_h / qr_modules : 0;
        module_px = by_w < by_h ? by_w : by_h;
        if (module_px < 1) module_px = 1;
    }
    {
        const int min_text_w = 88;
        int avail_w = w - 2 * margin_x - min_text_w;
        int avail_h = h - 4;
        int max_w = avail_w > 0 ? avail_w / (2 * qr_modules) : 0;
        int max_h = avail_h > 0 ? avail_h / qr_modules : 0;
        if (module_px > max_w) module_px = max_w;
        if (module_px > max_h) module_px = max_h;
        if (module_px < 1) module_px = 1;
    }
    if (module_px < 2) {
        log_line("WARNING: QR module_px < 2, may be unreadable");
    }

    qr_side = qr_modules * module_px;
    left_x = margin_x;
    right_x = w - margin_x - qr_side;
    qr_y = (h - qr_side) / 2;
    if (left_x < 0) left_x = 0;
    if (right_x < left_x) right_x = left_x;
    if (qr_y < 0) qr_y = 0;

    canvas_draw_qr(out, &qr, left_x + 4 * module_px, qr_y + 4 * module_px,
                   module_px);
    canvas_draw_qr(out, &qr, right_x + 4 * module_px, qr_y + 4 * module_px,
                   module_px);
    if (info) {
        info->has_qr = 1;
        info->qr_size = qr.size;
        info->qr_module_px = module_px;
        info->qr_side_px = qr_side;
    }

    /* Center area between the two QRs: prefix (all but last 4 chars) on the
     * first line, suffix (last 4 chars) bold on the second line. */
    quiet_px = 4 * module_px;
    text_gap = 2 * module_px + gap_between;
    center_left = left_x + quiet_px + qr.size * module_px + text_gap;
    center_right = right_x + quiet_px - text_gap;
    center_w = center_right - center_left;
    cx = (center_left + center_right) / 2;

    n = (int)strlen(text);
    split = n > 4 ? n - 4 : 0;
    if (split > 255) split = 255;
    memcpy(prefix, text, (size_t)split);
    prefix[split] = 0;
    {
        int slen = n - split;
        if (slen > 255) slen = 255;
        memcpy(suffix, text + split, (size_t)slen);
        suffix[slen] = 0;
    }

    if (center_w > 0 && (prefix[0] || suffix[0])) {
        int ph, sh, line_gap, total_h, y0;
        while (prefix[0] && prefix_size > 8 &&
               canvas_text_width(prefix, prefix_size, 0) > center_w) {
            prefix_size--;
        }
        while (suffix[0] && suffix_size > 10 &&
               canvas_text_width(suffix, suffix_size, 1) > center_w) {
            suffix_size--;
        }
        ph = canvas_text_height(prefix_size);
        sh = canvas_text_height(suffix_size);
        line_gap = 2;
        total_h = ph + line_gap + sh;
        y0 = (h - total_h) / 2;
        if (prefix[0]) {
            int tw = canvas_text_width(prefix, prefix_size, 0);
            int tx = cx - tw / 2;
            if (tx < 0) tx = 0;
            canvas_draw_text(out, tx, y0, prefix, prefix_size, 0);
        }
        if (suffix[0]) {
            int tw = canvas_text_width(suffix, suffix_size, 1);
            int tx = cx - tw / 2;
            if (tx < 0) tx = 0;
            canvas_draw_text(out, tx, y0 + ph + line_gap, suffix, suffix_size, 1);
        }
    }
    return 0;
}

static int make_tspl_options(const Config *c, const LabelInfo *info,
                             TsplOptions *opt) {
    int wm = 0, hm = 0;
    if (!parse_paper(c->paper, &wm, &hm)) return -1;
    tspl_options_default(opt);
    opt->width_mm = wm;
    opt->height_mm = hm;
    if (c->label_gap_mm_x10 > 0) {
        opt->gap_mm = (int)((c->label_gap_mm_x10 + 5) / 10);
    } else {
        opt->gap_mm = 3;
    }
    opt->direction = 1;
    opt->copies = 1;
    if (info && info->has_native_text) {
        opt->text = info->native_text;
        opt->text_x = info->native_x;
        opt->text_y = info->native_y;
        opt->text_x_mul = info->native_xmul;
        opt->text_y_mul = info->native_ymul;
        str_copy(opt->font, sizeof(opt->font), info->native_font);
    }
    return 0;
}

// ============================================================
// Preview (PBM) and printing
// ============================================================

static unsigned long long now_tick_ms(void) {
#ifdef _WIN32
    return (unsigned long long)GetTickCount();
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return (unsigned long long)ts.tv_sec * 1000ULL +
               (unsigned long long)(ts.tv_nsec / 1000000L);
    }
    return (unsigned long long)time(NULL) * 1000ULL;
#endif
}

static unsigned long long next_tick(void) {
    static unsigned long long last = 0;
    unsigned long long t = now_tick_ms();
    if (t <= last) t = last + 1;
    last = t;
    return t;
}

static int save_preview_label(const Config *c, const char *text,
                              const char *qr, int barcode_mode) {
    Canvas cv;
    char safe[300];
    char name[512];
    char path[PATH_CAP];
    size_t k = 0;
    int rc;

    if (barcode_mode) {
        rc = build_barcode_label(c, text, &cv, NULL);
    } else {
        rc = build_number_label(c, text, qr, &cv, NULL);
    }
    if (rc != 0) {
        log_line("preview: label render failed");
        return -1;
    }
    if (mkdir_p(c->preview_dir) != 0) {
        canvas_free(&cv);
        log_line("preview: failed to create previewDir");
        return -1;
    }

    for (size_t i = 0; text[i] && k + 1 < sizeof(safe); i++) {
        char ch = text[i];
        if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') ||
            (ch >= 'A' && ch <= 'Z') || ch == '-') {
            safe[k++] = ch;
        }
    }
    safe[k] = 0;

    name[0] = 0;
    str_append(name, sizeof(name), "label_");
    str_append(name, sizeof(name), safe);
    str_append_char(name, sizeof(name), '_');
    append_uint(name, sizeof(name), next_tick());
    str_append(name, sizeof(name), ".pbm");
    join_path(path, sizeof(path), c->preview_dir, name);

    rc = canvas_save_pbm(&cv, path);
    canvas_free(&cv);
    if (rc != 0) {
        char msg[PATH_CAP + 64];
        str_copy(msg, sizeof(msg), "preview: failed to save ");
        str_append(msg, sizeof(msg), path);
        log_line(msg);
        return -1;
    }
    log_line("preview saved");
    return 0;
}

static int print_label_canvas(const Config *c, Canvas *cv, const LabelInfo *info) {
    TsplOptions opt;
    uint8_t *buf = NULL;
    size_t len = 0;
    int trc;

    if (make_tspl_options(c, info, &opt) != 0) return -1;
    if (tspl_build(cv, &opt, &buf, &len) != 0) {
        log_line("print: tspl_build failed");
        return -1;
    }
    trc = transport_send_raw(c->printer, buf, len);
    free(buf);
    if (trc != 0) {
        char msg[512];
        str_copy(msg, sizeof(msg), "print: transport failed: ");
        str_append(msg, sizeof(msg), transport_last_error());
        log_line(msg);
        return -1;
    }
    return 0;
}

// ============================================================
// Socket helpers
// ============================================================

static void set_recv_timeout(pn_socket_t s, int ms) {
#ifdef _WIN32
    DWORD tv = (DWORD)ms;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof(tv));
#else
    struct timeval tv;
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const void *)&tv, sizeof(tv));
#endif
}

static void set_reuseaddr(pn_socket_t s) {
#ifdef _WIN32
    BOOL reuse = TRUE;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof(reuse));
#else
    int reuse = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const void *)&reuse, sizeof(reuse));
#endif
}

static void pn_sleep_ms(int ms) {
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

static int send_all(pn_socket_t s, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        int n = (int)send(s, buf + off, (int)(len - off), 0);
        if (n < 0) {
#ifndef _WIN32
            if (errno == EINTR) continue;
#endif
            return -1;
        }
        if (n == 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

// ============================================================
// HTTP
// ============================================================

enum {
    M_GET = 0,
    M_POST = 1,
    M_OPTIONS = 2,
    M_OTHER = 3
};

typedef struct {
    int method;
    char path[256];
    char body[BODY_MAX + 1];
    int body_len;
} Request;

static const char *status_text(int status) {
    switch (status) {
        case 200: return "OK";
        case 204: return "No Content";
        case 400: return "Bad Request";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 503: return "Service Unavailable";
        default:  return "Internal Server Error";
    }
}

static void send_response(pn_socket_t s, int status, const char *ctype,
                          const char *body, size_t body_len) {
    char head[1024];
    head[0] = 0;
    str_append(head, sizeof(head), "HTTP/1.1 ");
    append_ll(head, sizeof(head), status);
    str_append_char(head, sizeof(head), ' ');
    str_append(head, sizeof(head), status_text(status));
    str_append(head, sizeof(head),
               "\r\nAccess-Control-Allow-Origin: *\r\n"
               "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
               "Access-Control-Allow-Headers: Content-Type\r\n"
               "Content-Type: ");
    str_append(head, sizeof(head), ctype);
    str_append(head, sizeof(head), "\r\nContent-Length: ");
    append_uint(head, sizeof(head), (unsigned long long)body_len);
    str_append(head, sizeof(head), "\r\nConnection: close\r\n\r\n");
    (void)send_all(s, head, strlen(head));
    if (body_len > 0 && body) (void)send_all(s, body, body_len);
}

static void send_json(pn_socket_t s, int status, const char *json) {
    send_response(s, status, "application/json; charset=utf-8", json, strlen(json));
}

static void send_text(pn_socket_t s, int status, const char *text) {
    send_response(s, status, "text/plain; charset=utf-8", text, strlen(text));
}

static int find_header_end(const char *buf, int total) {
    for (int i = 0; i + 3 < total; i++) {
        if (buf[i] == '\r' && buf[i + 1] == '\n' &&
            buf[i + 2] == '\r' && buf[i + 3] == '\n') {
            return i + 4;
        }
    }
    return -1;
}

static int parse_content_length(const char *buf, int hdr_len,
                                int *out_len, int *have) {
    static const char name[] = "Content-Length";
    const int nlen = 14;
    int i = 0;
    *out_len = 0;
    *have = 0;
    while (i < hdr_len) {
        int line_start = i;
        int line_end;
        while (i < hdr_len && buf[i] != '\r' && buf[i] != '\n') i++;
        line_end = i;
        while (i < hdr_len && (buf[i] == '\r' || buf[i] == '\n')) i++;
        if (line_end - line_start > nlen &&
            buf[line_start + nlen] == ':' &&
            ascii_ieq_n(buf + line_start, name, nlen)) {
            int p = line_start + nlen + 1;
            long v = 0;
            int digits = 0;
            while (p < line_end && (buf[p] == ' ' || buf[p] == '\t')) p++;
            while (p < line_end && buf[p] >= '0' && buf[p] <= '9') {
                int d = (int)(buf[p] - '0');
                if (v > (BODY_MAX - d) / 10) return -1;
                v = v * 10 + d;
                digits = 1;
                p++;
            }
            *have = 1;
            *out_len = digits ? (int)v : 0;
        }
    }
    return 0;
}

static int read_request(pn_socket_t s, Request *r) {
    static char buf[REQ_MAX];
    int total = 0;
    int hdr_len = -1;
    int have_len = 0;
    int content_len = 0;
    int line_end, sp1, p, start, plen, body_bytes;

    set_recv_timeout(s, 5000);

    while (total < REQ_MAX - 1) {
        int n = (int)recv(s, buf + total, REQ_MAX - 1 - total, 0);
        if (n < 0) {
#ifndef _WIN32
            if (errno == EINTR) continue;
#endif
            break;
        }
        if (n == 0) break;
        total += n;
        buf[total] = 0;

        if (hdr_len < 0) {
            int he = find_header_end(buf, total);
            if (he > 0) {
                if (he > HEADER_MAX) return -1;
                hdr_len = he;
                if (parse_content_length(buf, hdr_len,
                                         &content_len, &have_len) != 0)
                    return -1;
            }
        }
        if (hdr_len >= 0) {
            int avail = total - hdr_len;
            if (!have_len || avail >= content_len) break;
        }
    }
    if (total <= 0 || hdr_len < 0) return -1;
    if (have_len && total - hdr_len < content_len) return -1;

    line_end = 0;
    while (line_end < total && buf[line_end] != '\r' &&
           buf[line_end] != '\n') line_end++;
    sp1 = -1;
    for (int i = 0; i < line_end; i++) {
        if (buf[i] == ' ') {
            sp1 = i;
            break;
        }
    }
    if (sp1 <= 0) return -1;

    r->method = M_OTHER;
    if (sp1 == 3 && memcmp(buf, "GET", 3) == 0) r->method = M_GET;
    else if (sp1 == 4 && memcmp(buf, "POST", 4) == 0) r->method = M_POST;
    else if (sp1 == 7 && memcmp(buf, "OPTIONS", 7) == 0) r->method = M_OPTIONS;

    p = sp1 + 1;
    while (p < line_end && buf[p] == ' ') p++;
    start = p;
    while (p < line_end && buf[p] != ' ' && buf[p] != '?') p++;
    plen = p - start;
    if (plen <= 0 || plen >= (int)sizeof(r->path)) return -1;
    memcpy(r->path, buf + start, (size_t)plen);
    r->path[plen] = 0;

    body_bytes = have_len ? content_len : (total - hdr_len);
    if (body_bytes > BODY_MAX) return -1;
    if (body_bytes < 0) body_bytes = 0;
    if (hdr_len + body_bytes > total) body_bytes = total - hdr_len;
    if (body_bytes > 0) {
        memcpy(r->body, buf + hdr_len, (size_t)body_bytes);
    }
    r->body[body_bytes] = 0;
    r->body_len = body_bytes;
    return 0;
}

static PrinterDevice g_printers[16];
static char g_json[JSON_CAP];

static void send_config_api(pn_socket_t s, int status) {
    Jb jb;
    jb_init(&jb, g_json, sizeof(g_json));
    cfg_to_json_jb(&jb, &g_cfg, 1);
    send_json(s, status, g_json);
}

// ============================================================
// macOS / POSIX: автозагрузка (launchd) и автообновление расширения
// ============================================================

#ifndef _WIN32

static int pn_manifest_exists(const char *dir) {
    char path[PATH_CAP * 2];
    char buf[4096];
    join_path(path, sizeof(path), dir, "manifest.json");
    if (read_text_file(path, buf, sizeof(buf)) != 0) return 0;
    return strstr(buf, "PrintNum") != NULL;
}

static int pn_exe_path(char *out, size_t cap) {
#ifdef __APPLE__
    char buf[PATH_CAP];
    uint32_t sz = (uint32_t)sizeof(buf);
    char resolved[PATH_CAP];
    if (_NSGetExecutablePath(buf, &sz) != 0) return -1;
    if (realpath(buf, resolved)) str_copy(out, cap, resolved);
    else str_copy(out, cap, buf);
    return 0;
#else
    ssize_t n = readlink("/proc/self/exe", out, cap - 1);
    if (n <= 0) return -1;
    out[n] = 0;
    return 0;
#endif
}

static void pn_dirname(char *path) {
    char *slash = strrchr(path, '/');
    if (slash == path) slash[1] = 0;
    else if (slash) *slash = 0;
}

static char *pn_read_whole_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    long sz;
    char *buf;
    size_t got;
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    sz = ftell(f);
    if (sz < 0 || sz > 8 * 1024 * 1024) { fclose(f); return NULL; }
    rewind(f);
    buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[got] = 0;
    if (out_len) *out_len = got;
    return buf;
}

static int pn_read_json_string(const char **pp, char *out, size_t cap) {
    const char *p = *pp;
    size_t n = 0;
    if (*p != '"') return 0;
    p++;
    while (*p && *p != '"') {
        char ch = *p++;
        if (ch == '\\') {
            if (!*p) break;
            ch = *p++;
            if (ch == 'n') ch = '\n';
            else if (ch == 'r') ch = '\r';
            else if (ch == 't') ch = '\t';
        }
        if (n + 1 < cap) out[n++] = ch;
    }
    if (*p != '"') return 0;
    out[n] = 0;
    *pp = p + 1;
    return 1;
}

static int pn_extension_dir_from_prefs_file(const char *prefs_path,
                                            char *out, size_t cap) {
    char *text = pn_read_whole_file(prefs_path, NULL);
    const char *p;
    if (!text) return 0;
    p = text;
    while ((p = strstr(p, "\"path\"")) != NULL) {
        const char *q = p + 6;
        char cand[PATH_CAP];
        while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
        if (*q != ':') { p = q; continue; }
        q++;
        while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
        if (!pn_read_json_string(&q, cand, sizeof(cand))) {
            p = q;
            continue;
        }
        p = q;
        if (strstr(cand, "/Extensions/")) continue;
        if (pn_manifest_exists(cand)) {
            str_copy(out, cap, cand);
            free(text);
            return 1;
        }
    }
    free(text);
    return 0;
}

static int pn_find_extension_dir(char *out, size_t cap) {
    const char *env = getenv("PRINTNUM_EXTENSION_DIR");
    char exe[PATH_CAP];
    char cand[PATH_CAP * 2];
    if (env && env[0] && pn_manifest_exists(env)) {
        str_copy(out, cap, env);
        return 0;
    }
    if (pn_exe_path(exe, sizeof(exe)) == 0) {
        pn_dirname(exe);
        join_path(cand, sizeof(cand), exe, "extension");
        if (pn_manifest_exists(cand)) { str_copy(out, cap, cand); return 0; }
        join_path(cand, sizeof(cand), exe, "../extension");
        if (pn_manifest_exists(cand)) { str_copy(out, cap, cand); return 0; }
    }
    {
        const char *home = getenv("HOME");
        static const char *suffixes[] = {
            "/Library/Application Support/Google/Chrome",
            "/Library/Application Support/Chromium",
            "/Library/Application Support/Microsoft Edge",
            "/Library/Application Support/Supermium",
            "/Library/Application Support/com.operasoftware.Opera"
        };
        if (home && home[0]) {
            for (size_t si = 0; si < sizeof(suffixes) / sizeof(suffixes[0]); si++) {
                char base[PATH_CAP];
                DIR *bd;
                struct dirent *de;
                str_copy(base, sizeof(base), home);
                str_append(base, sizeof(base), suffixes[si]);
                bd = opendir(base);
                if (!bd) continue;
                while ((de = readdir(bd)) != NULL) {
                    char prof[PATH_CAP];
                    char pref[PATH_CAP * 2];
                    if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
                        continue;
                    join_path(prof, sizeof(prof), base, de->d_name);
                    join_path(pref, sizeof(pref), prof, "Preferences");
                    if (pn_extension_dir_from_prefs_file(pref, out, cap)) {
                        closedir(bd);
                        return 0;
                    }
                    join_path(pref, sizeof(pref), prof, "Secure Preferences");
                    if (pn_extension_dir_from_prefs_file(pref, out, cap)) {
                        closedir(bd);
                        return 0;
                    }
                }
                closedir(bd);
            }
        }
    }
    return -1;
}

static void pn_sh_quote(char *out, size_t cap, const char *s) {
    str_copy(out, cap, "'");
    for (; *s && strlen(out) + 5 < cap; s++) {
        if (*s == '\'') str_append(out, cap, "'\\''");
        else str_append_char(out, cap, *s);
    }
    str_append(out, cap, "'");
}

static int pn_system_status(const char *cmd) {
    int rc = system(cmd);
    if (rc < 0) return -1;
#ifndef _WIN32
    if (WIFEXITED(rc)) return WEXITSTATUS(rc);
    return -1;
#else
    return rc;
#endif
}

static int pn_remove_tree(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return 0;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (d) {
            struct dirent *de;
            while ((de = readdir(d)) != NULL) {
                char child[PATH_CAP * 2];
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
                    continue;
                join_path(child, sizeof(child), path, de->d_name);
                pn_remove_tree(child);
            }
            closedir(d);
        }
        rmdir(path);
    } else {
        unlink(path);
    }
    return 0;
}

static int pn_copy_tree(const char *src, const char *dst) {
    struct stat st;
    if (lstat(src, &st) != 0) return -1;
    if (S_ISDIR(st.st_mode)) {
        DIR *d;
        struct dirent *de;
        if (mkdir_p(dst) != 0) return -1;
        d = opendir(src);
        if (!d) return -1;
        while ((de = readdir(d)) != NULL) {
            char s_path[PATH_CAP * 2], d_path[PATH_CAP * 2];
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
                continue;
            join_path(s_path, sizeof(s_path), src, de->d_name);
            join_path(d_path, sizeof(d_path), dst, de->d_name);
            if (pn_copy_tree(s_path, d_path) != 0) {
                closedir(d);
                return -1;
            }
        }
        closedir(d);
        return 0;
    }
    if (S_ISREG(st.st_mode)) {
        FILE *in = fopen(src, "rb");
        FILE *out;
        char buf[8192];
        size_t n;
        if (!in) return -1;
        out = fopen(dst, "wb");
        if (!out) { fclose(in); return -1; }
        while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
            if (fwrite(buf, 1, n, out) != n) {
                fclose(in); fclose(out); return -1;
            }
        }
        if (fclose(in) != 0 || fclose(out) != 0) return -1;
        chmod(dst, st.st_mode & 0777);
        return 0;
    }
    return 0;
}

static int pn_update_version_valid(const char *v) {
    size_t i, n = strlen(v);
    if (n < 1 || n > 64) return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)v[i];
        int alpha = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                    (c >= 'a' && c <= 'z');
        if (i == 0) { if (!alpha) return 0; }
        else if (!alpha && c != '.' && c != '_' && c != '-') return 0;
    }
    return 1;
}

static int pn_update_url_valid(const char *u) {
    const char *prefix = "https://github.com/SergeiKabak/cPrintNum/releases/download/";
    size_t plen = strlen(prefix), n = strlen(u), i;
    if (n <= plen || n > 512) return 0;
    if (strncmp(u, prefix, plen) != 0) return 0;
    for (i = plen; i < n; i++) {
        unsigned char c = (unsigned char)u[i];
        int ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                 (c >= 'a' && c <= 'z') ||
                 strchr("._-/%?~#&=+", (int)c) != NULL;
        if (!ok) return 0;
    }
    return 1;
}

static int pn_update_extension_posix(const char *version, const char *url,
                                     char *err, size_t errcap) {
    char ext_dir[PATH_CAP];
    char url_buf[600];
    char tmp_dir[PATH_CAP];
    char zip_path[PATH_CAP * 2];
    char extract_dir[PATH_CAP * 2];
    char manifest[PATH_CAP * 2];
    char staging[PATH_CAP * 2];
    char backup[PATH_CAP * 2];
    char q1[PATH_CAP * 2], q2[PATH_CAP * 2];
    char cmd[PATH_CAP * 6];
    struct stat st;
    char *slash;
    int rc;

    if (!pn_update_version_valid(version)) {
        if (err && errcap) str_copy(err, errcap, "bad version");
        return -1;
    }
    if (url && url[0]) {
        if (!pn_update_url_valid(url)) {
            if (err && errcap) str_copy(err, errcap, "bad url");
            return -1;
        }
        str_copy(url_buf, sizeof(url_buf), url);
    } else {
        snprintf(url_buf, sizeof(url_buf),
                 "https://github.com/SergeiKabak/cPrintNum/releases/download/v%s/printnum-extension-%s.zip",
                 version, version);
        if (!pn_update_url_valid(url_buf)) {
            if (err && errcap) str_copy(err, errcap, "bad version");
            return -1;
        }
    }

    if (pn_find_extension_dir(ext_dir, sizeof(ext_dir)) != 0) {
        if (err && errcap) str_copy(err, errcap, "extension dir not found");
        return -1;
    }
    log_line("update-extension: starting");

    snprintf(tmp_dir, sizeof(tmp_dir), "/tmp/printnum-update-%ld",
             (long)getpid());
    pn_remove_tree(tmp_dir);
    if (mkdir(tmp_dir, 0700) != 0) {
        if (err && errcap) str_copy(err, errcap, "tmp dir failed");
        return -1;
    }
    join_path(zip_path, sizeof(zip_path), tmp_dir, "extension.zip");
    join_path(extract_dir, sizeof(extract_dir), tmp_dir, "extract");

    pn_sh_quote(q1, sizeof(q1), zip_path);
    pn_sh_quote(q2, sizeof(q2), url_buf);
    snprintf(cmd, sizeof(cmd),
             "/usr/bin/curl -fsSL --max-time 120 -o %s %s >/dev/null 2>&1",
             q1, q2);
    rc = pn_system_status(cmd);
    if (rc != 0 || stat(zip_path, &st) != 0 || st.st_size < 1000) {
        if (err && errcap) str_copy(err, errcap, "download failed");
        pn_remove_tree(tmp_dir);
        return -1;
    }

    if (mkdir_p(extract_dir) != 0) {
        if (err && errcap) str_copy(err, errcap, "mkdir failed");
        pn_remove_tree(tmp_dir);
        return -1;
    }
    pn_sh_quote(q1, sizeof(q1), zip_path);
    pn_sh_quote(q2, sizeof(q2), extract_dir);
    snprintf(cmd, sizeof(cmd),
             "/usr/bin/unzip -q -o %s -d %s >/dev/null 2>&1", q1, q2);
    rc = pn_system_status(cmd);
    if (rc != 0) {
        if (err && errcap) str_copy(err, errcap, "unzip failed");
        pn_remove_tree(tmp_dir);
        return -1;
    }

    join_path(manifest, sizeof(manifest), extract_dir, "manifest.json");
    if (stat(manifest, &st) != 0) {
        if (err && errcap) str_copy(err, errcap, "manifest not found");
        pn_remove_tree(tmp_dir);
        return -1;
    }

    str_copy(staging, sizeof(staging), ext_dir);
    slash = strrchr(staging, '/');
    if (!slash) {
        if (err && errcap) str_copy(err, errcap, "bad extension path");
        pn_remove_tree(tmp_dir);
        return -1;
    }
    *slash = 0;
    snprintf(staging + strlen(staging), sizeof(staging) - strlen(staging),
             "/extension.new-%ld", (long)getpid());
    snprintf(backup + 0, sizeof(backup), "%s", staging);
    slash = strrchr(backup, '/');
    if (slash) {
        snprintf(slash + 1, sizeof(backup) - (size_t)(slash + 1 - backup),
                 "extension.old-%ld", (long)getpid());
    }

    pn_remove_tree(staging);
    pn_remove_tree(backup);
    if (pn_copy_tree(extract_dir, staging) != 0) {
        if (err && errcap) str_copy(err, errcap, "staging failed");
        pn_remove_tree(staging);
        pn_remove_tree(tmp_dir);
        return -1;
    }

    if (rename(ext_dir, backup) != 0) {
        if (err && errcap) str_copy(err, errcap, "backup failed");
        pn_remove_tree(staging);
        pn_remove_tree(tmp_dir);
        return -1;
    }
    if (rename(staging, ext_dir) != 0) {
        rename(backup, ext_dir);
        pn_remove_tree(staging);
        pn_remove_tree(tmp_dir);
        if (err && errcap) str_copy(err, errcap, "replace failed");
        return -1;
    }
    pn_remove_tree(backup);
    pn_remove_tree(tmp_dir);
    log_line("update-extension: OK");
    return 0;
}

#ifdef __APPLE__
static void pn_mac_plist_path(char *out, size_t cap) {
    const char *home = getenv("HOME");
    str_copy(out, cap, home ? home : "");
    str_append(out, cap, "/Library/LaunchAgents/com.printnum.service.plist");
}

static int pn_mac_autostart_installed(void) {
    char path[PATH_CAP];
    struct stat st;
    pn_mac_plist_path(path, sizeof(path));
    return stat(path, &st) == 0;
}

static void pn_xml_escape(char *out, size_t cap, const char *s) {
    out[0] = 0;
    for (; *s; s++) {
        if (*s == '&') str_append(out, cap, "&amp;");
        else if (*s == '<') str_append(out, cap, "&lt;");
        else if (*s == '>') str_append(out, cap, "&gt;");
        else if (*s == '"') str_append(out, cap, "&quot;");
        else str_append_char(out, cap, *s);
    }
}

static int pn_mac_autostart_install(char *out_path, size_t cap) {
    char exe[PATH_CAP];
    char plist[PATH_CAP];
    char dir[PATH_CAP];
    char esc[PATH_CAP * 2];
    char xml[8192];
    const char *home = getenv("HOME");
    if (!home || !home[0]) return -1;
    if (pn_exe_path(exe, sizeof(exe)) != 0) return -1;
    pn_mac_plist_path(plist, sizeof(plist));
    str_copy(dir, sizeof(dir), plist);
    pn_dirname(dir);
    if (mkdir_p(dir) != 0) return -1;
    pn_xml_escape(esc, sizeof(esc), exe);
    snprintf(xml, sizeof(xml),
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
        "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\">\n<dict>\n"
        "  <key>Label</key><string>com.printnum.service</string>\n"
        "  <key>ProgramArguments</key>\n  <array>\n"
        "    <string>%s</string>\n"
        "    <string>--service</string>\n"
        "  </array>\n"
        "  <key>RunAtLoad</key><true/>\n"
        "  <key>StandardOutPath</key><string>/tmp/printnum-mac.out.log</string>\n"
        "  <key>StandardErrorPath</key><string>/tmp/printnum-mac.err.log</string>\n"
        "</dict>\n</plist>\n", esc);
    if (write_text_file(plist, xml) != 0) return -1;
    if (out_path && cap) str_copy(out_path, cap, plist);
    return 0;
}

static int pn_mac_autostart_uninstall(void) {
    char plist[PATH_CAP];
    char q[PATH_CAP * 2];
    char cmd[PATH_CAP * 3];
    pn_mac_plist_path(plist, sizeof(plist));
    pn_sh_quote(q, sizeof(q), plist);
    snprintf(cmd, sizeof(cmd),
             "/bin/launchctl bootout gui/%ld/com.printnum.service >/dev/null 2>&1; "
             "/bin/launchctl unload -w %s >/dev/null 2>&1",
             (long)getuid(), q);
    (void)system(cmd);
    unlink(plist);
    return pn_mac_autostart_installed() ? -1 : 0;
}
#endif

#endif /* !_WIN32 */

static void handle_request(pn_socket_t s, Request *r) {
    if (r->method == M_OPTIONS) {
        send_response(s, 204, "text/plain", "", 0);
        return;
    }

    if (r->method == M_GET) {
        if (strcmp(r->path, "/") == 0) {
            send_json(s, 200, "{\"status\": true}");
            return;
        }
        if (strcmp(r->path, "/config") == 0) {
            send_config_api(s, 200);
            return;
        }
        if (strcmp(r->path, "/papers") == 0) {
            Jb jb;
            jb_init(&jb, g_json, sizeof(g_json));
            jb_puts(&jb, "{\"papers\":[");
            for (int i = 0; i < g_cfg.papers_count; i++) {
                if (i) jb_putc(&jb, ',');
                jb_put_json_str(&jb, g_cfg.papers[i]);
            }
            jb_puts(&jb, "]}");
            send_json(s, 200, g_json);
            return;
        }
        if (strcmp(r->path, "/listPrinters") == 0) {
            Jb jb;
            int count = transport_list_printers(g_printers, 16);
            if (count < 0) count = 0;
            if (count > 16) count = 16;
            jb_init(&jb, g_json, sizeof(g_json));
            jb_puts(&jb, "{\"listPrinters\":[");
            for (int i = 0; i < count; i++) {
                if (i) jb_putc(&jb, ',');
                jb_put_json_str(&jb, g_printers[i].name);
            }
            jb_puts(&jb, "]}");
            send_json(s, 200, g_json);
            return;
        }
        if (strcmp(r->path, "/status-printer") == 0) {
            int online = 0;
            if (g_cfg.printer[0]) {
                int count = transport_list_printers(g_printers, 16);
                if (count > 16) count = 16;
                for (int i = 0; i < count; i++) {
                    if (strcmp(g_printers[i].name, g_cfg.printer) == 0 ||
                        strcmp(g_printers[i].id, g_cfg.printer) == 0) {
                        online = 1;
                        break;
                    }
                }
            }
            send_json(s, 200, online ? "{\"printerOnline\": true}"
                                     : "{\"printerOnline\": false}");
            return;
        }
        if (strcmp(r->path, "/service") == 0) {
#ifdef _WIN32
            send_json(s, 200, pn_service_installed()
                ? "{\"installed\": true}"
                : "{\"installed\": false}");
#elif defined(__APPLE__)
            send_json(s, 200, pn_mac_autostart_installed()
                ? "{\"installed\": true}"
                : "{\"installed\": false}");
#else
            send_json(s, 200, "{\"installed\": false}");
#endif
            return;
        }
        send_json(s, 404, "{\"error\": \"not found\"}");
        return;
    }

    if (r->method == M_POST) {
        if (strcmp(r->path, "/config") == 0) {
            const char *b = r->body;
            while (*b == ' ' || *b == '\t' || *b == '\r' || *b == '\n') b++;
            if (*b != '{') {
                send_json(s, 400, "{\"error\": \"ожидается JSON-объект\"}");
                return;
            }
            apply_config_json(b, &g_cfg);
            if (cfg_save() != 0) {
                send_json(s, 500,
                          "{\"error\": \"ошибка сохранения конфигурации\"}");
                return;
            }
            send_config_api(s, 200);
            return;
        }
        if (strcmp(r->path, "/print-number") == 0 || strcmp(r->path, "/print") == 0) {
            char text[256];
            char clean[256];
            char qr_text[256];
            int j, has_digit, ok_chars, digits_ok;

            if (!json_str(r->body, "text", text, sizeof(text))) {
                send_text(s, 400, "no text");
                return;
            }
            has_digit = 0;
            ok_chars = text[0] != 0;
            for (int i = 0; text[i] && ok_chars; i++) {
                char c = text[i];
                if (c >= '0' && c <= '9') has_digit = 1;
                else if (c != '-' && c != ' ') ok_chars = 0;
            }
            if (!ok_chars || !has_digit) {
                send_text(s, 400, "not a cell number");
                return;
            }
            j = 0;
            for (int i = 0; text[i] && j < 255; i++) {
                if ((text[i] >= '0' && text[i] <= '9') || text[i] == '-')
                    clean[j++] = text[i];
            }
            clean[j] = 0;
            if (!clean[0]) {
                send_text(s, 400, "empty");
                return;
            }
            {
                const char *t = clean;
                int n, m;
                if (*t == '-') t++;
                n = 0;
                while (t[n] >= '0' && t[n] <= '9') n++;
                digits_ok = (n >= 1 && n <= 4);
                if (digits_ok) {
                    const char *dash = t + n;
                    if (*dash == '-') {
                        const char *u = dash + 1;
                        m = 0;
                        while (u[m] >= '0' && u[m] <= '9') m++;
                        digits_ok = (m >= 1 && m <= 4 && u[m] == 0);
                    } else {
                        digits_ok = (*dash == 0);
                    }
                }
                if (!digits_ok) {
                    send_text(s, 400, "cell digits 1..4");
                    return;
                }
            }

            qr_text[0] = 0;
            if (json_str(r->body, "qr", qr_text, sizeof(qr_text)) &&
                qr_text[0]) {
                int qr_ok = 1;
                for (int i = 0; qr_text[i]; i++) {
                    unsigned char c = (unsigned char)qr_text[i];
                    if (c < 32 || c >= 127) {
                        qr_ok = 0;
                        break;
                    }
                }
                if (!qr_ok) {
                    send_text(s, 400, "non-ascii qr");
                    return;
                }
            }

            if (!g_cfg.running) {
                send_text(s, 503, "stopped");
                return;
            }

            if (g_cfg.preview_dir[0]) {
                if (save_preview_label(&g_cfg, clean, qr_text, 0) == 0)
                    send_text(s, 200, "OK");
                else
                    send_text(s, 500, "preview failed");
                return;
            }

            {
                Canvas cv;
                LabelInfo info;
                if (build_number_label(&g_cfg, clean, qr_text, &cv, &info) != 0) {
                    send_text(s, 500, "print failed");
                    return;
                }
                if (print_label_canvas(&g_cfg, &cv, &info) == 0)
                    send_text(s, 200, "OK");
                else
                    send_text(s, 500, "print failed");
                canvas_free(&cv);
            }
            return;
        }
        if (strcmp(r->path, "/print-barcode") == 0) {
            char text[256];
            if (!json_str(r->body, "text", text, sizeof(text)) || !text[0]) {
                send_text(s, 400, "no text");
                return;
            }
            {
                int ascii_ok = 1;
                for (int i = 0; text[i]; i++) {
                    unsigned char c = (unsigned char)text[i];
                    if (c < 32 || c >= 127) {
                        ascii_ok = 0;
                        break;
                    }
                }
                if (!ascii_ok) {
                    send_text(s, 400, "non-ascii");
                    return;
                }
            }
            if (!g_cfg.running) {
                send_text(s, 503, "stopped");
                return;
            }
            if (g_cfg.preview_dir[0]) {
                if (save_preview_label(&g_cfg, text, NULL, 1) == 0)
                    send_text(s, 200, "OK");
                else
                    send_text(s, 500, "preview failed");
                return;
            }
            {
                Canvas cv;
                LabelInfo info;
                if (build_barcode_label(&g_cfg, text, &cv, &info) != 0) {
                    send_text(s, 500, "print failed");
                    return;
                }
                if (print_label_canvas(&g_cfg, &cv, &info) == 0)
                    send_text(s, 200, "OK");
                else
                    send_text(s, 500, "print failed");
                canvas_free(&cv);
            }
            return;
        }
        if (strcmp(r->path, "/update/extension") == 0) {
#ifndef _WIN32
            char version[80];
            char url[600];
            char err[256];
            Jb jb;
            version[0] = 0;
            url[0] = 0;
            err[0] = 0;
            if (!json_str(r->body, "version", version, sizeof(version)) ||
                !pn_update_version_valid(version)) {
                send_json(s, 400, "{\"error\": \"bad version\"}");
                return;
            }
            if (json_str(r->body, "url", url, sizeof(url)) && url[0] &&
                !pn_update_url_valid(url)) {
                send_json(s, 400, "{\"error\": \"bad url\"}");
                return;
            }
            if (pn_update_extension_posix(version, url[0] ? url : NULL,
                                          err, sizeof(err)) != 0) {
                jb_init(&jb, g_json, sizeof(g_json));
                jb_puts(&jb, "{\"error\":");
                jb_put_json_str(&jb, err[0] ? err : "update failed");
                jb_puts(&jb, "}");
                send_json(s, 500, g_json);
                return;
            }
            jb_init(&jb, g_json, sizeof(g_json));
            jb_puts(&jb, "{\"ok\": true, \"version\":");
            jb_put_json_str(&jb, version);
            jb_puts(&jb, "}");
            send_json(s, 200, g_json);
#else
            send_json(s, 501, "{\"error\": \"not implemented\"}");
#endif
            return;
        }
        if (strcmp(r->path, "/service/install") == 0) {
#ifdef _WIN32
            /* Из работающего процесса только регистрируем службу:
               второй экземпляр занял бы тот же порт 5000. */
            if (!pn_service_register(0)) {
                send_json(s, 500,
                          "{\"error\": \"не удалось установить службу (нужны права администратора)\"}");
                return;
            }
            send_json(s, 200, "{\"ok\": true}");
#elif defined(__APPLE__)
            {
                char path[PATH_CAP];
                Jb jb;
                path[0] = 0;
                if (pn_mac_autostart_install(path, sizeof(path)) != 0) {
                    send_json(s, 500, "{\"error\": \"ошибка установки\"}");
                    return;
                }
                jb_init(&jb, g_json, sizeof(g_json));
                jb_puts(&jb, "{\"ok\": true, \"path\":");
                jb_put_json_str(&jb, path);
                jb_puts(&jb, "}");
                send_json(s, 200, g_json);
            }
#else
            send_json(s, 200, "{\"ok\": true}");
#endif
            return;
        }
        if (strcmp(r->path, "/service/uninstall") == 0) {
#ifdef _WIN32
            int was_service = g_is_service;
            int ok = pn_service_unregister(!was_service);
            if (ok) pn_service_cleanup_legacy();
            if (!ok) {
                send_json(s, 500, "{\"error\": \"ошибка удаления службы\"}");
                return;
            }
            send_json(s, 200, "{\"ok\": true}");
            if (was_service) InterlockedExchange(&g_stop_flag, 1);
#elif defined(__APPLE__)
            if (pn_mac_autostart_uninstall() != 0) {
                send_json(s, 500, "{\"error\": \"ошибка удаления\"}");
                return;
            }
            send_json(s, 200, "{\"ok\": true}");
#else
            send_json(s, 200, "{\"ok\": true}");
#endif
            return;
        }
        send_json(s, 404, "{\"error\": \"not found\"}");
        return;
    }

    send_json(s, 405, "{\"error\": \"method not allowed\"}");
}

// ============================================================
// Server
// ============================================================

static void run_server(void) {
    pn_socket_t listener;
    struct sockaddr_in addr;

    cfg_load();
    log_line("=== Service started ===");
    transport_init();

#ifdef _WIN32
    {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            log_line("ERROR: WSAStartup failed");
            return;
        }
    }
#else
    signal(SIGPIPE, SIG_IGN);
#endif

    listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == PN_INVALID_SOCKET) {
        log_line("ERROR: socket() failed");
#ifdef _WIN32
        WSACleanup();
#endif
        return;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl((uint32_t)0x7f000001UL); /* 127.0.0.1 */
    addr.sin_port = htons(DEFAULT_PORT);
    set_reuseaddr(listener);

    if (bind(listener, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        char msg[160];
        str_copy(msg, sizeof(msg), "ERROR: bind() failed on 127.0.0.1:");
        append_uint(msg, sizeof(msg), (unsigned long long)DEFAULT_PORT);
        log_line(msg);
        pn_closesocket(listener);
#ifdef _WIN32
        WSACleanup();
#endif
        return;
    }
    if (listen(listener, 8) != 0) {
        log_line("ERROR: listen() failed");
        pn_closesocket(listener);
#ifdef _WIN32
        WSACleanup();
#endif
        return;
    }

    {
        char msg[160];
        str_copy(msg, sizeof(msg), "Server listening on http://127.0.0.1:");
        append_uint(msg, sizeof(msg), (unsigned long long)DEFAULT_PORT);
        log_line(msg);
    }

    for (;;) {
#ifdef _WIN32
        if (pn_stop_requested()) break;
        {
            fd_set rfds;
            struct timeval tv;
            FD_ZERO(&rfds);
            FD_SET(listener, &rfds);
            tv.tv_sec = 0;
            tv.tv_usec = 250000;
            if (select(0, &rfds, NULL, NULL, &tv) <= 0) continue;
            if (!FD_ISSET(listener, &rfds)) continue;
        }
#endif
        pn_socket_t client = accept(listener, NULL, NULL);
        if (client == PN_INVALID_SOCKET) {
#ifndef _WIN32
            if (errno == EINTR) continue;
#endif
            pn_sleep_ms(10);
            continue;
        }
        {
            static Request req;
            if (read_request(client, &req) == 0) {
                handle_request(client, &req);
            }
        }
        pn_closesocket(client);
    }
#ifdef _WIN32
    pn_closesocket(listener);
    WSACleanup();
    log_line("=== Service stopped ===");
#endif
}

// ============================================================
// CLI
// ============================================================

static void print_usage(void) {
    fprintf(stderr,
            "Usage:\n"
            "  pn [--service]                      run HTTP server (127.0.0.1:5000)\n"
            "  pn --install-service                install Windows service PrintNum (admin)\n"
            "  pn --uninstall-service              remove Windows service PrintNum (admin)\n"
            "  pn --tspl-dump <text> <qr|-> <file.tspl>\n"
            "  pn --pbm <text> <qr|-> <file.pbm>\n"
            "  pn --list-printers\n");
}

static int cli_tspl_dump(const char *text, const char *qr_arg,
                         const char *out_path) {
    const char *qr = (strcmp(qr_arg, "-") == 0) ? NULL : qr_arg;
    Canvas cv;
    LabelInfo info;
    TsplOptions opt;
    uint8_t *buf = NULL;
    size_t len = 0;
    int ok;

    cfg_load();
    if (qr && qr[0]) g_cfg.qr_with_number = 1;
    if (build_number_label(&g_cfg, text, qr, &cv, &info) != 0) {
        fprintf(stderr, "layout failed\n");
        return 1;
    }
    if (make_tspl_options(&g_cfg, &info, &opt) != 0) {
        canvas_free(&cv);
        fprintf(stderr, "invalid paper\n");
        return 1;
    }
    if (tspl_build(&cv, &opt, &buf, &len) != 0) {
        canvas_free(&cv);
        fprintf(stderr, "tspl_build failed\n");
        return 1;
    }
    ok = (write_bytes_file(out_path, buf, len) == 0);
    printf("canvas: %dx%d px\n", cv.width_px, cv.height_px);
    if (info.has_qr) {
        printf("qr: %dx%d modules, module_px=%d, side=%d px\n",
               info.qr_size, info.qr_size, info.qr_module_px,
               info.qr_side_px);
    } else {
        printf("qr: none\n");
    }
    printf("tspl: %lu bytes -> %s\n", (unsigned long)len, out_path);
    free(buf);
    canvas_free(&cv);
    return ok ? 0 : 1;
}

static int cli_pbm(const char *text, const char *qr_arg, const char *out_path) {
    const char *qr = (strcmp(qr_arg, "-") == 0) ? NULL : qr_arg;
    Canvas cv;
    LabelInfo info;
    int rc;

    cfg_load();
    if (qr && qr[0]) g_cfg.qr_with_number = 1;
    if (build_number_label(&g_cfg, text, qr, &cv, &info) != 0) {
        fprintf(stderr, "layout failed\n");
        return 1;
    }
    printf("canvas: %dx%d px\n", cv.width_px, cv.height_px);
    if (info.has_qr) {
        printf("qr: %dx%d modules, module_px=%d, side=%d px\n",
               info.qr_size, info.qr_size, info.qr_module_px,
               info.qr_side_px);
    } else {
        printf("qr: none\n");
    }
    rc = canvas_save_pbm(&cv, out_path);
    canvas_free(&cv);
    if (rc != 0) {
        fprintf(stderr, "failed to save %s\n", out_path);
        return 1;
    }
    return 0;
}

static int cli_list_printers(void) {
    PrinterDevice list[64];
    int count;
    transport_init();
    count = transport_list_printers(list, 64);
    if (count < 0) {
        fprintf(stderr, "list failed: %s\n", transport_last_error());
        transport_shutdown();
        return 1;
    }
    if (count > 64) count = 64;
    for (int i = 0; i < count; i++) {
        printf("%s\n", list[i].name);
    }
    transport_shutdown();
    return 0;
}

int main(int argc, char **argv) {
#ifdef _WIN32
    if (argc > 1 && strcmp(argv[1], "--install-service") == 0)
        return pn_service_register(1) ? 0 : 1;
    if (argc > 1 && strcmp(argv[1], "--uninstall-service") == 0) {
        int ok = pn_service_unregister(1);
        if (ok) pn_service_cleanup_legacy();
        return ok ? 0 : 1;
    }
#endif
    if (argc <= 1) {
#ifdef _WIN32
        if (start_service_dispatcher()) return 0;
#endif
        run_server();
        return 0;
    }
    if (strcmp(argv[1], "--service") == 0) {
#ifdef _WIN32
        if (start_service_dispatcher()) return 0;
#endif
        run_server();
        return 0;
    }
    if (strcmp(argv[1], "--tspl-dump") == 0) {
        if (argc < 5) {
            print_usage();
            return 1;
        }
        return cli_tspl_dump(argv[2], argv[3], argv[4]);
    }
    if (strcmp(argv[1], "--pbm") == 0) {
        if (argc < 5) {
            print_usage();
            return 1;
        }
        return cli_pbm(argv[2], argv[3], argv[4]);
    }
    if (strcmp(argv[1], "--list-printers") == 0) {
        return cli_list_printers();
    }
    if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        print_usage();
        return 0;
    }
    print_usage();
    return 1;
}
