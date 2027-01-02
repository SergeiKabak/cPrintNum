// printnum-win7.c — PrintNum: служба без графического интерфейса (Win7 x64).
//
// Один файл, без CRT (-nostartfiles -nodefaultlibs), только системные DLL.
//
// Режим работы: HTTP-сервер на 127.0.0.1:5000 (Winsock), управляется
// браузерным расширением. Графического окна нет и не планируется:
// запуск без аргументов ИЛИ с --service — служба (это режим по умолчанию).
// Контракт API совместим с прежней Rust-версией (server.rs):
//
//   GET  /                  -> {"status": true}
//   GET  /status-printer    -> {"printerOnline": bool}
//   GET  /listPrinters      -> {"listPrinters": [...]}
//   GET  /papers            -> {"papers": [...]}
//   GET  /config            -> полный конфиг
//   GET  /service           -> {"installed": bool}  (служба Windows / старая автозагрузка)
//   POST /config            -> частичный JSON, возвращает полный конфиг
//   POST /print-number      -> "OK"  (тело: {"text": "...", "qr": "ii..."})
//                                      qr — необязательный штрихкод товара;
//                                      печатается только при qrWithNumber
//   POST /print-barcode     -> "OK"  (тело: {"text", "moduleMm", "heightMm"})
//   POST /service/install   -> {"ok": true}  (регистрирует службу Windows "PrintNum")
//   POST /service/uninstall -> {"ok": true}
//   OPTIONS *               -> 204 (CORS preflight)
//
// Служба Windows (SCM):
//   "printnum-win7.exe" --install-service   (нужны права администратора)
//   "printnum-win7.exe" --uninstall-service
//   SCM запускает: "C:\path\printnum-win7.exe" --service
//   Ручной запуск без аргументов/с --service — обычный фоновый процесс.
//
// Конфиг:
//   обычный запуск — %APPDATA%\PrintNum\config.json
//   служба Windows — %ProgramData%\PrintNum\config.json
//   переопределение — переменная окружения PRINTNUM_CONFIG_DIR.
// Старые способы автозагрузки (Startup\PrintNum.cmd, задача планировщика
// PrintNum) распознаются и вычищаются.
//
// Сборка (см. build.sh):
//   x86_64-w64-mingw32-gcc -mwindows -municode -O2 -s printnum-win7.c
//     -o printnum-win7.exe
//     -lkernel32 -luser32 -lgdi32 -lwinspool -lws2_32 -lshell32 -ladvapi32

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winspool.h>     // PRINTER_INFO_2, PRINTER_STATUS_*
#include <winsvc.h>       // Windows service (SCM)
#include <shellapi.h>     // CommandLineToArgvW
#include <winsock2.h>
#include <ws2tcpip.h>

#define DEFAULT_PORT 5000
#define MAX_PAPERS   16
#define JSON_MAX     8192
#define BODY_MAX     4096

// CREATE_PROCESS флаг: не показывать окно консоли у службы.
#define CREATE_NO_WINDOW_FLAG 0x08000000u

// Имя службы Windows (SCM) и флаг остановки, выставляемый обработчиком.
#define PN_SERVICE_NAME L"PrintNum"

static BOOL  g_is_service = FALSE;   // процесс запущен SCM
static LONG  g_stop_flag = 0;        // Interlocked: 1 = пора завершать accept
static SERVICE_STATUS_HANDLE g_svc_handle = NULL;
static SERVICE_STATUS g_svc_status;

static void run_server(void);

// ============================================================
// Мини-утилиты wide-строк (CRT запрещён)
// ============================================================

static int slen(const wchar_t *s) {
    int n = 0;
    while (s[n]) n++;
    return n;
}

static void scpy(wchar_t *dst, int cap, const wchar_t *src) {
    int i = 0;
    if (cap <= 0) return;
    for (; i < cap - 1 && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
}

static void scat(wchar_t *dst, int cap, const wchar_t *src) {
    int n = slen(dst);
    scpy(dst + n, cap - n, src);
}

static BOOL seq(const wchar_t *a, const wchar_t *b) {
    int i = 0;
    while (a[i] && b[i] && a[i] == b[i]) i++;
    return a[i] == 0 && b[i] == 0;
}

static BOOL sascii(const wchar_t *a, const char *b) {
    int i = 0;
    while (a[i] && b[i] && a[i] == (wchar_t)(unsigned char)b[i]) i++;
    return a[i] == 0 && b[i] == 0;
}

static const wchar_t *sstr(const wchar_t *hay, const wchar_t *needle) {
    if (!*needle) return hay;
    for (const wchar_t *p = hay; *p; p++) {
        const wchar_t *h = p, *n = needle;
        while (*h && *n && *h == *n) { h++; n++; }
        if (!*n) return p;
    }
    return NULL;
}

static long long stoi(const wchar_t *s) {
    const long long lim = 9223372036854775807LL;
    long long v = 0;
    BOOL neg = FALSE;
    if (*s == L'-') { neg = TRUE; s++; }
    while (*s >= L'0' && *s <= L'9') {
        int d = (int)(*s - L'0');
        if (v > (lim - d) / 10)
            return neg ? (-lim - 1) : lim;   // насыщение без переполнения
        v = v * 10 + d;
        s++;
    }
    return neg ? -v : v;
}

// Безопасное приведение double к int с клампингом (NaN → lo).
static int dtoi_clamped(double v, int lo, int hi) {
    if (!(v >= (double)lo)) return lo;
    if (v > (double)hi) return hi;
    return (int)v;
}


static void itos(long long v, wchar_t *out, int cap) {
    if (cap <= 0) return;
    wchar_t tmp[32];
    int i = 0, j = 0;
    BOOL neg = v < 0;
    // Модуль без UB даже для LLONG_MIN: -(v+1) безопасно, затем +1.
    unsigned long long u = neg
        ? (unsigned long long)(-(v + 1)) + 1ULL
        : (unsigned long long)v;
    if (u == 0) tmp[i++] = L'0';
    while (u > 0) { tmp[i++] = L'0' + (wchar_t)(u % 10); u /= 10; }
    if (neg && j < cap - 1) out[j++] = L'-';
    while (i > 0 && j < cap - 1) out[j++] = tmp[--i];
    out[j] = 0;
}

// Дополнение числа ведущими нулями до width (для timestamp в логе).
static void itos_pad(long long v, int width, wchar_t *out, int cap) {
    wchar_t tmp[32];
    int j = 0;
    if (cap <= 0) return;
    itos(v, tmp, 32);
    int len = slen(tmp);
    if (v >= 0)
        for (int z = len; z < width && j < cap - 1; z++) out[j++] = L'0';
    for (int k = 0; tmp[k] && j < cap - 1; k++) out[j++] = tmp[k];
    out[j] = 0;
}

static BOOL utf8_to_wide(const char *src, int src_bytes, wchar_t *dst, int dst_cap) {
    if (dst_cap <= 0) return FALSE;
    int n = MultiByteToWideChar(CP_UTF8, 0, src, src_bytes, dst, dst_cap - 1);
    if (n <= 0) { dst[0] = 0; return FALSE; }
    if (n >= dst_cap) n = dst_cap - 1;
    dst[n] = 0;
    return TRUE;
}

static BOOL wide_to_utf8(const wchar_t *src, char *dst, int dst_cap) {
    if (dst_cap <= 0) return FALSE;
    int n = WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, dst_cap - 1, NULL, NULL);
    if (n <= 0) { dst[0] = 0; return FALSE; }
    if (n > dst_cap - 1) n = dst_cap - 1;
    dst[n - 1] = 0;
    return TRUE;
}

// Экранирование для встраивания в JSON: кавычки, обратный слэш и управляющие
// символы. Всегда оставляет место под завершающий NUL и не переполняет dst.
static void jesc(const wchar_t *src, wchar_t *dst, int cap) {
    static const wchar_t hex[] = L"0123456789abcdef";
    int j = 0;
    if (cap <= 0) return;
    for (int i = 0; src[i]; i++) {
        wchar_t c = src[i];
        const wchar_t *rep = NULL;
        wchar_t ubuf[7];
        int need;

        if (c == L'\\')      { rep = L"\\\\"; need = 2; }
        else if (c == L'"')   { rep = L"\\\""; need = 2; }
        else if (c == L'\n')  { rep = L"\\n"; need = 2; }
        else if (c == L'\r')  { rep = L"\\r"; need = 2; }
        else if (c == L'\t')  { rep = L"\\t"; need = 2; }
        else if (c == L'\b')  { rep = L"\\b"; need = 2; }
        else if (c == L'\f')  { rep = L"\\f"; need = 2; }
        else if (c < 0x20) {
            ubuf[0] = L'\\';
            ubuf[1] = L'u';
            ubuf[2] = L'0';
            ubuf[3] = L'0';
            ubuf[4] = hex[(c >> 4) & 0xF];
            ubuf[5] = hex[c & 0xF];
            ubuf[6] = 0;
            rep = ubuf;
            need = 6;
        } else {
            need = 1;
        }

        if (j + need > cap - 1) break; // не помещается — обрезаем целиком
        if (rep) {
            for (int k = 0; k < need; k++) dst[j++] = rep[k];
        } else {
            dst[j++] = c;
        }
    }
    dst[j] = 0;
}

// ============================================================
// Конфигурация
// ============================================================

typedef struct {
    wchar_t printer[256];
    wchar_t paper[32];
    BOOL    id_num;
    BOOL    end_line;
    BOOL    hybrid;
    BOOL    checker;        // шахматная заливка цифры (экономия термоголовки)
    long    checker_mm_x10; // размер клетки шахматки, 0.1 мм (10 = 1.0 мм)
    BOOL    outline;        // сплошная обводка по контуру цифры
    long    outline_mm_x100;// толщина обводки, 0.01 мм (5 = 0.05 мм)
    long    expand;
    BOOL    running;
    BOOL    qr_with_number; // QR товара рядом с номером ячейки (без точки)
    long    qr_module_px;   // размер модуля QR в px (0 = авто, 3 = 0.375 мм при 203 dpi)
    wchar_t printer_mode[16];   // "gdi" (драйвер) | "escpos" (raw, без драйвера)
    long    label_gap_mm_x10;   // зазор между этикетками, 0.1 мм (30 = 3 мм)
    long    raw_x_offset_mm_x10;// сдвиг растра вправо, 0.1 мм
    wchar_t raw_transport[16];  // "spooler" (USB/LAN через спулер) | "tcp"
    wchar_t raw_host[64];       // IP принтера для tcp
    long    raw_port;           // порт (9100)
    wchar_t raw_init_hex[256];  // необязательные байты после ESC @ (калибровка)
    wchar_t preview_dir[MAX_PATH]; // вместо печати — сохранять этикетки в BMP
    wchar_t papers[MAX_PAPERS][32];
    int     papers_count;
} Config;

static Config g_cfg;

static void cfg_defaults(Config *c) {
    c->printer[0] = 0;
    scpy(c->paper, 32, L"43*25");
    c->id_num = FALSE;
    c->end_line = FALSE;
    c->hybrid = FALSE;
    c->checker = TRUE;           // по умолчанию шахматка (экономия термоголовки)
    c->checker_mm_x10 = 10;      // 1.0 мм клетка шахматки
    c->outline = TRUE;           // обводка по контуру включена
    c->outline_mm_x100 = 5;      // 0.05 мм — тонкий контур, шахматка видна
    c->expand = 500;
    c->running = TRUE;
    c->qr_with_number = TRUE;    // по умолчанию QR товара рядом с номером
    c->qr_module_px = 3;         // 3 px = 0.375 мм при 203 dpi: -44% чёрных точек QR
    scpy(c->printer_mode, 16, L"gdi");
    c->label_gap_mm_x10 = 30;    // 3 мм между этикетками (die-cut)
    c->raw_x_offset_mm_x10 = 0;  // без сдвига
    scpy(c->raw_transport, 16, L"spooler");
    c->raw_host[0] = 0;
    c->raw_port = 9100;
    c->raw_init_hex[0] = 0;
    c->preview_dir[0] = 0;
    static const wchar_t *def[] = {
        L"43*25", L"30*20", L"40*30", L"50*70",
        L"58*40", L"60*40", L"75*120", L"100*150",
    };
    c->papers_count = 8;
    for (int i = 0; i < c->papers_count; i++)
        scpy(c->papers[i], 32, def[i]);
}

static void app_dir(wchar_t *out, int cap) {
    wchar_t base[MAX_PATH];
    out[0] = 0;
    if (GetEnvironmentVariableW(L"PRINTNUM_CONFIG_DIR", base, MAX_PATH) > 0 &&
        base[0]) {
        scpy(out, cap, base);
        CreateDirectoryW(out, NULL);
        return;
    }
    if (g_is_service) {
        // Служба Windows обычно работает как LOCAL SYSTEM: %APPDATA% у неё
        // в systemprofile, поэтому общий конфиг держим в ProgramData.
        if (!GetEnvironmentVariableW(L"ProgramData", base, MAX_PATH) ||
            !base[0])
            scpy(base, MAX_PATH, L"C:\\ProgramData");
        scpy(out, cap, base);
        scat(out, cap, L"\\PrintNum");
    } else {
        if (!GetEnvironmentVariableW(L"APPDATA", base, MAX_PATH)) return;
        scpy(out, cap, base);
        scat(out, cap, L"\\PrintNum");
    }
    CreateDirectoryW(out, NULL);
}

static void cfg_path(wchar_t *out, int cap) {
    wchar_t dir[MAX_PATH];
    app_dir(dir, MAX_PATH);
    scpy(out, cap, dir);
    scat(out, cap, L"\\config.json");
}

static BOOL read_text_file(const wchar_t *path, wchar_t *out, int out_cap) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    static char buf[JSON_MAX];
    DWORD got = 0;
    BOOL ok = ReadFile(h, buf, JSON_MAX - 1, &got, NULL);
    CloseHandle(h);
    if (!ok || got == 0) return FALSE;
    buf[got] = 0;
    return utf8_to_wide(buf, (int)got, out, out_cap);
}

static BOOL write_text_file(const wchar_t *path, const wchar_t *text) {
    static char buf[JSON_MAX];
    if (!wide_to_utf8(text, buf, JSON_MAX)) return FALSE;
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    DWORD need = 0;
    while (buf[need]) need++;
    DWORD wrote = 0;
    BOOL ok = WriteFile(h, buf, need, &wrote, NULL) && wrote == need;
    CloseHandle(h);
    return ok;
}

// --- Логирование в файл ---

// Пишет строку в %APPDATA%\PrintNum\log.txt (UTF-8, добавление в конец).
static void log_line(const wchar_t *msg) {
    // Путь к логу считаем один раз (кеш) — не дёргаем APPDATA/CreateDirectory
    // на каждую строку.
    static wchar_t path[MAX_PATH];
    static int path_ready = 0;
    if (!path_ready) {
        wchar_t dir[MAX_PATH];
        app_dir(dir, MAX_PATH);
        if (dir[0]) {
            scpy(path, MAX_PATH, dir);
            scat(path, MAX_PATH, L"\\log.txt");
        }
        path_ready = 1;
    }
    if (!path[0]) return; // нет APPDATA — логировать некуда

    HANDLE h = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;

    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t line[JSON_MAX];
    wchar_t num[32];
    line[0] = 0;
    scat(line, JSON_MAX, L"[");
    itos_pad(st.wDay, 2, num, 32);   scat(line, JSON_MAX, num);
    scat(line, JSON_MAX, L".");
    itos_pad(st.wMonth, 2, num, 32); scat(line, JSON_MAX, num);
    scat(line, JSON_MAX, L".");
    itos_pad(st.wYear, 4, num, 32);  scat(line, JSON_MAX, num);
    scat(line, JSON_MAX, L" ");
    itos_pad(st.wHour, 2, num, 32);  scat(line, JSON_MAX, num);
    scat(line, JSON_MAX, L":");
    itos_pad(st.wMinute, 2, num, 32); scat(line, JSON_MAX, num);
    scat(line, JSON_MAX, L":");
    itos_pad(st.wSecond, 2, num, 32); scat(line, JSON_MAX, num);
    scat(line, JSON_MAX, L"] ");
    scat(line, JSON_MAX, msg);       // scat безопасен по cap (JSON_MAX)
    scat(line, JSON_MAX, L"\r\n");

    static char buf[JSON_MAX];
    if (wide_to_utf8(line, buf, JSON_MAX)) {
        DWORD need = 0;
        while (buf[need]) need++;
        DWORD wrote = 0;
        WriteFile(h, buf, need, &wrote, NULL);
    }
    CloseHandle(h);
}

// --- Мини-JSON парсер (чтение) ---

// Позиция значения ключа: после `"key":` с пробелами.
static const wchar_t *json_key(const wchar_t *json, const wchar_t *key) {
    wchar_t pat[96];
    scpy(pat, 96, L"\"");
    scat(pat, 96, key);
    scat(pat, 96, L"\"");
    const wchar_t *p = sstr(json, pat);
    if (!p) return NULL;
    p += slen(pat);
    while (*p == L' ' || *p == L':' || *p == L'\n' || *p == L'\r' || *p == L'\t') p++;
    return p;
}

// Значение строкового ключа с раскрытием JSON-экранирования.
// Без этого previewDir ломался: клиент присылает "Z:\\tmp\\pn-prev",
// а мы сохраняли оба слэша, и при каждом сохранении их становилось вдвое больше.
static BOOL json_str(const wchar_t *json, const wchar_t *key, wchar_t *out, int cap) {
    const wchar_t *p = json_key(json, key);
    if (!p || *p != L'"' || cap <= 0) return FALSE;
    p++;

    int i = 0;
    while (*p) {
        if (*p == L'"') {          // обязательная закрывающая кавычка
            out[i] = 0;
            return TRUE;
        }

        wchar_t c;
        if (*p != L'\\') {
            c = *p;
            p++;
        } else {
            wchar_t e = p[1];
            if (!e) return FALSE;
            switch (e) {
                case L'\\': c = L'\\'; p += 2; break;
                case L'"':  c = L'"';  p += 2; break;
                case L'/':  c = L'/';  p += 2; break;
                case L'n':  c = L'\n'; p += 2; break;
                case L't':  c = L'\t'; p += 2; break;
                case L'r':  c = L'\r'; p += 2; break;
                case L'b':  c = L'\b'; p += 2; break;
                case L'f':  c = L'\f'; p += 2; break;
                case L'u': {
                    unsigned v = 0;
                    BOOL ok = TRUE;
                    for (int k = 0; k < 4; k++) {
                        wchar_t h = p[2 + k];
                        unsigned d;
                        if (!h) { ok = FALSE; break; } // не читаем дальше NUL
                        if (h >= L'0' && h <= L'9')      d = (unsigned)(h - L'0');
                        else if (h >= L'a' && h <= L'f') d = (unsigned)(h - L'a' + 10);
                        else if (h >= L'A' && h <= L'F') d = (unsigned)(h - L'A' + 10);
                        else { ok = FALSE; break; }
                        v = v * 16 + d;
                    }
                    if (ok) { c = (wchar_t)v; p += 6; }
                    else    { c = e;          p += 2; }
                    break;
                }
                default: c = e; p += 2; break;
            }
        }

        if (i >= cap - 1) return FALSE; // не влезает в cap (с NUL) — не обрезаем
        out[i++] = c;
    }

    return FALSE; // строка закончилась без закрывающей кавычки
}

static BOOL json_bool(const wchar_t *json, const wchar_t *key, BOOL *out) {
    const wchar_t *p = json_key(json, key);
    if (!p) return FALSE;
    if (p[0] == L't' && p[1] == L'r' && p[2] == L'u' && p[3] == L'e') {
        wchar_t d = p[4];
        if (d == 0 || d == L',' || d == L'}' || d == L']' ||
            d == L' ' || d == L'\t' || d == L'\r' || d == L'\n') {
            *out = TRUE;
            return TRUE;
        }
        return FALSE;
    }
    if (p[0] == L'f' && p[1] == L'a' && p[2] == L'l' && p[3] == L's' && p[4] == L'e') {
        wchar_t d = p[5];
        if (d == 0 || d == L',' || d == L'}' || d == L']' ||
            d == L' ' || d == L'\t' || d == L'\r' || d == L'\n') {
            *out = FALSE;
            return TRUE;
        }
    }
    return FALSE;
}

static BOOL json_long(const wchar_t *json, const wchar_t *key, long *out) {
    const wchar_t *p = json_key(json, key);
    if (!p) return FALSE;
    BOOL quoted = FALSE;
    if (*p == L'"') { quoted = TRUE; p++; }    // значение в кавычках тоже берём
    if (*p < L'0' || *p > L'9') return FALSE;  // отрицательные/мусор не берём
    const long long lim = 2147483647LL;         // LONG_MAX (Win64 = 32 бита)
    long long v = 0;
    while (*p >= L'0' && *p <= L'9') {
        int d = (int)(*p - L'0');
        if (v > (lim - d) / 10) return FALSE;   // переполнение long
        v = v * 10 + d;
        p++;
    }
    if (quoted) {
        if (*p != L'"') return FALSE;
        p++;
    }
    while (*p == L' ' || *p == L'\t' || *p == L'\r' || *p == L'\n') p++;
    if (*p && *p != L',' && *p != L'}' && *p != L']' && *p != L'"')
        return FALSE;                           // мусор после числа
    *out = (long)v;
    return TRUE;
}

// Массив строк "papers": ["30*20", ...]
static BOOL json_papers(const wchar_t *json, Config *c) {
    const wchar_t *p = json_key(json, L"papers");
    if (!p || *p != L'[') return FALSE;
    p++;
    int count = 0;
    while (*p && *p != L']' && count < MAX_PAPERS) {
        while (*p == L' ' || *p == L',' || *p == L'\n' || *p == L'\r' || *p == L'\t') p++;
        if (!*p || *p == L']') break;
        if (*p == L'"') {
            p++;
            int i = 0;
            while (*p && *p != L'"' && i < 31) {
                // Убираем пробелы по краям значения.
                c->papers[count][i++] = *p++;
            }
            c->papers[count][i] = 0;
            count++;
            while (*p && *p != L'"') p++;
            if (*p) p++;
        } else if (*p) {
            p++;
        }
    }
    if (count > 0) c->papers_count = count;
    return TRUE;
}

static void cfg_load(void) {
    cfg_defaults(&g_cfg);
    wchar_t path[MAX_PATH];
    cfg_path(path, MAX_PATH);

    static wchar_t json[JSON_MAX];
    if (!read_text_file(path, json, JSON_MAX)) {
        wchar_t m[MAX_PATH + 64];
        scpy(m, MAX_PATH + 64, L"cfg_load: не удалось прочитать ");
        scat(m, MAX_PATH + 64, path);
        log_line(m);
        return;
    }

    wchar_t tmp[256];
    if (json_str(json, L"printer", tmp, 256)) scpy(g_cfg.printer, 256, tmp);
    if (json_str(json, L"paper", tmp, 32))    scpy(g_cfg.paper, 32, tmp);
    json_bool(json, L"idNum",   &g_cfg.id_num);
    json_bool(json, L"endLine", &g_cfg.end_line);
    json_bool(json, L"hybrid",  &g_cfg.hybrid);
    json_bool(json, L"checker", &g_cfg.checker);
    {
        long v = g_cfg.checker_mm_x10;
        if (json_long(json, L"checkerMm", &v)) {
            if (v < 1) v = 1;
            if (v > 5000) v = 5000;
            g_cfg.checker_mm_x10 = v;
        }
    }
    json_bool(json, L"outline", &g_cfg.outline);
    {
        long v = g_cfg.outline_mm_x100;
        if (json_long(json, L"outlineMm", &v)) {
            if (v < 0) v = 0;
            if (v > 5000) v = 5000;
            g_cfg.outline_mm_x100 = v;
        }
    }
    json_bool(json, L"running", &g_cfg.running);
    json_bool(json, L"qrWithNumber", &g_cfg.qr_with_number);
    {
        long v = g_cfg.qr_module_px;
        if (json_long(json, L"qrModulePx", &v)) {
            if (v < 0) v = 0;
            if (v > 8) v = 8;
            g_cfg.qr_module_px = v;
        }
    }
    {
        wchar_t t[MAX_PATH];
        if (json_str(json, L"printerMode", t, 16)) scpy(g_cfg.printer_mode, 16, t);
        if (json_str(json, L"rawTransport", t, 16)) scpy(g_cfg.raw_transport, 16, t);
        if (json_str(json, L"rawHost", t, 64)) scpy(g_cfg.raw_host, 64, t);
        if (json_str(json, L"rawInitHex", t, 64)) scpy(g_cfg.raw_init_hex, 64, t);
        if (json_str(json, L"previewDir", t, MAX_PATH)) scpy(g_cfg.preview_dir, MAX_PATH, t);
    }
    {
        long v = g_cfg.label_gap_mm_x10;
        if (json_long(json, L"labelGapMm", &v)) {
            if (v < 0) v = 0;
            if (v > 5000) v = 5000;
            g_cfg.label_gap_mm_x10 = v;
        }
    }
    {
        long v = g_cfg.raw_x_offset_mm_x10;
        if (json_long(json, L"rawXOffsetMm", &v)) {
            if (v < 0) v = 0;
            if (v > 5000) v = 5000;
            g_cfg.raw_x_offset_mm_x10 = v;
        }
    }
    {
        long v = g_cfg.raw_port;
        if (json_long(json, L"rawPort", &v) && v >= 1 && v <= 65535) g_cfg.raw_port = v;
    }
    {
        long e = g_cfg.expand;
        if (json_long(json, L"expand", &e)) {
            if (e < 1) e = 1;
            if (e > 1000000000L) e = 1000000000L;
            g_cfg.expand = e;
        }
    }
    json_papers(json, &g_cfg);
}

// --- Мини-JSON сериализация (запись) ---

static void cfg_to_json(Config *c, wchar_t *out, int cap) {
    wchar_t esc[2048];
    wchar_t num[32];
    out[0] = 0;

    scat(out, cap, L"{\"printer\":\"");
    jesc(c->printer, esc, 2048); scat(out, cap, esc);
    scat(out, cap, L"\",\"paper\":\"");
    jesc(c->paper, esc, 2048); scat(out, cap, esc);
    scat(out, cap, L"\",\"idNum\":");
    scat(out, cap, c->id_num ? L"true" : L"false");
    scat(out, cap, L",\"endLine\":");
    scat(out, cap, c->end_line ? L"true" : L"false");
    scat(out, cap, L",\"hybrid\":");
    scat(out, cap, c->hybrid ? L"true" : L"false");
    scat(out, cap, L",\"checker\":");
    scat(out, cap, c->checker ? L"true" : L"false");
    itos(c->checker_mm_x10, num, 32);
    scat(out, cap, L",\"checkerMm\":");
    scat(out, cap, num);
    scat(out, cap, L",\"outline\":");
    scat(out, cap, c->outline ? L"true" : L"false");
    itos(c->outline_mm_x100, num, 32);
    scat(out, cap, L",\"outlineMm\":");
    scat(out, cap, num);
    itos(c->expand, num, 32);
    scat(out, cap, L",\"expand\":");
    scat(out, cap, num);
    scat(out, cap, L",\"running\":");
    scat(out, cap, c->running ? L"true" : L"false");
    scat(out, cap, L",\"qrWithNumber\":");
    scat(out, cap, c->qr_with_number ? L"true" : L"false");
    itos(c->qr_module_px, num, 32);
    scat(out, cap, L",\"qrModulePx\":");
    scat(out, cap, num);

    scat(out, cap, L",\"printerMode\":\"");
    jesc(c->printer_mode, esc, 2048); scat(out, cap, esc);
    scat(out, cap, L"\",\"rawTransport\":\"");
    jesc(c->raw_transport, esc, 2048); scat(out, cap, esc);
    scat(out, cap, L"\",\"rawHost\":\"");
    jesc(c->raw_host, esc, 2048); scat(out, cap, esc);
    scat(out, cap, L"\",\"rawInitHex\":\"");
    jesc(c->raw_init_hex, esc, 2048); scat(out, cap, esc);
    scat(out, cap, L"\",\"previewDir\":\"");
    jesc(c->preview_dir, esc, 2048); scat(out, cap, esc);
    scat(out, cap, L"\",\"labelGapMm\":");
    itos(c->label_gap_mm_x10, num, 32); scat(out, cap, num);
    scat(out, cap, L",\"rawXOffsetMm\":");
    itos(c->raw_x_offset_mm_x10, num, 32); scat(out, cap, num);
    scat(out, cap, L",\"rawPort\":");
    itos(c->raw_port, num, 32); scat(out, cap, num);
    scat(out, cap, L",\"papers\":[");

    for (int i = 0; i < c->papers_count; i++) {
        if (i) scat(out, cap, L",");
        scat(out, cap, L"\"");
        jesc(c->papers[i], esc, 2048);
        scat(out, cap, esc);
        scat(out, cap, L"\"");
    }
    scat(out, cap, L"]}");
}

// JSON для API: тот же конфиг + список возможностей.
// cfg_save() продолжает использовать cfg_to_json(), поэтому в config.json
// поле features не попадает.
static void cfg_to_api_json(wchar_t *out, int cap) {
    cfg_to_json(&g_cfg, out, cap);
    int n = slen(out);
    if (n > 0 && out[n - 1] == L'}') {
        out[--n] = 0;
        scat(out, cap, L",\"features\":[\"shelf-dash\", \"qr-number\", \"qr-module-px\"]}");
    }
}

// Применение частичного JSON из расширения: меняются только переданные ключи.
static void cfg_apply_json(const wchar_t *body) {
    wchar_t tmp[256];
    if (json_str(body, L"printer", tmp, 256)) scpy(g_cfg.printer, 256, tmp);
    if (json_str(body, L"paper", tmp, 32))    scpy(g_cfg.paper, 32, tmp);
    json_bool(body, L"idNum",   &g_cfg.id_num);
    json_bool(body, L"endLine", &g_cfg.end_line);
    json_bool(body, L"hybrid",  &g_cfg.hybrid);
    json_bool(body, L"checker", &g_cfg.checker);
    {
        long v = g_cfg.checker_mm_x10;
        if (json_long(body, L"checkerMm", &v)) {
            if (v < 1) v = 1;
            if (v > 5000) v = 5000;
            g_cfg.checker_mm_x10 = v;
        }
    }
    json_bool(body, L"outline", &g_cfg.outline);
    {
        long v = g_cfg.outline_mm_x100;
        if (json_long(body, L"outlineMm", &v)) {
            if (v < 0) v = 0;
            if (v > 5000) v = 5000;
            g_cfg.outline_mm_x100 = v;
        }
    }
    json_bool(body, L"running", &g_cfg.running);
    json_bool(body, L"qrWithNumber", &g_cfg.qr_with_number);
    {
        long v = g_cfg.qr_module_px;
        if (json_long(body, L"qrModulePx", &v)) {
            if (v < 0) v = 0;
            if (v > 8) v = 8;
            g_cfg.qr_module_px = v;
        }
    }
    {
        wchar_t t[MAX_PATH];
        if (json_str(body, L"printerMode", t, 16)) scpy(g_cfg.printer_mode, 16, t);
        if (json_str(body, L"rawTransport", t, 16)) scpy(g_cfg.raw_transport, 16, t);
        if (json_str(body, L"rawHost", t, 64)) scpy(g_cfg.raw_host, 64, t);
        if (json_str(body, L"rawInitHex", t, 64)) scpy(g_cfg.raw_init_hex, 64, t);
        if (json_str(body, L"previewDir", t, MAX_PATH)) scpy(g_cfg.preview_dir, MAX_PATH, t);
    }
    {
        long v = g_cfg.label_gap_mm_x10;
        if (json_long(body, L"labelGapMm", &v)) {
            if (v < 0) v = 0;
            if (v > 5000) v = 5000;
            g_cfg.label_gap_mm_x10 = v;
        }
    }
    {
        long v = g_cfg.raw_x_offset_mm_x10;
        if (json_long(body, L"rawXOffsetMm", &v)) {
            if (v < 0) v = 0;
            if (v > 5000) v = 5000;
            g_cfg.raw_x_offset_mm_x10 = v;
        }
    }
    {
        long v = g_cfg.raw_port;
        if (json_long(body, L"rawPort", &v) && v >= 1 && v <= 65535) g_cfg.raw_port = v;
    }
    {
        long e;
        if (json_long(body, L"expand", &e)) {
            if (e < 1) e = 1;
            if (e > 1000000000L) e = 1000000000L;
            g_cfg.expand = e;
        }
    }
    json_papers(body, &g_cfg);
}

static BOOL cfg_save(void) {
    wchar_t path[MAX_PATH];
    cfg_path(path, MAX_PATH);
    static wchar_t json[JSON_MAX];
    cfg_to_json(&g_cfg, json, JSON_MAX);
    return write_text_file(path, json);
}

// ============================================================
// Принтеры (Win32 Spooler API, аналог printer.rs)
// ============================================================

// Список локальных и подключённых принтеров (EnumPrintersW, level 4).
static int list_printers(wchar_t out[][256], int max_count) {
    DWORD needed = 0, returned = 0;
    EnumPrintersW(PRINTER_ENUM_LOCAL | PRINTER_ENUM_CONNECTIONS, NULL, 4,
                  NULL, 0, &needed, &returned);
    if (needed == 0 || needed > 1024u * 1024u) return 0;

    BYTE *buf = (BYTE *)HeapAlloc(GetProcessHeap(), 0, (size_t)needed);
    if (!buf) return 0;
    DWORD got = needed;
    if (!EnumPrintersW(PRINTER_ENUM_LOCAL | PRINTER_ENUM_CONNECTIONS, NULL, 4,
                       buf, got, &needed, &returned)) {
        HeapFree(GetProcessHeap(), 0, buf);
        return 0;
    }

    PRINTER_INFO_4W *info = (PRINTER_INFO_4W *)buf;
    int count = 0;
    for (DWORD i = 0; i < returned && count < max_count; i++) {
        if (info[i].pPrinterName && info[i].pPrinterName[0]) {
            scpy(out[count], 256, info[i].pPrinterName);
            count++;
        }
    }
    HeapFree(GetProcessHeap(), 0, buf);
    return count;
}

// Доступен ли принтер: OpenPrinter + GetPrinter(level 2) + флаги статуса.
static BOOL status_printer(const wchar_t *name) {
    HANDLE h = NULL;
    PRINTER_DEFAULTSW pd;
    pd.pDatatype = NULL;
    pd.pDevMode = NULL;
    pd.DesiredAccess = PRINTER_ACCESS_USE;
    if (!OpenPrinterW((LPWSTR)name, &h, &pd)) return FALSE;

    DWORD needed = 0;
    GetPrinterW(h, 2, NULL, 0, &needed);
    if (needed == 0 || needed > 1024u * 1024u) { ClosePrinter(h); return FALSE; }

    BYTE *buf = (BYTE *)HeapAlloc(GetProcessHeap(), 0, (size_t)needed);
    if (!buf) { ClosePrinter(h); return FALSE; }
    BOOL ok = GetPrinterW(h, 2, buf, needed, &needed);
    ClosePrinter(h);
    if (!ok) { HeapFree(GetProcessHeap(), 0, buf); return FALSE; }

    PRINTER_INFO_2W *p2 = (PRINTER_INFO_2W *)buf;
    const DWORD status = p2->Status;
    const DWORD attr = p2->Attributes;
    BOOL result = TRUE;

    // WORK_OFFLINE (0x400) у USB-драйверов вроде IP-802BT бывает выставлен
    // без реальной ошибки; ориентируемся на Status, как это делает printer.
    (void)attr;
    if (status & PRINTER_STATUS_ERROR) result = FALSE;
    else if (status & PRINTER_STATUS_OFFLINE) result = FALSE;
    else if (status & PRINTER_STATUS_PAPER_JAM) result = FALSE;
    else if (status & PRINTER_STATUS_PAPER_OUT) result = FALSE;
    HeapFree(GetProcessHeap(), 0, buf);
    return result;
}

// Кэш статуса принтера на 1 секунду: OpenPrinter+GetPrinter дорогие, а
// GET /status-printer может опрашиваться часто. Перед печатью статус
// по-прежнему проверяется напрямую.
static BOOL printer_online_cached(const wchar_t *name) {
    static wchar_t cached_name[256];
    static BOOL    cached_ok = FALSE;
    static DWORD   cached_at = 0;
    static BOOL    has_cache = FALSE;

    DWORD now = GetTickCount();
    if (has_cache && seq(cached_name, name) && (now - cached_at) < 1000)
        return cached_ok;

    BOOL ok = status_printer(name);

    scpy(cached_name, 256, name);
    cached_ok = ok;
    cached_at = now;
    has_cache = TRUE;
    return ok;
}

// ============================================================
// Служба Windows (SCM) + совместимость со старой автозагрузкой
// ============================================================

static BOOL stop_requested(void) {
    return InterlockedCompareExchange(&g_stop_flag, 0, 0) != 0;
}

static void legacy_autostart_path(wchar_t *out, int cap) {
    wchar_t appdata[MAX_PATH];
    out[0] = 0;
    if (!GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH)) return;
    scpy(out, cap, appdata);
    scat(out, cap,
         L"\\Microsoft\\Windows\\Start Menu\\Programs\\Startup\\PrintNum.cmd");
}

// Запускает консольную команду без окна и ждёт её завершения.
// Используется только для удаления старой задачи Планировщика PrintNum.
static BOOL run_cmd_wait(wchar_t *cmdline, DWORD *out_code)
{
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    int i = 0;
    while (i < (int)sizeof(si)) ((unsigned char *)&si)[i++] = 0;
    i = 0;
    while (i < (int)sizeof(pi)) ((unsigned char *)&pi)[i++] = 0;
    si.cb = sizeof(si);

    BOOL ok = CreateProcessW(NULL, cmdline, NULL, NULL, FALSE,
                             CREATE_NO_WINDOW_FLAG, NULL, NULL, &si, &pi);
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

// Проверяет наличие старой задачи PrintNum в планировщике задач Windows.
static BOOL autostart_task_exists(void)
{
    wchar_t cmd[512];
    scpy(cmd, 512, L"schtasks.exe /Query /TN \"PrintNum\"");
    DWORD code = 1;
    if (!run_cmd_wait(cmd, &code)) return FALSE;
    return code == 0;
}

// true, если остался старый способ автозагрузки (Startup cmd / задача).
static BOOL autostart_installed(void) {
    wchar_t path[MAX_PATH];
    legacy_autostart_path(path, MAX_PATH);
    if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) return TRUE;
    return autostart_task_exists();
}

// Убирает старые способы автозагрузки (Startup cmd и задачу планировщика).
static BOOL uninstall_autostart(void) {
    if (autostart_task_exists()) {
        wchar_t cmd[512];
        scpy(cmd, 512, L"schtasks.exe /Delete /TN \"PrintNum\" /F");
        DWORD code = 1;
        if (!run_cmd_wait(cmd, &code) || code != 0) return FALSE;
    }
    wchar_t legacy[MAX_PATH];
    legacy_autostart_path(legacy, MAX_PATH);
    if (GetFileAttributesW(legacy) != INVALID_FILE_ATTRIBUTES) DeleteFileW(legacy);
    return !autostart_task_exists();
}

static BOOL service_installed(void) {
    SC_HANDLE mgr = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!mgr) return FALSE;
    SC_HANDLE svc = OpenServiceW(mgr, PN_SERVICE_NAME, SERVICE_QUERY_STATUS);
    BOOL ok = svc != NULL;
    if (svc) CloseServiceHandle(svc);
    CloseServiceHandle(mgr);
    return ok;
}

// Создаёт или обновляет службу "PrintNum" (автозапуск при загрузке Windows).
// start_now = TRUE — сразу запустить (CLI/установщик); из HTTP-обработчика
// работающего процесса не запускаем, чтобы не было второго bind на порт 5000.
static BOOL service_register(BOOL start_now) {
    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        log_line(L"service_register: GetModuleFileNameW failed");
        return FALSE;
    }

    wchar_t bin[MAX_PATH + 64];
    bin[0] = 0;
    scat(bin, MAX_PATH + 64, L"\"");
    scat(bin, MAX_PATH + 64, exe);
    scat(bin, MAX_PATH + 64, L"\" --service");

    SC_HANDLE mgr = OpenSCManagerW(NULL, NULL,
                                   SC_MANAGER_CREATE_SERVICE |
                                   SC_MANAGER_CONNECT);
    if (!mgr) {
        log_line(L"service_register: OpenSCManager failed (нужны права администратора)");
        return FALSE;
    }

    SC_HANDLE svc = OpenServiceW(mgr, PN_SERVICE_NAME, SERVICE_ALL_ACCESS);
    BOOL ok = FALSE;
    if (svc) {
        ok = ChangeServiceConfigW(svc, SERVICE_WIN32_OWN_PROCESS,
                                  SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
                                  bin, NULL, NULL, NULL, NULL, NULL,
                                  L"PrintNum");
    } else {
        svc = CreateServiceW(mgr, PN_SERVICE_NAME, L"PrintNum",
                             SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS,
                             SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
                             bin, NULL, NULL, NULL, NULL, NULL);
        ok = (svc != NULL);
    }
    if (!ok) {
        log_line(L"service_register: не удалось создать/обновить службу PrintNum");
        if (svc) CloseServiceHandle(svc);
        CloseServiceHandle(mgr);
        return FALSE;
    }

    SERVICE_DESCRIPTIONW desc;
    desc.lpDescription =
        L"PrintNum — служба печати этикеток ячеек и QR (HTTP 127.0.0.1:5000)";
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_DESCRIPTION, &desc);

    if (start_now) {
        if (!StartServiceW(svc, 0, NULL)) {
            if (GetLastError() != ERROR_SERVICE_ALREADY_RUNNING)
                log_line(L"service_register: служба установлена, но не запущена");
        }
    }

    CloseServiceHandle(svc);
    CloseServiceHandle(mgr);
    uninstall_autostart();
    log_line(L"service_register: служба PrintNum установлена (автозапуск)");
    return TRUE;
}

// Удаляет службу. stop_first = FALSE используется изнутри самой службы
// (нельзя ждать StopService, пока обработчик ещё не вернул ответ).
static BOOL service_unregister(BOOL stop_first) {
    SC_HANDLE mgr = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!mgr) {
        log_line(L"service_unregister: OpenSCManager failed (нужны права администратора)");
        return FALSE;
    }
    SC_HANDLE svc = OpenServiceW(mgr, PN_SERVICE_NAME,
                                 SERVICE_STOP | DELETE | SERVICE_QUERY_STATUS);
    if (!svc) {
        DWORD e = GetLastError();
        CloseServiceHandle(mgr);
        if (e == ERROR_SERVICE_DOES_NOT_EXIST) return TRUE;
        log_line(L"service_unregister: не удалось открыть службу PrintNum");
        return FALSE;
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
    BOOL ok = DeleteService(svc) != 0;
    if (!ok && GetLastError() == ERROR_SERVICE_MARKED_FOR_DELETE) ok = TRUE;
    CloseServiceHandle(svc);
    CloseServiceHandle(mgr);
    if (ok) log_line(L"service_unregister: служба PrintNum удалена");
    return ok;
}

// ---- SCM callbacks ----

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
    g_is_service = TRUE;

    g_svc_handle = RegisterServiceCtrlHandlerW(PN_SERVICE_NAME,
                                               service_ctrl_handler);
    if (!g_svc_handle) return;

    int i = 0;
    while (i < (int)sizeof(g_svc_status))
        ((unsigned char *)&g_svc_status)[i++] = 0;
    g_svc_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_svc_status.dwCurrentState = SERVICE_START_PENDING;
    g_svc_status.dwCheckPoint = 1;
    g_svc_status.dwWaitHint = 3000;
    SetServiceStatus(g_svc_handle, &g_svc_status);

    log_line(L"===== PrintNum.exe запущен (служба Windows) =====");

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

// ============================================================
// Обновление файлов расширения (helper update-extension.ps1)
// ============================================================

static BOOL update_version_valid(const wchar_t *v)
{
    int n = slen(v);
    if (n < 1 || n > 64) return FALSE;
    for (int i = 0; i < n; i++) {
        wchar_t c = v[i];
        BOOL first_ok = (c >= L'0' && c <= L'9') ||
                        (c >= L'A' && c <= L'Z') ||
                        (c >= L'a' && c <= L'z');
        BOOL rest_ok = first_ok || c == L'.' || c == L'_' || c == L'-';
        if (i == 0) { if (!first_ok) return FALSE; }
        else if (!rest_ok) return FALSE;
    }
    return TRUE;
}

static BOOL update_url_valid(const wchar_t *u)
{
    const wchar_t *prefix =
        L"https://github.com/SergeiKabak/cPrintNum/releases/download/";
    int plen = slen(prefix);
    int n = slen(u);
    if (n <= plen || n > 512) return FALSE;
    for (int i = 0; i < plen; i++)
        if (u[i] != prefix[i]) return FALSE;
    for (int i = plen; i < n; i++) {
        wchar_t c = u[i];
        BOOL ok = (c >= L'0' && c <= L'9') ||
                  (c >= L'A' && c <= L'Z') ||
                  (c >= L'a' && c <= L'z') ||
                  c == L'.' || c == L'_' || c == L'-' || c == L'/' ||
                  c == L'%' || c == L'~' || c == L'?' || c == L'#' ||
                  c == L'&' || c == L'=' || c == L'+';
        if (!ok) return FALSE;
    }
    return TRUE;
}

static BOOL find_update_script(wchar_t *out, int cap)
{
    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return FALSE;
    int slash = -1;
    for (int i = 0; exe[i]; i++)
        if (exe[i] == L'\\') slash = i;
    if (slash < 0) return FALSE;
    exe[slash + 1] = 0;
    scpy(out, cap, exe);
    scat(out, cap, L"update-extension.ps1");
    return GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES;
}

// Запускает PowerShell-скрипт обновления и ждёт завершения.
// Возвращает FALSE, если процесс не удалось запустить/дождаться.
static BOOL run_update_script(const wchar_t *script, const wchar_t *ver,
                              const wchar_t *url, DWORD *out_code)
{
    wchar_t sysroot[MAX_PATH];
    wchar_t ps[MAX_PATH];
    ps[0] = 0;
    if (GetEnvironmentVariableW(L"SystemRoot", sysroot, MAX_PATH)) {
        scpy(ps, MAX_PATH, sysroot);
        scat(ps, MAX_PATH, L"\\System32\\WindowsPowerShell\\v1.0\\powershell.exe");
    }
    if (!ps[0] || GetFileAttributesW(ps) == INVALID_FILE_ATTRIBUTES) {
        scpy(ps, MAX_PATH, L"powershell.exe");
    }

    static wchar_t cmdline[3072];
    cmdline[0] = 0;
    scat(cmdline, 3072, L"\"");
    scat(cmdline, 3072, ps);
    scat(cmdline, 3072, L"\" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"");
    scat(cmdline, 3072, script);
    scat(cmdline, 3072, L"\" -Version \"");
    scat(cmdline, 3072, ver);
    scat(cmdline, 3072, L"\"");
    if (url && url[0]) {
        scat(cmdline, 3072, L" -Url \"");
        scat(cmdline, 3072, url);
        scat(cmdline, 3072, L"\"");
    }

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    int i = 0;
    while (i < (int)sizeof(si)) ((unsigned char *)&si)[i++] = 0;
    i = 0;
    while (i < (int)sizeof(pi)) ((unsigned char *)&pi)[i++] = 0;
    si.cb = sizeof(si);

    BOOL ok = CreateProcessW(NULL, cmdline, NULL, NULL, FALSE,
                             CREATE_NO_WINDOW_FLAG, NULL, NULL, &si, &pi);
    if (!ok) return FALSE;

    DWORD wait = WaitForSingleObject(pi.hProcess, 90000);
    BOOL finished = (wait == WAIT_OBJECT_0);
    DWORD code = 1;
    if (finished) GetExitCodeProcess(pi.hProcess, &code);
    else TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (out_code) *out_code = code;
    return finished;
}

// ============================================================
// Бизнес-логика этикетки (аналог prepare_label_data из print.rs)
// ============================================================

typedef struct {
    wchar_t main_text[256];
    wchar_t header_text[256];
    BOOL    show_header;
    BOOL    force_left_header;
    BOOL    is_underlined;
    BOOL    is_bold;
} LabelData;

static BOOL is_all_digits(const wchar_t *s) {
    if (!s[0]) return FALSE;
    for (int i = 0; s[i]; i++)
        if (s[i] < L'0' || s[i] > L'9') return FALSE;
    return TRUE;
}

// Полка: ведущий дефис + непустые цифры ("-88", "-57").
// Такой формат проходит проверку /print-number (цифры/дефис/пробел),
// поэтому отдельный эндпоинт и кириллица не нужны.
static BOOL is_shelf_text(const wchar_t *text) {
    return text[0] == L'-' && is_all_digits(text + 1);
}

// Проверка "КГТ-N" (и "кгт-N").
static BOOL is_kgt(const wchar_t *main, const wchar_t *header) {
    BOOL kgt = (main[0] == L'К' || main[0] == L'к') &&
               (main[1] == L'Г' || main[1] == L'г') &&
               (main[2] == L'Т' || main[2] == L'т') && main[3] == 0;
    return kgt && header[0] && is_all_digits(header);
}

static void prepare_label_data(const wchar_t *text, const Config *c, LabelData *d) {
    // Полка ("-88"): печатаем одной крупной строкой, не разбивая по дефису.
    // Иначе main оказался бы пустым, а "88" ушло бы в мелкий header.
    if (is_shelf_text(text)) {
        for (int i = 0; i < (int)sizeof(*d); i++) ((unsigned char *)d)[i] = 0;
        scpy(d->main_text, 256, text);

        // Жирность — по общим правилам: hybrid + номер >= expand.
        long long v = stoi(text + 1);
        d->is_bold = c->hybrid && v >= (long long)c->expand;

        // Точка/подчёркивание — как у обычной ячейки.
        d->is_underlined = c->end_line;
        if (!c->end_line) scat(d->main_text, 256, L".");

        d->show_header = FALSE;
        d->force_left_header = FALSE;
        return;
    }

    wchar_t raw_main[256], raw_header[256];
    raw_main[0] = 0;
    raw_header[0] = 0;

    // Разбиваем по первому дефису.
    const wchar_t *dash = text;
    while (*dash && *dash != L'-') dash++;
    if (*dash == L'-') {
        int n = (int)(dash - text);
        int i = 0;
        for (; i < n && i < 255; i++) raw_main[i] = text[i];
        raw_main[i] = 0;
        scpy(raw_header, 256, dash + 1);
    } else {
        scpy(raw_main, 256, text);
    }

    BOOL numeric = is_all_digits(raw_main);
    long long main_val = numeric ? stoi(raw_main) : 0;
    BOOL bold = (c->hybrid && numeric && main_val >= (long long)c->expand)
                || is_kgt(raw_main, raw_header);

    if (bold) {
        // Рокировка: КГТ -> header, номер -> main.
        scpy(d->header_text, 256, raw_main);
        scpy(d->main_text, 256, raw_header);
        d->force_left_header = TRUE;
        d->show_header = TRUE;
    } else {
        scpy(d->main_text, 256, raw_main);
        d->show_header = raw_header[0] && c->id_num;
        if (d->show_header) scpy(d->header_text, 256, raw_header);
        else d->header_text[0] = 0;
        d->force_left_header = FALSE;
    }

    // Дефис у header (слева/справа по рокировке).
    if (d->show_header && d->header_text[0]) {
        static wchar_t t[260];
        t[0] = 0;
        if (d->force_left_header) { scat(t, 260, d->header_text); scat(t, 260, L"-"); }
        else                      { scat(t, 260, L"-"); scat(t, 260, d->header_text); }
        scpy(d->header_text, 256, t);
    }

    // endLine -> подчёркивание, иначе точка в конце.
    if (c->end_line) {
        d->is_underlined = TRUE;
    } else {
        d->is_underlined = FALSE;
        static wchar_t t[260];
        t[0] = 0;
        scat(t, 260, d->main_text);
        scat(t, 260, L".");
        scpy(d->main_text, 256, t);
    }
    d->is_bold = bold;
}

// ============================================================
// GDI-печать (аналог print.rs)
// ============================================================

static HFONT make_font(int px, int weight, BOOL underline) {
    return CreateFontW(px, 0, 0, 0, weight, FALSE, underline, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Arial");
}

static void text_extent(HDC hdc, const wchar_t *text, int *w, int *h) {
    SIZE sz;
    GetTextExtentPoint32W(hdc, text, slen(text), &sz);
    *w = sz.cx;
    *h = sz.cy;
}

// "30*20" -> (30, 20), строго: 1..500 мм, только <digits>*<digits>.
static BOOL parse_paper(const wchar_t *s, int *w, int *h) {
    if (!s) return FALSE;
    int wv = 0, hv = 0;
    const wchar_t *p = s;
    if (*p < L'0' || *p > L'9') return FALSE;
    while (*p >= L'0' && *p <= L'9') {
        wv = wv * 10 + (int)(*p - L'0');
        if (wv > 500) return FALSE;
        p++;
    }
    if (*p != L'*') return FALSE;
    p++;
    if (*p < L'0' || *p > L'9') return FALSE;
    while (*p >= L'0' && *p <= L'9') {
        hv = hv * 10 + (int)(*p - L'0');
        if (hv > 500) return FALSE;
        p++;
    }
    if (*p != 0) return FALSE;
    if (wv < 1 || wv > 500 || hv < 1 || hv > 500) return FALSE;
    *w = wv;
    *h = hv;
    return TRUE;
}

typedef struct {
    int width_px, height_px, margin_x, margin_y, max_allowed_w;
} Sizes;

static BOOL calc_sizes_dpi(int dx, int dy, const wchar_t *paper, Sizes *s) {
    int w_mm, h_mm;
    if (!parse_paper(paper, &w_mm, &h_mm)) return FALSE;
    if (w_mm < 1 || w_mm > 500 || h_mm < 1 || h_mm > 500) return FALSE;
    if (dx < 1 || dx > 100000 || dy < 1 || dy > 100000) return FALSE;
    // Округление, а не усечение: 43 мм при 203 dpi — это 343.6, и усечение
    // давало 343×199 вместо 344×200 (превью не совпадало с печатью).
    double wpxd = (w_mm / 25.4) * dx + 0.5;
    double hpxd = (h_mm / 25.4) * dy + 0.5;
    // double→int только после проверки диапазона (без UB).
    if (!(wpxd >= 8.0 && wpxd <= 4096.0)) return FALSE;
    if (!(hpxd >= 8.0 && hpxd <= 4096.0)) return FALSE;
    int width_px  = (int)wpxd;
    int height_px = (int)hpxd;
    int margin_x  = width_px / 20;
    int margin_y  = height_px / 20;
    int max_allowed_w = width_px - margin_x * 2;
    if (width_px < 8 || width_px > 4096 ||
        height_px < 8 || height_px > 4096) return FALSE;
    if (margin_x < 0 || margin_y < 0 || max_allowed_w <= 0) return FALSE;
    s->width_px = width_px;
    s->height_px = height_px;
    s->margin_x = margin_x;
    s->margin_y = margin_y;
    s->max_allowed_w = max_allowed_w;
    return TRUE;
}

static BOOL calc_sizes(HDC hdc, const wchar_t *paper, Sizes *s) {
    return calc_sizes_dpi(GetDeviceCaps(hdc, LOGPIXELSX),
                          GetDeviceCaps(hdc, LOGPIXELSY), paper, s);
}

// ============================================================
// Offscreen-поверхность этикетки: один memory-DC/bitmap/буфер на все
// пути рендера (GDI-печать, ESC/POS, демо). Раньше каждый путь создавал
// свои DC+bitmap, а часть путей — ещё и по два.
// ============================================================
typedef struct {
    HDC     dc;
    HBITMAP bmp;
    HGDIOBJ old_bmp;
    BYTE   *bits;      // 24-bit BGR, top-down
    int     w;
    int     h;
    int     stride;
    int     read_stride;   // stride последнего surf_read (по запрошенной ширине)
    BOOL    bits_ok;
} LabelSurface;

static LabelSurface g_surf;

static BOOL surf_ensure(int w, int h) {
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) return FALSE;
    if (g_surf.dc && w <= g_surf.w && h <= g_surf.h) return TRUE;

    int nw = w > g_surf.w ? w : g_surf.w;
    int nh = h > g_surf.h ? h : g_surf.h;
    if (nw < 16) nw = 16;
    if (nh < 16) nh = 16;
    if (nw <= 0 || nh <= 0 || nw > 4096 || nh > 4096) return FALSE;
    size_t stride = ((size_t)nw * 3 + 3) & ~(size_t)3;
    if (stride == 0 || (size_t)nh > ((size_t)-1) / stride) return FALSE;
    size_t alloc_bytes = stride * (size_t)nh;

    BYTE *bits = (BYTE *)HeapAlloc(GetProcessHeap(), 0, alloc_bytes);
    if (!bits) return FALSE;

    if (g_surf.dc) {
        SelectObject(g_surf.dc, g_surf.old_bmp);
        if (g_surf.bmp) DeleteObject(g_surf.bmp);
        DeleteDC(g_surf.dc);
        if (g_surf.bits) HeapFree(GetProcessHeap(), 0, g_surf.bits);
        g_surf.dc = NULL; g_surf.bmp = NULL; g_surf.bits = NULL;
    }

    HDC dc = CreateCompatibleDC(NULL);
    if (!dc) { HeapFree(GetProcessHeap(), 0, bits); return FALSE; }
    HBITMAP bmp = CreateCompatibleBitmap(dc, nw, nh);
    if (!bmp) {
        DeleteDC(dc);
        HeapFree(GetProcessHeap(), 0, bits);
        return FALSE;
    }

    g_surf.dc = dc;
    g_surf.bmp = bmp;
    g_surf.old_bmp = SelectObject(dc, bmp);
    g_surf.bits = bits;
    g_surf.w = nw;
    g_surf.h = nh;
    g_surf.stride = (int)stride;
    return TRUE;
}

// Готовит поверхность w×h (белый фон) и возвращает DC.
static HDC surf_begin(int w, int h) {
    if (w < 8 || h < 8) return NULL;
    if (!surf_ensure(w, h)) return NULL;
    PatBlt(g_surf.dc, 0, 0, w, h, WHITENESS);
    SetBkMode(g_surf.dc, TRANSPARENT);
    g_surf.bits_ok = FALSE;
    return g_surf.dc;
}

// Читает пиксели поверхности (один GetDIBits на этикетку).
static BOOL surf_read(int w, int h) {
    if (!g_surf.dc) return FALSE;
    if (w > g_surf.w) w = g_surf.w;
    if (h > g_surf.h) h = g_surf.h;

    BITMAPINFO bi;
    int z = 0;
    while (z < (int)sizeof(bi)) ((BYTE *)&bi)[z++] = 0;
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 24;
    bi.bmiHeader.biCompression = BI_RGB;

    g_surf.read_stride = (w * 3 + 3) & ~3;
    return GetDIBits(g_surf.dc, g_surf.bmp, 0, h, g_surf.bits, &bi,
                     DIB_RGB_COLORS) != 0;
}

// Переносит готовую этикетку на целевой DC (экран/принтер) одним BitBlt.
static void surf_blit(HDC dst, int w, int h) {
    if (!g_surf.dc) return;
    BitBlt(dst, 0, 0, w, h, g_surf.dc, 0, 0, SRCCOPY);
}

// Колонтитул. Возвращает Y после него.
static int draw_header(HDC hdc, const wchar_t *text, const Sizes *s, BOOL force_left) {
    HFONT f = make_font((int)(s->height_px * 0.20), FW_NORMAL, FALSE);
    HGDIOBJ old = SelectObject(hdc, f);

    int tw, th;
    text_extent(hdc, text, &tw, &th);

    int x = force_left ? s->margin_x : s->width_px - tw - s->margin_x;
    int y = s->margin_y;
    TextOutW(hdc, x, y, text, slen(text));

    SelectObject(hdc, old);
    DeleteObject(f);
    return y + th;
}

// Параметры размещения основного текста (нужны для обводки и шахматки).
typedef struct {
    int x, y;          // левый верхний угол ячейки текста (для TextOut)
    int ink_x;         // левый край самих цифр
    int ink_y;         // верх самих цифр внутри ячейки
    int w, h;          // размер текста в пикселях (h — высота цифр)
    int size;          // размер шрифта
    int weight;        // FW_NORMAL / FW_BOLD
} TextLayout;

// Центральный текст с автоподбором размера.
// Текст масштабируется почти линейно по размеру шрифта, поэтому вместо цикла
// «+1 px» (50+ GDI-вызовов) делаем одно измерение при реперном размере 100 px
// и линейную экстраполяцию, затем один контрольный проход с коррекцией вниз
// (метрики шрифта не идеально линейны).
// Scratch-контекст для measure_ink(): создаётся один раз и переиспользуется,
// чтобы не аллоцировать DC/bitmap/пиксельный буфер на каждый подбор кегля.
typedef struct {
    HDC     dc;
    HBITMAP bmp;
    HGDIOBJ old_bmp;
    BYTE   *bits;
    int     w;
    int     h;
    int     stride;
} InkScratch;

static InkScratch g_ink;

static BOOL ink_scratch_ensure(int w, int h) {
    if (g_ink.dc && w <= g_ink.w && h <= g_ink.h) return TRUE;

    int nw = w > g_ink.w ? w : g_ink.w;
    int nh = h > g_ink.h ? h : g_ink.h;
    if (nw < 16) nw = 16;
    if (nh < 16) nh = 16;
    int stride = (nw * 3 + 3) & ~3;

    BYTE *bits = (BYTE *)HeapAlloc(GetProcessHeap(), 0, (size_t)stride * nh);
    if (!bits) return FALSE;

    if (g_ink.dc) {
        SelectObject(g_ink.dc, g_ink.old_bmp);
        if (g_ink.bmp) DeleteObject(g_ink.bmp);
        DeleteDC(g_ink.dc);
        if (g_ink.bits) HeapFree(GetProcessHeap(), 0, g_ink.bits);
        g_ink.dc = NULL; g_ink.bmp = NULL; g_ink.bits = NULL;
    }

    HDC dc = CreateCompatibleDC(NULL);
    if (!dc) { HeapFree(GetProcessHeap(), 0, bits); return FALSE; }

    HBITMAP bmp = CreateCompatibleBitmap(dc, nw, nh);
    if (!bmp) {
        DeleteDC(dc);
        HeapFree(GetProcessHeap(), 0, bits);
        return FALSE;
    }

    g_ink.dc = dc;
    g_ink.bmp = bmp;
    g_ink.old_bmp = SelectObject(dc, bmp);
    g_ink.bits = bits;
    g_ink.w = nw;
    g_ink.h = nh;
    g_ink.stride = stride;
    return TRUE;
}

// Измеряет РЕАЛЬНЫЕ чернила текста: рендерит его в scratch memory-DC и
// сканирует пиксели. Нужно, чтобы подгонять кегль по высоте цифр, а не по
// ascent+descent, и чтобы точно отцентрировать — метрики шрифта различаются
// в Windows и Wine. top/left — смещение чернил от точки TextOut.
static BOOL measure_ink(HFONT font, const wchar_t *text,
                        int *out_w, int *out_h, int *top, int *left) {
    const int PAD = 32;

    // Габариты ячейки шрифта — на scratch-DC без bitmap: подгоняем scratch
    // ровно под текст вместо фиксированных 768×384.
    HDC ref = g_ink.dc ? g_ink.dc : CreateCompatibleDC(NULL);
    if (!ref) return FALSE;

    HGDIOBJ old_ref = SelectObject(ref, font);
    SIZE sz;
    BOOL got_extent = GetTextExtentPoint32W(ref, text, slen(text), &sz) != 0;
    SelectObject(ref, old_ref);
    if (!g_ink.dc) DeleteDC(ref);
    if (!got_extent) return FALSE;

    int w = sz.cx + PAD * 2;
    int h = sz.cy + PAD * 2;
    if (w > 4096 || h > 2048) return FALSE;

    if (!ink_scratch_ensure(w, h)) return FALSE;

    HDC dc = g_ink.dc;
    // GetDIBits пакует строки по запрошенной biWidth, а не по размеру bitmap:
    // при переиспользовании большего scratch stride был бы другим → мусор.
    int stride = (w * 3 + 3) & ~3;

    HGDIOBJ old_font = SelectObject(dc, font);
    PatBlt(dc, 0, 0, w, h, WHITENESS);
    SetBkMode(dc, TRANSPARENT);
    TextOutW(dc, PAD, PAD, text, slen(text));

    BITMAPINFO bi;
    int z = 0;
    while (z < (int)sizeof(bi)) ((BYTE *)&bi)[z++] = 0;
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 24;
    bi.bmiHeader.biCompression = BI_RGB;

    BOOL ok = FALSE;
    if (GetDIBits(dc, g_ink.bmp, 0, h, g_ink.bits, &bi, DIB_RGB_COLORS)) {
        int minx = w, maxx = -1, miny = h, maxy = -1;
        for (int y = 0; y < h; y++) {
            BYTE *row = g_ink.bits + (size_t)y * stride;
            for (int x = 0; x < w; x++) {
                BYTE *px = row + (size_t)x * 3;
                if ((30 * px[0] + 59 * px[1] + 11 * px[2]) / 100 < 128) {
                    if (x < minx) minx = x;
                    if (x > maxx) maxx = x;
                    if (y < miny) miny = y;
                    if (y > maxy) maxy = y;
                }
            }
        }
        if (maxx >= 0) {
            *out_w = maxx - minx + 1;
            *out_h = maxy - miny + 1;
            *top = miny - PAD;
            *left = minx - PAD;
            ok = TRUE;
        }
    }

    SelectObject(dc, old_font);
    return ok;
}


static void draw_main_text(HDC hdc, const wchar_t *text, const Sizes *s,
                           int y_start, BOOL underline, BOOL bold,
                           int max_ink_h, TextLayout *out) {
    int avail_h = s->height_px - y_start - s->margin_y;
    int weight = bold ? FW_BOLD : FW_NORMAL;

    // Ограничение высоты цифр (0 — без ограничения): например, чтобы
    // однозначный номер не растягивался на всю этикетку.
    int fit_h = (max_ink_h > 0 && max_ink_h < avail_h) ? max_ink_h : avail_h;

    // Стартовый кегль — по ширине и по ограничению высоты; дальше уточняем
    // по фактическим чернилам (measure_ink), а не по ascent+descent.
    HFONT f = make_font(100, weight, underline);
    HGDIOBJ old = SelectObject(hdc, f);
    int w100, h100;
    text_extent(hdc, text, &w100, &h100);
    SelectObject(hdc, old);
    DeleteObject(f);

    int size = 10;
    if (w100 > 0) {
        size = (int)((long long)100 * s->max_allowed_w / w100);
        int by_h = (int)((long long)fit_h * 100 / 65);   // старт «с запасом»
        if (by_h < size) size = by_h;
    }
    if (size > 400) size = 400;
    if (size < 6) size = 6;

    if (out) {
        out->x = 0; out->y = y_start;
        out->ink_x = 0; out->ink_y = y_start;
        out->w = 0; out->h = 0; out->size = size; out->weight = weight;
    }

    // Подгоняем кегль по фактическим чернилам: пара итераций (первая —
    // пропорциональный пересчёт, дальше уточнение).
    for (int guard = 0; guard < 6; guard++) {
        HFONT f2 = make_font(size, weight, underline);
        int tw = 0, th = 0, top = 0, left = 0;

        if (!measure_ink(f2, text, &tw, &th, &top, &left)) {
            DeleteObject(f2);
            return;
        }

        if (tw <= s->max_allowed_w && th <= fit_h) {
            int ink_x = (s->width_px - tw) / 2;
            int ink_y = y_start + (avail_h - th) / 2;   // центр — полной области
            int x = ink_x - left;
            int y = ink_y - top;
            HGDIOBJ oldf = SelectObject(hdc, f2);
            TextOutW(hdc, x, y, text, slen(text));
            SelectObject(hdc, oldf);
            DeleteObject(f2);
            if (out) {
                out->x = x; out->y = y;
                out->ink_x = ink_x; out->ink_y = ink_y;
                out->w = tw; out->h = th; out->size = size; out->weight = weight;
            }
            return;
        }

        int next = size;
        if (th > fit_h) next = (int)((long long)size * fit_h / th);
        if (tw > s->max_allowed_w) {
            int by_w = (int)((long long)size * s->max_allowed_w / tw);
            if (by_w < next) next = by_w;
        }
        if (next >= size) next = size - 1;
        DeleteObject(f2);
        if (next < 6) return;
        size = next;
    }
}

// Простая шахматная заливка: гасим каждую вторую клетку сетки.
// Раньше здесь заливались ВСЕ клетки прямоугольника — текст исчезал целиком
// (checker:true + outline:false печатало пустую этикетку).
// Паритет считаем по абсолютным координатам DC — так же, как в
// apply_checker_with_outline (внутренние пиксели заливаются там же).
static void checker_fill(HDC hdc, const TextLayout *tl, int cell) {
    if (!tl || tl->w < 1 || tl->h < 1 || cell < 1) return;

    int top = tl->ink_y != 0 ? tl->ink_y : tl->y;
    int lx = tl->ink_x != 0 ? tl->ink_x : tl->x;
    int cx0 = lx / cell;
    int cy0 = top / cell;
    int cx1 = (lx + tl->w - 1) / cell;
    int cy1 = (top + tl->h - 1) / cell;

    for (int cy = cy0; cy <= cy1; cy++) {
        for (int cx = cx0; cx <= cx1; cx++) {
            if (((cx + cy) & 1) != 0) continue;   // оставляем чёрной
            PatBlt(hdc, cx * cell, cy * cell, cell, cell, WHITENESS);
        }
    }
}

// Сколько цифр в крупной строке этикетки (дефисы, точки, пробелы не считаем).
static int count_digits(const wchar_t *s) {
    int n = 0;
    for (int i = 0; s && s[i]; i++)
        if (s[i] >= L'0' && s[i] <= L'9') n++;
    return n;
}

// Клетка шахматки зависит от количества цифр (чем крупнее цифры, тем крупнее
// клетка): 1 → 0.5 мм, 2 → 0.25 мм, 3 → 0.125 мм, 4+ → 0.05 мм.
// Минимум 1 px (на 203 dpi 0.05 мм меньше пикселя), сверху — checkerMm.
static int checker_cell_px(const Config *c, int dpi, int digits) {
    if (dpi < 1) dpi = 1;
    if (dpi > 10000) dpi = 10000;
    double mm;
    if (digits <= 1)      mm = 0.5;
    else if (digits == 2) mm = 0.25;
    else if (digits == 3) mm = 0.125;
    else                  mm = 0.05;

    int cell = dtoi_clamped(mm / 25.4 * dpi + 0.5, 0, 4096);
    // 1 px на 203 dpi термобумага печатает «серым» — клетку не видно.
    if (cell < 2) cell = 2;

    long cm = c->checker_mm_x10;
    if (cm < 0) cm = 0;
    if (cm > 5000) cm = 5000;
    int cfg = dtoi_clamped(((double)cm / 10.0) / 25.4 * dpi + 0.5, 0, 4096);
    if (cfg >= 1 && cell > cfg) cell = cfg;   // checkerMm — верхняя граница
    return cell;
}

// Толщина обводки — ровно из настроек (по умолчанию 0.5 мм), одинаково для
// любого количества цифр. 0 = контур выключен.
static int outline_pen_px(const Config *c, int dpi) {
    if (dpi < 1) dpi = 1;
    if (dpi > 10000) dpi = 10000;
    long om = c->outline_mm_x100;
    if (om < 0) om = 0;
    if (om > 5000) om = 5000;
    int pen = dtoi_clamped(((double)om / 100.0) / 25.4 * dpi + 0.5, 0, 4096);
    if (om > 0 && pen < 1) pen = 1;   // 0.05 мм < 1 px → 1 px
    return pen;
}

// Scratch для шахматки/обводки: DC, bitmap, 24-bit пиксели и карта чёрного
// переиспользуются между этикетками (раньше на каждый рендер создавался
// bitmap размером со всю этикетку и выделялось ~340 КБ буферов).
typedef struct {
    HDC     dc;
    HBITMAP bmp;
    HGDIOBJ old_bmp;
    BYTE   *bits;
    BYTE   *black;
    int     w;
    int     h;
    int     stride;
} CheckerScratch;

static CheckerScratch g_chk;

static BOOL chk_scratch_ensure(int w, int h) {
    if (g_chk.dc && w <= g_chk.w && h <= g_chk.h) return TRUE;

    int nw = w > g_chk.w ? w : g_chk.w;
    int nh = h > g_chk.h ? h : g_chk.h;
    if (nw < 16) nw = 16;
    if (nh < 16) nh = 16;
    int stride = (nw * 3 + 3) & ~3;

    BYTE *bits = (BYTE *)HeapAlloc(GetProcessHeap(), 0, (size_t)stride * nh);
    BYTE *black = (BYTE *)HeapAlloc(GetProcessHeap(), 0, (size_t)nw * nh);
    if (!bits || !black) {
        if (bits) HeapFree(GetProcessHeap(), 0, bits);
        if (black) HeapFree(GetProcessHeap(), 0, black);
        return FALSE;
    }

    if (g_chk.dc) {
        SelectObject(g_chk.dc, g_chk.old_bmp);
        if (g_chk.bmp) DeleteObject(g_chk.bmp);
        DeleteDC(g_chk.dc);
        if (g_chk.bits) HeapFree(GetProcessHeap(), 0, g_chk.bits);
        if (g_chk.black) HeapFree(GetProcessHeap(), 0, g_chk.black);
        g_chk.dc = NULL; g_chk.bmp = NULL;
        g_chk.bits = NULL; g_chk.black = NULL;
    }

    HDC dc = CreateCompatibleDC(NULL);
    if (!dc) {
        HeapFree(GetProcessHeap(), 0, bits);
        HeapFree(GetProcessHeap(), 0, black);
        return FALSE;
    }
    HBITMAP bmp = CreateCompatibleBitmap(dc, nw, nh);
    if (!bmp) {
        DeleteDC(dc);
        HeapFree(GetProcessHeap(), 0, bits);
        HeapFree(GetProcessHeap(), 0, black);
        return FALSE;
    }

    g_chk.dc = dc;
    g_chk.bmp = bmp;
    g_chk.old_bmp = SelectObject(dc, bmp);
    g_chk.bits = bits;
    g_chk.black = black;
    g_chk.w = nw;
    g_chk.h = nh;
    g_chk.stride = stride;
    return TRUE;
}

// Шахматная заливка + сплошная обводка по рельефу цифры.
// Рисуем цифру в память, находим граничные пиксели (сосед с белым) —
// они остаются чёрными (сплошной контур), а внутренние пиксели
// превращаются в шахматку. Контур точно повторяет форму глифа.
//
// Обрабатываем только bbox текста + запас на контур, а не всю этикетку:
// на 43×25 мм это ~130×150 вместо 344×200 пикселей.
static void apply_checker_with_outline(HDC hdc, const wchar_t *text,
                                       const TextLayout *tl, const Sizes *s,
                                       const Config *c, int dpi) {
    if (!tl || tl->w < 1 || tl->h < 1 || !s) return;

    int pen = outline_pen_px(c, dpi);

    // outlineMm = 0 (явно выключено) → только шахматка, без memory-DC.
    if (pen == 0) {
        checker_fill(hdc, tl, checker_cell_px(c, dpi, count_digits(text)));
        return;
    }

    int cell = checker_cell_px(c, dpi, count_digits(text));

    // bbox — по чернилам (ink_x/ink_y), а не по ячейке шрифта: у крупного
    // кегля верх ячейки далеко над цифрами и низ обрезался бы.
    int ink_x = tl->ink_x != 0 ? tl->ink_x : tl->x;
    int ink_y = tl->ink_y != 0 ? tl->ink_y : tl->y;
    int x0 = ink_x - pen - 1, y0 = ink_y - pen - 1;
    int x1 = ink_x + tl->w + pen + 1, y1 = ink_y + tl->h + pen + 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > s->width_px) x1 = s->width_px;
    if (y1 > s->height_px) y1 = s->height_px;

    int w = x1 - x0, h = y1 - y0;
    if (w < 2 || h < 2) return;

    if (!chk_scratch_ensure(w, h)) return;

    HDC mem = g_chk.dc;
    BYTE *bits = g_chk.bits;
    BYTE *black = g_chk.black;
    int stride = (w * 3 + 3) & ~3;   // как пакует GetDIBits для biWidth = w

    PatBlt(mem, 0, 0, w, h, WHITENESS);
    HFONT f = make_font(tl->size, tl->weight, FALSE);
    HGDIOBJ oldf = SelectObject(mem, f);
    SetBkMode(mem, TRANSPARENT);
    TextOutW(mem, tl->x - x0, tl->y - y0, text, slen(text));
    SelectObject(mem, oldf);
    DeleteObject(f);

    BITMAPINFO bi;
    int z = 0;
    while (z < (int)sizeof(bi)) ((BYTE *)&bi)[z++] = 0;
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 24;
    bi.bmiHeader.biCompression = BI_RGB;

    if (!GetDIBits(mem, g_chk.bmp, 0, h, bits, &bi, DIB_RGB_COLORS)) return;

    // Карта чёрных пикселей; контур считаем на месте, без второй карты edge.
    for (int y = 0; y < h; y++) {
        const BYTE *row = bits + (size_t)y * stride;
        BYTE *bl = black + (size_t)y * w;
        for (int x = 0; x < w; x++)
            bl[x] = (row[(size_t)x * 3] < 128) ? 1 : 0;
    }

    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (!black[(size_t)y * w + x]) continue;

            int is_edge = 0;
            for (int dy = -pen; dy <= pen && !is_edge; dy++) {
                int yy = y + dy;
                if (yy < 0 || yy >= h) { is_edge = 1; break; }
                const BYTE *nrow = black + (size_t)yy * w;
                for (int dx = -pen; dx <= pen; dx++) {
                    int xx = x + dx;
                    if (xx < 0 || xx >= w || !nrow[xx]) { is_edge = 1; break; }
                }
            }

            BYTE *px = bits + (size_t)y * stride + (size_t)x * 3;
            if (is_edge) {
                px[0] = px[1] = px[2] = 0;                 // сплошной контур
            } else if ((((x0 + x) / cell + (y0 + y) / cell) & 1) == 0) {
                px[0] = px[1] = px[2] = 255;               // пропуск шахматки
            }
        }
    }

    SetDIBits(mem, g_chk.bmp, 0, h, bits, &bi, DIB_RGB_COLORS);
    BitBlt(hdc, x0, y0, w, h, mem, 0, 0, SRCCOPY);
}

static BOOL draw_label(HDC hdc, const Config *c, const LabelData *d,
                       const Sizes *s, int dpi) {
    SetBkMode(hdc, TRANSPARENT);

    int y_start = s->margin_y;
    if (d->show_header && d->header_text[0])
        y_start = draw_header(hdc, d->header_text, s, d->force_left_header);

    TextLayout tl;
    draw_main_text(hdc, d->main_text, s, y_start, d->is_underlined, d->is_bold, 0, &tl);

    if (c->checker && tl.w > 0 && tl.h > 0) {
        if (c->outline) {
            apply_checker_with_outline(hdc, d->main_text, &tl, s, c, dpi);
        } else {
            checker_fill(hdc, &tl, checker_cell_px(c, dpi, count_digits(d->main_text)));
        }
    }
    return TRUE;
}

// Рисует обычную этикетку (номер) на готовом DC размера w×h (203 dpi).
// Используется демо-рендером и raw-печатью ESC/POS.
static void render_text_label(HDC hdc, int w, int h, const wchar_t *text,
                              const Config *c, int dpi) {
    Sizes s;
    s.width_px = w;
    s.height_px = h;
    s.margin_x = (int)(w * 0.05);
    s.margin_y = (int)(h * 0.05);
    s.max_allowed_w = w - s.margin_x * 2;

    LabelData d;
    prepare_label_data(text, c, &d);

    SetBkMode(hdc, TRANSPARENT);
    int y_start = s.margin_y;
    if (d.show_header && d.header_text[0])
        y_start = draw_header(hdc, d.header_text, &s, d.force_left_header);

    TextLayout tl;
    draw_main_text(hdc, d.main_text, &s, y_start, d.is_underlined, d.is_bold, 0, &tl);

    if (c->checker && tl.w > 0 && tl.h > 0) {
        if (c->outline) {
            apply_checker_with_outline(hdc, d.main_text, &tl, &s, c, dpi);
        } else {
            checker_fill(hdc, &tl, checker_cell_px(c, dpi, count_digits(d.main_text)));
        }
    }
}

// Прототипы для превью-режима (определения ниже по файлу).
static void draw_qr_label_core(HDC hdc, const wchar_t *text, int w, int h,
                               int module_px, int margin_x, int gap_between,
                               int prefix_size, int suffix_size);
static void draw_number_qr_core(HDC hdc, const wchar_t *text,
                                const wchar_t *qr_text, const Config *c,
                                int w, int h, int dpi);
static BOOL demo_save_surface(const wchar_t *path, int w, int h);

// ============================================================
// Превью вместо печати (config.previewDir)
//
// Если папка задана, этикетка не уходит на принтер, а рендерится тем же
// кодом в BMP: label_<текст>_<тики>.bmp. Удобно тестировать всю цепочку
// «Ozon → расширение → HTTP → файл» без бумаги.
// ============================================================
// Возврат: 1 — превью сохранено, 0 — превью не настроено (печатать как обычно),
//          -1 — превью настроено, но файл записать не удалось (неверный путь и т.п.).
static int preview_label(const Config *c, const wchar_t *text,
                          const wchar_t *qr, BOOL qr_label) {
    if (!c->preview_dir[0]) return FALSE;

    const int dpi = 203;
    Sizes s;
    if (!calc_sizes_dpi(dpi, dpi, c->paper, &s)) {
        log_line(L"ОШИБКА превью: неверный размер бумаги");
        return TRUE;
    }

    HDC mem = surf_begin(s.width_px, s.height_px);
    if (!mem) {
        log_line(L"ОШИБКА превью: нет поверхности рендера");
        return TRUE;
    }

    if (!qr_label && c->qr_with_number && (!qr || !qr[0])) {
        log_line(L"ПРЕВЬЮ без QR: в запросе не было ШК товара (qr)");
    }

    if (qr_label) {
        draw_qr_label_core(mem, text, s.width_px, s.height_px,
                           (int)c->qr_module_px, 4, 1, 32, 48);
    } else if (c->qr_with_number && qr && qr[0]) {
        draw_number_qr_core(mem, text, qr, c, s.width_px, s.height_px, dpi);
    } else {
        render_text_label(mem, s.width_px, s.height_px, text, c, dpi);
    }

    // Имя файла: папка + label_<[0-9a-zA-Z-]>_<тики>.bmp
    wchar_t path[MAX_PATH];
    scpy(path, MAX_PATH, c->preview_dir);
    int n = slen(path);
    if (n > 0 && path[n - 1] != L'\\' && path[n - 1] != L'/')
        scat(path, MAX_PATH, L"\\");
    scat(path, MAX_PATH, L"label_");

    int k = slen(path);
    for (int i = 0; text[i] && k < MAX_PATH - 24; i++) {
        wchar_t ch = text[i];
        if ((ch >= L'0' && ch <= L'9') || (ch >= L'a' && ch <= L'z') ||
            (ch >= L'A' && ch <= L'Z') || ch == L'-')
            path[k++] = ch;
    }
    path[k] = 0;

    wchar_t num[32];
    itos((long long)GetTickCount(), num, 32);
    scat(path, MAX_PATH, L"_");
    scat(path, MAX_PATH, num);
    scat(path, MAX_PATH, L".bmp");

    CreateDirectoryW(c->preview_dir, NULL);
    BOOL ok = demo_save_surface(path, s.width_px, s.height_px);

    wchar_t m[MAX_PATH + 96];
    scpy(m, MAX_PATH + 96, ok ? L"ПРЕВЬЮ сохранено: " : L"ОШИБКА превью: ");
    scat(m, MAX_PATH + 96, path);
    log_line(m);
    return ok ? 1 : -1;
}

// Печать текстовой этикетки.
static BOOL print_text(const wchar_t *text, const Config *c) {
    if (!c->printer[0]) {
        log_line(L"ОШИБКА печати: принтер не выбран (config.json → printer пустой)");
        return FALSE;
    }

    HDC hdc = CreateDCW(c->printer, c->printer, NULL, NULL);
    if (!hdc) {
        wchar_t m[320];
        scpy(m, 320, L"ОШИБКА печати: CreateDCW не удался для принтера ");
        scat(m, 320, c->printer);
        log_line(m);
        return FALSE;
    }

    int dpi = GetDeviceCaps(hdc, LOGPIXELSX);
    int dpi_y = GetDeviceCaps(hdc, LOGPIXELSY);

    Sizes s;
    if (!calc_sizes_dpi(dpi, dpi_y, c->paper, &s)) {
        log_line(L"ОШИБКА печати: неверный размер бумаги");
        DeleteDC(hdc);
        return FALSE;
    }

    static wchar_t doc[300];
    doc[0] = 0;
    scat(doc, 300, L"Ячейка: ");
    scat(doc, 300, text);

    DOCINFOW di;
    int i = 0;
    while (i < (int)sizeof(di)) ((unsigned char *)&di)[i++] = 0;
    di.cbSize = sizeof(DOCINFOW);
    di.lpszDocName = doc;

    if (StartDocW(hdc, &di) <= 0) {
        log_line(L"ОШИБКА печати: StartDocW не удался");
        DeleteDC(hdc);
        return FALSE;
    }
    if (StartPage(hdc) <= 0) {
        log_line(L"ОШИБКА печати: StartPage не удался");
        AbortDoc(hdc);
        DeleteDC(hdc);
        return FALSE;
    }

    // Рисуем в память и отдаём драйверу один BitBlt: TextOut/PatBlt на
    // printer DC дороже, чем в памяти.
    HDC mem = surf_begin(s.width_px, s.height_px);
    LabelData d;
    prepare_label_data(text, c, &d);

    BOOL ok = mem != NULL && draw_label(mem, c, &d, &s, dpi);
    if (ok) surf_blit(hdc, s.width_px, s.height_px);

    EndPage(hdc);
    EndDoc(hdc);
    DeleteDC(hdc);

    if (ok) {
        wchar_t m[360];
        scpy(m, 360, L"Печать выполнена: ");
        scat(m, 360, text);
        if (c->checker) {
            scat(m, 360, c->outline ? L" [checker+outline]" : L" [checker]");
        }
        log_line(m);
    } else {
        log_line(L"ОШИБКА печати: draw_label вернул FALSE");
    }
    return ok;
}


// ============================================================
// HTTP-сервер (Winsock)
// ============================================================

// Печать комбинированной этикетки (QR слева/справа + значение по центру).
static BOOL print_qr_label(const wchar_t *text, const Config *c);

// Печать этикетки «номер ячейки + QR товара» (qrWithNumber).
static BOOL print_text_with_qr(const wchar_t *text, const wchar_t *qr_text,
                               const Config *c);
static void draw_number_qr_core(HDC hdc, const wchar_t *text,
                                const wchar_t *qr_text, const Config *c,
                                int w, int h, int dpi);

// Сохранение поверхности рендера в BMP (определено в демо-секции).
static BOOL demo_save_surface(const wchar_t *path, int w, int h);

// RAW-печать ESC/POS (printerMode = "escpos"): без драйвера печати.
static BOOL raw_ready(const Config *c);
static BOOL print_raw(const wchar_t *text, const wchar_t *qr, BOOL qr_label,
                      const Config *c);

// Отправка ответа с CORS-заголовками. body — UTF-8.
static void send_response(SOCKET s, int status, const char *ctype,
                          const char *body, int body_len) {
    static char head[512];
    const char *status_text =
        (status == 200) ? "OK" :
        (status == 204) ? "No Content" :
        (status == 400) ? "Bad Request" :
        (status == 404) ? "Not Found" :
        (status == 405) ? "Method Not Allowed" :
        (status == 503) ? "Service Unavailable" : "Internal Server Error";

    int hl = wsprintfA(head,
        "HTTP/1.1 %d %s\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
        "Access-Control-Allow-Headers: Content-Type\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %d\r\n"
        "Connection: close\r\n\r\n",
        status, status_text, ctype, body_len);

    // send может отправить не всё за раз — крутим цикл.
    const char *parts[2] = { head, body };
    int lens[2] = { hl, body_len };
    for (int p = 0; p < 2; p++) {
        int off = 0;
        while (off < lens[p]) {
            int n = send(s, parts[p] + off, lens[p] - off, 0);
            if (n <= 0) return;
            off += n;
        }
    }
}

static void send_json(SOCKET s, int status, const wchar_t *json_wide) {
    static char body[JSON_MAX];
    int len = 0;
    if (wide_to_utf8(json_wide, body, JSON_MAX))
        while (body[len]) len++;
    send_response(s, status, "application/json; charset=utf-8", body, len);
}

static void send_text(SOCKET s, int status, const char *text) {
    int len = 0;
    while (text[len]) len++;
    send_response(s, status, "text/plain; charset=utf-8", text, len);
}

// Чтение одного HTTP-запроса. Возвращает: метод (0=GET,1=POST,2=OPTIONS),
// путь (wide), тело (wide, UTF-8 конверсия внутри).
typedef struct {
    int     method;               // 0 GET, 1 POST, 2 OPTIONS
    wchar_t path[256];
    wchar_t body[BODY_MAX];
    int     body_len;             // символов
} Request;

static BOOL read_request(SOCKET s, Request *r) {
    static char buf[BODY_MAX * 2];
    int total = 0;
    int hdr_len = 0;
    BOOL hdr_found = FALSE;
    BOOL have_len = FALSE;
    int content_len = 0;

    // Сервер однопоточный: если клиент открыл соединение и молчит, recv
    // висел бы бесконечно и вся печать вставала. 5 с достаточно для
    // loopback-запроса с телом ≤ BODY_MAX.
    DWORD rcv_timeout = 5000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO,
               (const char *)&rcv_timeout, sizeof(rcv_timeout));

    // Читаем заголовки (+ тело по Content-Length).
    while (total < (int)sizeof(buf) - 1) {
        int n = recv(s, buf + total, (int)sizeof(buf) - 1 - total, 0);
        if (n <= 0) break;
        total += n;
        buf[total] = 0;

        // Конец заголовков?
        char *hdr_end = 0;
        for (int i = 0; i + 3 < total; i++) {
            if (buf[i] == '\r' && buf[i + 1] == '\n' &&
                buf[i + 2] == '\r' && buf[i + 3] == '\n') { hdr_end = buf + i + 4; break; }
        }
        if (!hdr_end) continue;
        hdr_found = TRUE;
        hdr_len = (int)(hdr_end - buf);

        // Content-Length — ищем прямо в char-буфере, без wide-конверсии
        // заголовка (экономия 64 KB стека на запрос + ускорение).
        have_len = FALSE;
        content_len = 0;
        {
            static const char key[] = "ontent-Length:";  // 14 символов после 'C'
            for (int i = 0; i + 15 <= hdr_len; i++) {
                if (buf[i] != 'C' && buf[i] != 'c') continue;
                int j = 0;
                while (j < 14 && buf[i + 1 + j] == key[j]) j++;
                if (j == 14) {
                    have_len = TRUE;
                    const char *p = buf + i + 15;
                    const char *end = buf + hdr_len;
                    while (p < end && (*p == ' ' || *p == '\t')) p++;
                    while (p < end && *p >= '0' && *p <= '9') {
                        content_len = content_len * 10 + (*p++ - '0');
                        if (content_len > BODY_MAX - 1) return FALSE;  // мусор/атака
                    }
                    break;
                }
            }
        }

        int body_avail = total - hdr_len;
        if (!have_len || body_avail >= content_len) break;   // всё прочитано
    }
    if (total == 0 || !hdr_found) return FALSE;
    if (have_len && total - hdr_len < content_len) return FALSE;  // усечённое тело
    buf[total] = 0;

    // Метод.
    r->method = 0;
    if (buf[0] == 'P' && buf[1] == 'O' && buf[2] == 'S' && buf[3] == 'T') r->method = 1;
    else if (buf[0] == 'O' && buf[1] == 'P' && buf[2] == 'T' && buf[3] == 'I') r->method = 2;

    // Путь: после первого пробела до второго.
    {
        wchar_t wfirst[BODY_MAX];
        int line_end = 0;
        while (line_end < total && buf[line_end] != '\r' && buf[line_end] != '\n') line_end++;
        if (!utf8_to_wide(buf, line_end, wfirst, BODY_MAX)) return FALSE;

        // "GET /path HTTP/1.1"
        int i = 0;
        while (wfirst[i] && wfirst[i] != L' ') i++;
        if (wfirst[i] != L' ') return FALSE;
        i++;
        int j = 0;
        while (wfirst[i] && wfirst[i] != L' ' && wfirst[i] != L'?' && j < 255)
            r->path[j++] = wfirst[i++];
        if (wfirst[i] && wfirst[i] != L' ' && wfirst[i] != L'?')
            return FALSE;              // путь длиннее 255 — не обрезаем молча
        r->path[j] = 0;
    }

    // Тело.
    r->body[0] = 0;
    r->body_len = 0;
    {
        int body_off = hdr_len;        // сразу после CRLFCRLF
        int body_bytes = have_len ? content_len : (total - body_off);
        if (body_bytes > 0) {
            if (!utf8_to_wide(buf + body_off, body_bytes, r->body, BODY_MAX))
                return FALSE;
        }
        r->body_len = slen(r->body);
    }
    return TRUE;
}

// Обработка одного запроса (роутинг, аналог handle в server.rs).
static void handle_request(SOCKET s, Request *r) {
    static wchar_t json[JSON_MAX];
    static wchar_t tmp[2048];

    if (r->method == 2) {                       // CORS preflight
        send_response(s, 204, "text/plain", "", 0);
        return;
    }

    // ---- GET ----
    if (r->method == 0) {
        if (sascii(r->path, "/")) {
            send_json(s, 200, L"{\"status\": true}");
            return;
        }
        if (sascii(r->path, "/status-printer")) {
            BOOL online = g_cfg.printer[0] && printer_online_cached(g_cfg.printer);
            send_json(s, 200, online ? L"{\"printerOnline\": true}"
                                     : L"{\"printerOnline\": false}");
            return;
        }
        if (sascii(r->path, "/listPrinters")) {
            static wchar_t printers[8][256];
            int count = list_printers(printers, 8);

            json[0] = 0;
            scat(json, JSON_MAX, L"{\"listPrinters\":[");
            for (int i = 0; i < count; i++) {
                if (i) scat(json, JSON_MAX, L",");
                scat(json, JSON_MAX, L"\"");
                jesc(printers[i], tmp, 2048);
                scat(json, JSON_MAX, tmp);
                scat(json, JSON_MAX, L"\"");
            }
            scat(json, JSON_MAX, L"]}");
            send_json(s, 200, json);
            return;
        }
        if (sascii(r->path, "/papers")) {
            json[0] = 0;
            scat(json, JSON_MAX, L"{\"papers\":[");
            for (int i = 0; i < g_cfg.papers_count; i++) {
                if (i) scat(json, JSON_MAX, L",");
                scat(json, JSON_MAX, L"\"");
                scat(json, JSON_MAX, g_cfg.papers[i]);
                scat(json, JSON_MAX, L"\"");
            }
            scat(json, JSON_MAX, L"]}");
            send_json(s, 200, json);
            return;
        }
        if (sascii(r->path, "/config")) {
            cfg_to_api_json(json, JSON_MAX);
            send_json(s, 200, json);
            return;
        }
        if (sascii(r->path, "/service")) {
            json[0] = 0;
            scat(json, JSON_MAX, L"{\"installed\": ");
            scat(json, JSON_MAX,
                 (service_installed() || autostart_installed()) ? L"true"
                                                                 : L"false");
            scat(json, JSON_MAX, L"}");
            send_json(s, 200, json);
            return;
        }
        send_json(s, 404, L"{\"error\": \"not found\"}");
        return;
    }

    // ---- POST ----
    if (r->method == 1) {
        if (sascii(r->path, "/config")) {
            // Тело должно быть JSON-объектом (начинается с '{').
            const wchar_t *b = r->body;
            while (*b == L' ') b++;
            if (*b != L'{') {
                send_json(s, 400, L"{\"error\": \"ожидается JSON-объект\"}");
                return;
            }
            cfg_apply_json(b);
            if (!cfg_save()) {
                send_json(s, 500, L"{\"error\": \"ошибка сохранения конфигурации\"}");
                return;
            }
            cfg_to_api_json(json, JSON_MAX);
            send_json(s, 200, json);
            return;
        }
        if (sascii(r->path, "/print-number")) {
            wchar_t text[256];
            if (!json_str(r->body, L"text", text, 256)) {
                send_text(s, 400, "no text");
                return;
            }
            // Проверка исходного текста ДО санитизации (аналог is_printable
            // из cell.rs): только цифры, дефис, пробел + минимум одна цифра.
            // «Возврат-1», «Прямой поток - 5» и прочая кириллица отсекаются —
            // печатаем только номер ячейки.
            {
                BOOL has_digit = FALSE;
                BOOL ok_chars = text[0] != 0;
                for (int i = 0; text[i] && ok_chars; i++) {
                    wchar_t c = text[i];
                    if (c >= L'0' && c <= L'9') has_digit = TRUE;
                    else if (c != L'-' && c != L' ') ok_chars = FALSE;
                }
                if (!ok_chars || !has_digit) {
                    send_text(s, 400, "not a cell number");
                    return;
                }
            }
            // Санитизация: цифры и дефис (аналог sanitize_cell_number).
            static wchar_t clean[256];
            int j = 0;
            for (int i = 0; text[i] && j < 255; i++)
                if ((text[i] >= L'0' && text[i] <= L'9') || text[i] == L'-')
                    clean[j++] = text[i];
            clean[j] = 0;

            if (!clean[0]) { send_text(s, 400, "empty"); return; }

            // Номер ячейки — не больше 4 цифр в каждой части (максимум 9999):
            // "163-1", "1234", "-1234" — ок; "12345", "12345-1", "-12345" — 400.
            {
                const wchar_t *t = clean;
                if (*t == L'-') t++;                    // полка: "-1234"
                int n = 0;
                while (t[n] >= L'0' && t[n] <= L'9') n++;

                BOOL digits_ok = n >= 1 && n <= 4;

                if (digits_ok) {
                    const wchar_t *dash = t + n;
                    if (*dash == L'-') {
                        const wchar_t *u = dash + 1;
                        int m = 0;
                        while (u[m] >= L'0' && u[m] <= L'9') m++;
                        digits_ok = m >= 1 && m <= 4 && u[m] == 0;
                    } else {
                        digits_ok = *dash == 0;
                    }
                }

                if (!digits_ok) {
                    send_text(s, 400, "cell digits 1..4");
                    return;
                }
            }

            // Необязательный QR товара: {"text":"163-1","qr":"ii19382868529"}.
            // Расширение кладёт сюда штрихкод из ответа Ozon; печатается
            // только если включён qrWithNumber.
            wchar_t qr_text[256];
            qr_text[0] = 0;
            if (json_str(r->body, L"qr", qr_text, 256) && qr_text[0]) {
                BOOL qr_ok = TRUE;
                for (int i = 0; qr_text[i]; i++)
                    if (qr_text[i] < 32 || qr_text[i] >= 127) { qr_ok = FALSE; break; }
                if (!qr_ok) { send_text(s, 400, "non-ascii qr"); return; }
            }

            if (!g_cfg.running) { send_text(s, 503, "stopped"); return; }

            // Превью-режим: рендер в BMP вместо печати (принтер не нужен).
            {
                int pv = preview_label(&g_cfg, clean, qr_text, FALSE);
                if (pv == 1) { send_text(s, 200, "OK"); return; }
                if (pv < 0) { send_text(s, 500, "preview failed"); return; }
            }

            // RAW (ESC/POS): размер бумаги и статус спулера не нужны.
            if (seq(g_cfg.printer_mode, L"escpos")) {
                if (!raw_ready(&g_cfg)) { send_text(s, 503, "no printer"); return; }
                if (print_raw(clean, qr_text, FALSE, &g_cfg)) send_text(s, 200, "OK");
                else send_text(s, 500, "print failed");
                return;
            }

            if (!g_cfg.printer[0]) { send_text(s, 503, "no printer"); return; }
            if (!status_printer(g_cfg.printer)) { send_text(s, 503, "printer offline"); return; }

            if (qr_text[0] && !g_cfg.qr_with_number) {
                wchar_t m[320];
                scpy(m, 320, L"QR не напечатан: qrWithNumber выключен (");
                scat(m, 320, qr_text);
                scat(m, 320, L")");
                log_line(m);
            }

            if (g_cfg.qr_with_number && !qr_text[0]) {
                log_line(L"Печать без QR: в запросе не было ШК товара (qr)");
            }

            if (g_cfg.qr_with_number && qr_text[0]) {
                if (print_text_with_qr(clean, qr_text, &g_cfg)) send_text(s, 200, "OK");
                else send_text(s, 500, "print failed");
                return;
            }

            if (print_text(clean, &g_cfg)) send_text(s, 200, "OK");
            else send_text(s, 500, "print failed");
            return;
        }
        if (sascii(r->path, "/print-barcode")) {
            wchar_t text[256];
            if (!json_str(r->body, L"text", text, 256) || !text[0]) {
                send_text(s, 400, "no text");
                return;
            }
            // Только ASCII 32..126 — кириллица отклоняется.
            BOOL ascii_ok = TRUE;
            for (int i = 0; text[i]; i++)
                if (text[i] < 32 || text[i] >= 127) { ascii_ok = FALSE; break; }
            if (!ascii_ok) { send_text(s, 400, "non-ascii"); return; }

            if (!g_cfg.running) { send_text(s, 503, "stopped"); return; }

            {
                int pv = preview_label(&g_cfg, text, NULL, TRUE);
                if (pv == 1) { send_text(s, 200, "OK"); return; }
                if (pv < 0) { send_text(s, 500, "preview failed"); return; }
            }

            if (seq(g_cfg.printer_mode, L"escpos")) {
                if (!raw_ready(&g_cfg)) { send_text(s, 503, "no printer"); return; }
                if (print_raw(text, NULL, TRUE, &g_cfg)) send_text(s, 200, "OK");
                else send_text(s, 500, "print failed");
                return;
            }

            if (!g_cfg.printer[0]) { send_text(s, 503, "no printer"); return; }
            if (!status_printer(g_cfg.printer)) { send_text(s, 503, "printer offline"); return; }

            if (print_qr_label(text, &g_cfg)) send_text(s, 200, "OK");
            else send_text(s, 500, "print failed");
            return;
        }
        if (sascii(r->path, "/update/extension")) {
            wchar_t ver[80];
            wchar_t url[600];
            ver[0] = 0;
            url[0] = 0;
            if (!json_str(r->body, L"version", ver, 80) || !update_version_valid(ver)) {
                send_json(s, 400, L"{\"error\": \"bad version\"}");
                return;
            }
            if (json_str(r->body, L"url", url, 600) && url[0]) {
                if (!update_url_valid(url)) {
                    send_json(s, 400, L"{\"error\": \"bad url\"}");
                    return;
                }
            }
            wchar_t script[MAX_PATH];
            if (!find_update_script(script, MAX_PATH)) {
                send_json(s, 404, L"{\"error\": \"update-extension.ps1 not found\"}");
                return;
            }
            log_line(L"Обновление расширения: запуск update-extension.ps1");
            DWORD code = 1;
            if (!run_update_script(script, ver, url, &code)) {
                send_json(s, 500, L"{\"error\": \"update failed to start\"}");
                return;
            }
            if (code != 0) {
                wchar_t nbuf[32];
                itos((long long)code, nbuf, 32);
                json[0] = 0;
                scat(json, JSON_MAX, L"{\"error\": \"update failed\", \"code\": ");
                scat(json, JSON_MAX, nbuf);
                scat(json, JSON_MAX, L"}");
                send_json(s, 500, json);
                return;
            }
            json[0] = 0;
            scat(json, JSON_MAX, L"{\"ok\": true, \"version\": \"");
            scat(json, JSON_MAX, ver);
            scat(json, JSON_MAX, L"\"}");
            send_json(s, 200, json);
            return;
        }
        if (sascii(r->path, "/service/install")) {
            // Из работающего процесса только регистрируем автозапуск:
            // запускать вторую копию сейчас нельзя (порт 5000 занят).
            if (!service_register(FALSE)) {
                send_json(s, 500,
                          L"{\"error\": \"не удалось установить службу (нужны права администратора)\"}");
                return;
            }
            send_json(s, 200, L"{\"ok\": true}");
            return;
        }
        if (sascii(r->path, "/service/uninstall")) {
            BOOL was_service = g_is_service;
            BOOL ok = service_unregister(!was_service);
            if (ok) uninstall_autostart();
            if (!ok) {
                send_json(s, 500, L"{\"error\": \"ошибка удаления службы\"}");
                return;
            }
            send_json(s, 200, L"{\"ok\": true}");
            if (was_service) InterlockedExchange(&g_stop_flag, 1);
            return;
        }
        send_json(s, 404, L"{\"error\": \"not found\"}");
        return;
    }

    send_json(s, 405, L"{\"error\": \"method not allowed\"}");
}

// Запуск сервера (блокирующий, аналог server::spawn + бесконечный цикл).
static void run_server(void) {
    cfg_load();
    log_line(L"=== Служба запущена ===");

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        log_line(L"ОШИБКА: WSAStartup не удался");
        return;
    }

    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) {
        log_line(L"ОШИБКА: socket() не удался");
        WSACleanup();
        return;
    }

    struct sockaddr_in addr;
    int i = 0;
    while (i < (int)sizeof(addr)) ((unsigned char *)&addr)[i++] = 0;
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);   // только 127.0.0.1
    addr.sin_port = htons(DEFAULT_PORT);

    // SO_REUSEADDR — чтобы служба перезапускалась сразу.
    BOOL reuse = TRUE;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, (char *)&reuse, sizeof(reuse));

    if (bind(listener, (struct sockaddr *)&addr, sizeof(addr)) == SOCKET_ERROR) {
        wchar_t m[128];
        wsprintfW(m, L"ОШИБКА: bind() на порт %d не удался (порт занят?)", DEFAULT_PORT);
        log_line(m);
        closesocket(listener);
        WSACleanup();
        return;
    }
    if (listen(listener, 8) == SOCKET_ERROR) {
        log_line(L"ОШИБКА: listen() не удался");
        closesocket(listener);
        WSACleanup();
        return;
    }

    wchar_t m[128];
    wsprintfW(m, L"Сервер слушает http://127.0.0.1:%d", DEFAULT_PORT);
    log_line(m);

    // select с таймаутом: даёт штатно завершиться службе по STOP/Shutdown.
    while (!stop_requested()) {
        fd_set rfds;
        struct timeval tv;
        FD_ZERO(&rfds);
        FD_SET(listener, &rfds);
        tv.tv_sec = 0;
        tv.tv_usec = 250000;
        int sel = select(0, &rfds, NULL, NULL, &tv);
        if (sel <= 0) continue;
        if (!FD_ISSET(listener, &rfds)) continue;

        SOCKET client = accept(listener, NULL, NULL);
        if (client == INVALID_SOCKET) continue;

        Request req;
        if (read_request(client, &req))
            handle_request(client, &req);

        closesocket(client);
    }

    closesocket(listener);
    WSACleanup();
    log_line(L"=== Служба остановлена ===");
}

// ============================================================
// ============================================================
// ============================================================
// QR-код: QR Code generator library (C) by Project Nayuki (MIT)
// https://www.nayuki.io/page/qr-code-generator-library
//
// Copyright (c) Project Nayuki. (MIT License)
// Permission is hereby granted, free of charge, to any person obtaining a copy of
// this software and associated documentation files (the "Software"), to deal in
// the Software without restriction, including without limitation the rights to
// use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of
// the Software, and to permit persons to whom the Software is furnished to do so,
// subject to the following conditions:
// - The above copyright notice and this permission notice shall be included in
//   all copies or substantial portions of the Software.
// - The Software is provided "as is", without warranty of any kind, express or
//   implied, including but not limited to the warranties of merchantability,
//   fitness for a particular purpose and noninfringement. In no event shall the
//   authors or copyright holders be liable for any claim, damages or other
//   liability, whether in an action of contract, tort or otherwise, arising from,
//   out of or in connection with the Software or the use or other dealings in the
//   Software.
//
// Адаптировано под single-file/no-CRT/no-malloc: все функции и типы static,
// с префиксом nq_/NayukiQr; memset/memmove/strlen/strchr/abs/assert заменены
// локальными хелперами. Алгоритм и таблицы соответствуют qrcodegen.c.
// ============================================================

typedef unsigned char  pnqr_u8;
typedef unsigned short pnqr_u16;
typedef unsigned int   pnqr_u32;
typedef unsigned long long pnqr_u64;
typedef signed char    pnqr_s8;
typedef signed short   pnqr_s16;
typedef signed int     pnqr_s32;
#define PNQR_INT32_MAX 2147483647

#define MODE_NUMERIC        0
#define MODE_ALPHANUMERIC   1
#define MODE_BYTE           2
#define ECC_LOW             0
#define ECC_MEDIUM          1
#define ECC_QUARTILE        2
#define ECC_HIGH            3

typedef struct PnQr {
    pnqr_u8 version;
    pnqr_u8 size;
    pnqr_u8 ecc;
    pnqr_u8 mode;
    pnqr_u8 mask;
    pnqr_u8 *modules;
} PnQr;

#define NQ_VERSION_MIN 1
#define NQ_VERSION_MAX 40
#define NQ_BUFFER_LEN_FOR_VERSION(n) ((((n) * 4 + 17) * ((n) * 4 + 17) + 7) / 8 + 1)
#define NQ_BUFFER_LEN_MAX NQ_BUFFER_LEN_FOR_VERSION(NQ_VERSION_MAX)
#define NQ_REED_SOLOMON_DEGREE_MAX 30
#define NQ_LENGTH_OVERFLOW (-1)
#define NQ_INT16_MAX 32767
#define NQ_LONG_MAX 2147483647L
#define NQ_SIZE_MAX ((size_t)-1)

#define NQ_MODE_NUMERIC      0x1
#define NQ_MODE_ALPHANUMERIC 0x2
#define NQ_MODE_BYTE         0x4
#define NQ_MODE_KANJI        0x8
#define NQ_MODE_ECI          0x7

#define NQ_ECC_LOW       0
#define NQ_ECC_MEDIUM    1
#define NQ_ECC_QUARTILE  2
#define NQ_ECC_HIGH      3

#define NQ_MASK_AUTO (-1)
#define NQ_MASK_0 0
#define NQ_MASK_1 1
#define NQ_MASK_2 2
#define NQ_MASK_3 3
#define NQ_MASK_4 4
#define NQ_MASK_5 5
#define NQ_MASK_6 6
#define NQ_MASK_7 7

#define NQ_ASSERT(x) ((void)0)

typedef struct NayukiQrSegment {
    int mode;
    int numChars;
    pnqr_u8 *data;
    int bitLength;
} NayukiQrSegment;

// ---- локальные замены libc (CRT запрещён) ----
static void pnqr_memset(void *d, int c, size_t n) {
    unsigned char *p = (unsigned char *)d;
    while (n--) *p++ = (unsigned char)c;
}
static size_t pnqr_strlen(const char *s) {
    const char *p = s;
    while (*p) p++;
    return (size_t)(p - s);
}
static void nq_memmove(void *d, const void *s, size_t n) {
    unsigned char *dp = (unsigned char *)d;
    const unsigned char *sp = (const unsigned char *)s;
    if (dp == sp) return;
    if (dp < sp) {
        while (n--) *dp++ = *sp++;
    } else {
        dp += n;
        sp += n;
        while (n--) *--dp = *--sp;
    }
}
static long nq_labs(long v) { return v < 0 ? -v : v; }
static int nq_abs(int v) { return v < 0 ? -v : v; }

// ---- таблицы ECC (Project Nayuki, qrcodegen.c) ----
static const pnqr_s8 NQ_ECC_CODEWORDS_PER_BLOCK[4][41] = {
    {-1,  7, 10, 15, 20, 26, 18, 20, 24, 30, 18, 20, 24, 26, 30, 22, 24, 28, 30, 28, 28, 28, 28, 30, 30, 26, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},  // Low
    {-1, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26, 30, 22, 22, 24, 24, 28, 28, 26, 26, 26, 26, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28},  // Medium
    {-1, 13, 22, 18, 26, 18, 24, 18, 22, 20, 24, 28, 26, 24, 20, 30, 24, 28, 28, 26, 30, 28, 30, 30, 30, 30, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},  // Quartile
    {-1, 17, 28, 22, 16, 22, 28, 26, 26, 24, 28, 24, 28, 22, 24, 24, 30, 28, 28, 26, 28, 30, 24, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},  // High
};

static const pnqr_s8 NQ_NUM_ERROR_CORRECTION_BLOCKS[4][41] = {
    {-1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 4,  4,  4,  4,  4,  6,  6,  6,  6,  7,  8,  8,  9,  9, 10, 12, 12, 12, 13, 14, 15, 16, 17, 18, 19, 19, 20, 21, 22, 24, 25},  // Low
    {-1, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5,  5,  8,  9,  9, 10, 10, 11, 13, 14, 16, 17, 17, 18, 20, 21, 23, 25, 26, 28, 29, 31, 33, 35, 37, 38, 40, 43, 45, 47, 49},  // Medium
    {-1, 1, 1, 2, 2, 4, 4, 6, 6, 8, 8,  8, 10, 12, 16, 12, 17, 16, 18, 21, 20, 23, 23, 25, 27, 29, 34, 34, 35, 38, 40, 43, 45, 48, 51, 53, 56, 59, 62, 65, 68},  // Quartile
    {-1, 1, 1, 2, 4, 4, 4, 5, 6, 8, 8, 11, 11, 16, 16, 18, 16, 19, 21, 25, 25, 25, 34, 30, 32, 35, 37, 40, 42, 45, 48, 51, 54, 57, 60, 63, 66, 70, 74, 77, 81},  // High
};

static const int NQ_PENALTY_N1 =  3;
static const int NQ_PENALTY_N2 =  3;
static const int NQ_PENALTY_N3 = 40;
static const int NQ_PENALTY_N4 = 10;

static const char NQ_ALPHANUMERIC_CHARSET[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";

static int nq_alnumIndex(char c) {
    for (int i = 0; NQ_ALPHANUMERIC_CHARSET[i] != 0; i++) {
        if (NQ_ALPHANUMERIC_CHARSET[i] == c) return i;
    }
    return -1;
}

static int nq_isNumeric(const char *text) {
    for (; *text != 0; text++) {
        if (*text < '0' || *text > '9') return 0;
    }
    return 1;
}

static int nq_isAlphanumeric(const char *text) {
    for (; *text != 0; text++) {
        if (nq_alnumIndex(*text) < 0) return 0;
    }
    return 1;
}

// ---- низкоуровневые функции кодирования ----
static void nq_appendBitsToBuffer(unsigned int val, int numBits, pnqr_u8 buffer[], int *bitLen) {
    for (int i = numBits - 1; i >= 0; i--, (*bitLen)++)
        buffer[*bitLen >> 3] |= (pnqr_u8)(((val >> i) & 1) << (7 - (*bitLen & 7)));
}

static int nq_getNumRawDataModules(int ver) {
    int result = (16 * ver + 128) * ver + 64;
    if (ver >= 2) {
        int numAlign = ver / 7 + 2;
        result -= (25 * numAlign - 10) * numAlign - 55;
        if (ver >= 7) result -= 36;
    }
    return result;
}

static int nq_getNumDataCodewords(int version, int ecl) {
    return nq_getNumRawDataModules(version) / 8
        - NQ_ECC_CODEWORDS_PER_BLOCK[ecl][version]
        * NQ_NUM_ERROR_CORRECTION_BLOCKS[ecl][version];
}

static const pnqr_u8 NQ_GF_EXP[512] = {
    0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1D, 0x3A, 0x74, 0xE8, 0xCD, 0x87, 0x13, 0x26,
    0x4C, 0x98, 0x2D, 0x5A, 0xB4, 0x75, 0xEA, 0xC9, 0x8F, 0x03, 0x06, 0x0C, 0x18, 0x30, 0x60, 0xC0,
    0x9D, 0x27, 0x4E, 0x9C, 0x25, 0x4A, 0x94, 0x35, 0x6A, 0xD4, 0xB5, 0x77, 0xEE, 0xC1, 0x9F, 0x23,
    0x46, 0x8C, 0x05, 0x0A, 0x14, 0x28, 0x50, 0xA0, 0x5D, 0xBA, 0x69, 0xD2, 0xB9, 0x6F, 0xDE, 0xA1,
    0x5F, 0xBE, 0x61, 0xC2, 0x99, 0x2F, 0x5E, 0xBC, 0x65, 0xCA, 0x89, 0x0F, 0x1E, 0x3C, 0x78, 0xF0,
    0xFD, 0xE7, 0xD3, 0xBB, 0x6B, 0xD6, 0xB1, 0x7F, 0xFE, 0xE1, 0xDF, 0xA3, 0x5B, 0xB6, 0x71, 0xE2,
    0xD9, 0xAF, 0x43, 0x86, 0x11, 0x22, 0x44, 0x88, 0x0D, 0x1A, 0x34, 0x68, 0xD0, 0xBD, 0x67, 0xCE,
    0x81, 0x1F, 0x3E, 0x7C, 0xF8, 0xED, 0xC7, 0x93, 0x3B, 0x76, 0xEC, 0xC5, 0x97, 0x33, 0x66, 0xCC,
    0x85, 0x17, 0x2E, 0x5C, 0xB8, 0x6D, 0xDA, 0xA9, 0x4F, 0x9E, 0x21, 0x42, 0x84, 0x15, 0x2A, 0x54,
    0xA8, 0x4D, 0x9A, 0x29, 0x52, 0xA4, 0x55, 0xAA, 0x49, 0x92, 0x39, 0x72, 0xE4, 0xD5, 0xB7, 0x73,
    0xE6, 0xD1, 0xBF, 0x63, 0xC6, 0x91, 0x3F, 0x7E, 0xFC, 0xE5, 0xD7, 0xB3, 0x7B, 0xF6, 0xF1, 0xFF,
    0xE3, 0xDB, 0xAB, 0x4B, 0x96, 0x31, 0x62, 0xC4, 0x95, 0x37, 0x6E, 0xDC, 0xA5, 0x57, 0xAE, 0x41,
    0x82, 0x19, 0x32, 0x64, 0xC8, 0x8D, 0x07, 0x0E, 0x1C, 0x38, 0x70, 0xE0, 0xDD, 0xA7, 0x53, 0xA6,
    0x51, 0xA2, 0x59, 0xB2, 0x79, 0xF2, 0xF9, 0xEF, 0xC3, 0x9B, 0x2B, 0x56, 0xAC, 0x45, 0x8A, 0x09,
    0x12, 0x24, 0x48, 0x90, 0x3D, 0x7A, 0xF4, 0xF5, 0xF7, 0xF3, 0xFB, 0xEB, 0xCB, 0x8B, 0x0B, 0x16,
    0x2C, 0x58, 0xB0, 0x7D, 0xFA, 0xE9, 0xCF, 0x83, 0x1B, 0x36, 0x6C, 0xD8, 0xAD, 0x47, 0x8E, 0x01,
    0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1D, 0x3A, 0x74, 0xE8, 0xCD, 0x87, 0x13, 0x26, 0x4C,
    0x98, 0x2D, 0x5A, 0xB4, 0x75, 0xEA, 0xC9, 0x8F, 0x03, 0x06, 0x0C, 0x18, 0x30, 0x60, 0xC0, 0x9D,
    0x27, 0x4E, 0x9C, 0x25, 0x4A, 0x94, 0x35, 0x6A, 0xD4, 0xB5, 0x77, 0xEE, 0xC1, 0x9F, 0x23, 0x46,
    0x8C, 0x05, 0x0A, 0x14, 0x28, 0x50, 0xA0, 0x5D, 0xBA, 0x69, 0xD2, 0xB9, 0x6F, 0xDE, 0xA1, 0x5F,
    0xBE, 0x61, 0xC2, 0x99, 0x2F, 0x5E, 0xBC, 0x65, 0xCA, 0x89, 0x0F, 0x1E, 0x3C, 0x78, 0xF0, 0xFD,
    0xE7, 0xD3, 0xBB, 0x6B, 0xD6, 0xB1, 0x7F, 0xFE, 0xE1, 0xDF, 0xA3, 0x5B, 0xB6, 0x71, 0xE2, 0xD9,
    0xAF, 0x43, 0x86, 0x11, 0x22, 0x44, 0x88, 0x0D, 0x1A, 0x34, 0x68, 0xD0, 0xBD, 0x67, 0xCE, 0x81,
    0x1F, 0x3E, 0x7C, 0xF8, 0xED, 0xC7, 0x93, 0x3B, 0x76, 0xEC, 0xC5, 0x97, 0x33, 0x66, 0xCC, 0x85,
    0x17, 0x2E, 0x5C, 0xB8, 0x6D, 0xDA, 0xA9, 0x4F, 0x9E, 0x21, 0x42, 0x84, 0x15, 0x2A, 0x54, 0xA8,
    0x4D, 0x9A, 0x29, 0x52, 0xA4, 0x55, 0xAA, 0x49, 0x92, 0x39, 0x72, 0xE4, 0xD5, 0xB7, 0x73, 0xE6,
    0xD1, 0xBF, 0x63, 0xC6, 0x91, 0x3F, 0x7E, 0xFC, 0xE5, 0xD7, 0xB3, 0x7B, 0xF6, 0xF1, 0xFF, 0xE3,
    0xDB, 0xAB, 0x4B, 0x96, 0x31, 0x62, 0xC4, 0x95, 0x37, 0x6E, 0xDC, 0xA5, 0x57, 0xAE, 0x41, 0x82,
    0x19, 0x32, 0x64, 0xC8, 0x8D, 0x07, 0x0E, 0x1C, 0x38, 0x70, 0xE0, 0xDD, 0xA7, 0x53, 0xA6, 0x51,
    0xA2, 0x59, 0xB2, 0x79, 0xF2, 0xF9, 0xEF, 0xC3, 0x9B, 0x2B, 0x56, 0xAC, 0x45, 0x8A, 0x09, 0x12,
    0x24, 0x48, 0x90, 0x3D, 0x7A, 0xF4, 0xF5, 0xF7, 0xF3, 0xFB, 0xEB, 0xCB, 0x8B, 0x0B, 0x16, 0x2C,
    0x58, 0xB0, 0x7D, 0xFA, 0xE9, 0xCF, 0x83, 0x1B, 0x36, 0x6C, 0xD8, 0xAD, 0x47, 0x8E, 0x01, 0x02
};
static const pnqr_u8 NQ_GF_LOG[256] = {
      0,   0,   1,  25,   2,  50,  26, 198,   3, 223,  51, 238,  27, 104, 199,  75,
      4, 100, 224,  14,  52, 141, 239, 129,  28, 193, 105, 248, 200,   8,  76, 113,
      5, 138, 101,  47, 225,  36,  15,  33,  53, 147, 142, 218, 240,  18, 130,  69,
     29, 181, 194, 125, 106,  39, 249, 185, 201, 154,   9, 120,  77, 228, 114, 166,
      6, 191, 139,  98, 102, 221,  48, 253, 226, 152,  37, 179,  16, 145,  34, 136,
     54, 208, 148, 206, 143, 150, 219, 189, 241, 210,  19,  92, 131,  56,  70,  64,
     30,  66, 182, 163, 195,  72, 126, 110, 107,  58,  40,  84, 250, 133, 186,  61,
    202,  94, 155, 159,  10,  21, 121,  43,  78, 212, 229, 172, 115, 243, 167,  87,
      7, 112, 192, 247, 140, 128,  99,  13, 103,  74, 222, 237,  49, 197, 254,  24,
    227, 165, 153, 119,  38, 184, 180, 124,  17,  68, 146, 217,  35,  32, 137,  46,
     55,  63, 209,  91, 149, 188, 207, 205, 144, 135, 151, 178, 220, 252, 190,  97,
    242,  86, 211, 171,  20,  42,  93, 158, 132,  60,  57,  83,  71, 109,  65, 162,
     31,  45,  67, 216, 183, 123, 164, 118, 196,  23,  73, 236, 127,  12, 111, 246,
    108, 161,  59,  82,  41, 157,  85, 170, 251,  96, 134, 177, 187, 204,  62,  90,
    203,  89,  95, 176, 156, 169, 160,  81,  11, 245,  22, 235, 122, 117,  44, 215,
     79, 174, 213, 233, 230, 231, 173, 232, 116, 214, 244, 234, 168,  80,  88, 175
};
static pnqr_u8 nq_reedSolomonMultiply(pnqr_u8 x, pnqr_u8 y) {
    // GF(2^8) multiplication with primitive polynomial 0x11D via exp/log tables.
    if (x == 0 || y == 0) return 0;
    return NQ_GF_EXP[(int)NQ_GF_LOG[x] + (int)NQ_GF_LOG[y]];
}

static void nq_reedSolomonComputeDivisor(int degree, pnqr_u8 result[]) {
    pnqr_memset(result, 0, (size_t)degree);
    result[degree - 1] = 1;
    pnqr_u8 root = 1;
    for (int i = 0; i < degree; i++) {
        for (int j = 0; j < degree; j++) {
            result[j] = nq_reedSolomonMultiply(result[j], root);
            if (j + 1 < degree) result[j] ^= result[j + 1];
        }
        root = nq_reedSolomonMultiply(root, 0x02);
    }
}

static void nq_reedSolomonComputeRemainder(const pnqr_u8 data[], int dataLen,
        const pnqr_u8 generator[], int degree, pnqr_u8 result[]) {
    pnqr_memset(result, 0, (size_t)degree);
    for (int i = 0; i < dataLen; i++) {
        pnqr_u8 factor = data[i] ^ result[0];
        nq_memmove(&result[0], &result[1], (size_t)(degree - 1));
        result[degree - 1] = 0;
        for (int j = 0; j < degree; j++)
            result[j] ^= nq_reedSolomonMultiply(generator[j], factor);
    }
}

static void nq_addEccAndInterleave(pnqr_u8 data[], int version, int ecl, pnqr_u8 result[]) {
    int numBlocks = NQ_NUM_ERROR_CORRECTION_BLOCKS[ecl][version];
    int blockEccLen = NQ_ECC_CODEWORDS_PER_BLOCK[ecl][version];
    int rawCodewords = nq_getNumRawDataModules(version) / 8;
    int dataLen = nq_getNumDataCodewords(version, ecl);
    int numShortBlocks = numBlocks - rawCodewords % numBlocks;
    int shortBlockDataLen = rawCodewords / numBlocks - blockEccLen;

    pnqr_u8 rsdiv[NQ_REED_SOLOMON_DEGREE_MAX];
    nq_reedSolomonComputeDivisor(blockEccLen, rsdiv);
    const pnqr_u8 *dat = data;
    for (int i = 0; i < numBlocks; i++) {
        int datLen = shortBlockDataLen + (i < numShortBlocks ? 0 : 1);
        pnqr_u8 *ecc = &data[dataLen];
        nq_reedSolomonComputeRemainder(dat, datLen, rsdiv, blockEccLen, ecc);
        for (int j = 0, k = i; j < datLen; j++, k += numBlocks) {
            if (j == shortBlockDataLen) k -= numShortBlocks;
            result[k] = dat[j];
        }
        for (int j = 0, k = dataLen + i; j < blockEccLen; j++, k += numBlocks)
            result[k] = ecc[j];
        dat += datLen;
    }
}

// ---- отрисовка модулей ----
static int nq_getSize(const pnqr_u8 qrcode[]) {
    return qrcode[0];
}

static int nq_getBit(int x, int i) {
    return ((x >> i) & 1) != 0;
}

static int nq_getModuleBounded(const pnqr_u8 qrcode[], int x, int y) {
    int qrsize = qrcode[0];
    int index = y * qrsize + x;
    return nq_getBit(qrcode[(index >> 3) + 1], index & 7);
}

static void nq_setModuleBounded(pnqr_u8 qrcode[], int x, int y, int isDark) {
    int qrsize = qrcode[0];
    int index = y * qrsize + x;
    int bitIndex = index & 7;
    int byteIndex = (index >> 3) + 1;
    if (isDark)
        qrcode[byteIndex] |= (pnqr_u8)(1 << bitIndex);
    else
        qrcode[byteIndex] &= (pnqr_u8)((1 << bitIndex) ^ 0xFF);
}

static void nq_setModuleUnbounded(pnqr_u8 qrcode[], int x, int y, int isDark) {
    int qrsize = qrcode[0];
    if (0 <= x && x < qrsize && 0 <= y && y < qrsize)
        nq_setModuleBounded(qrcode, x, y, isDark);
}

static int nq_getAlignmentPatternPositions(int version, pnqr_u8 result[7]) {
    if (version == 1) return 0;
    int numAlign = version / 7 + 2;
    int step = (version * 8 + numAlign * 3 + 5) / (numAlign * 4 - 4) * 2;
    for (int i = numAlign - 1, pos = version * 4 + 10; i >= 1; i--, pos -= step)
        result[i] = (pnqr_u8)pos;
    result[0] = 6;
    return numAlign;
}

static void nq_fillRectangle(int left, int top, int width, int height, pnqr_u8 qrcode[]) {
    for (int dy = 0; dy < height; dy++) {
        for (int dx = 0; dx < width; dx++)
            nq_setModuleBounded(qrcode, left + dx, top + dy, 1);
    }
}

static void nq_initializeFunctionModules(int version, pnqr_u8 qrcode[]) {
    int qrsize = version * 4 + 17;
    pnqr_memset(qrcode, 0, (size_t)((qrsize * qrsize + 7) / 8 + 1));
    qrcode[0] = (pnqr_u8)qrsize;

    nq_fillRectangle(6, 0, 1, qrsize, qrcode);
    nq_fillRectangle(0, 6, qrsize, 1, qrcode);
    nq_fillRectangle(0, 0, 9, 9, qrcode);
    nq_fillRectangle(qrsize - 8, 0, 8, 9, qrcode);
    nq_fillRectangle(0, qrsize - 8, 9, 8, qrcode);

    pnqr_u8 alignPatPos[7];
    int numAlign = nq_getAlignmentPatternPositions(version, alignPatPos);
    for (int i = 0; i < numAlign; i++) {
        for (int j = 0; j < numAlign; j++) {
            if (!((i == 0 && j == 0) || (i == 0 && j == numAlign - 1) || (i == numAlign - 1 && j == 0)))
                nq_fillRectangle(alignPatPos[i] - 2, alignPatPos[j] - 2, 5, 5, qrcode);
        }
    }

    if (version >= 7) {
        nq_fillRectangle(qrsize - 11, 0, 3, 6, qrcode);
        nq_fillRectangle(0, qrsize - 11, 6, 3, qrcode);
    }
}

static void nq_drawLightFunctionModules(pnqr_u8 qrcode[], int version) {
    int qrsize = nq_getSize(qrcode);
    for (int i = 7; i < qrsize - 7; i += 2) {
        nq_setModuleBounded(qrcode, 6, i, 0);
        nq_setModuleBounded(qrcode, i, 6, 0);
    }

    for (int dy = -4; dy <= 4; dy++) {
        for (int dx = -4; dx <= 4; dx++) {
            int dist = nq_abs(dx);
            if (nq_abs(dy) > dist) dist = nq_abs(dy);
            if (dist == 2 || dist == 4) {
                nq_setModuleUnbounded(qrcode, 3 + dx, 3 + dy, 0);
                nq_setModuleUnbounded(qrcode, qrsize - 4 + dx, 3 + dy, 0);
                nq_setModuleUnbounded(qrcode, 3 + dx, qrsize - 4 + dy, 0);
            }
        }
    }

    pnqr_u8 alignPatPos[7];
    int numAlign = nq_getAlignmentPatternPositions(version, alignPatPos);
    for (int i = 0; i < numAlign; i++) {
        for (int j = 0; j < numAlign; j++) {
            if ((i == 0 && j == 0) || (i == 0 && j == numAlign - 1) || (i == numAlign - 1 && j == 0))
                continue;
            for (int dy = -1; dy <= 1; dy++) {
                for (int dx = -1; dx <= 1; dx++)
                    nq_setModuleBounded(qrcode, alignPatPos[i] + dx, alignPatPos[j] + dy, dx == 0 && dy == 0);
            }
        }
    }

    if (version >= 7) {
        int rem = version;
        for (int i = 0; i < 12; i++)
            rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
        long bits = (long)version << 12 | rem;
        for (int i = 0; i < 6; i++) {
            for (int j = 0; j < 3; j++) {
                int k = qrsize - 11 + j;
                nq_setModuleBounded(qrcode, k, i, (bits & 1) != 0);
                nq_setModuleBounded(qrcode, i, k, (bits & 1) != 0);
                bits >>= 1;
            }
        }
    }
}

static void nq_drawFormatBits(int ecl, int mask, pnqr_u8 qrcode[]) {
    static const int table[] = {1, 0, 3, 2};
    int data = table[ecl] << 3 | mask;
    int rem = data;
    for (int i = 0; i < 10; i++)
        rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    int bits = (data << 10 | rem) ^ 0x5412;

    for (int i = 0; i <= 5; i++)
        nq_setModuleBounded(qrcode, 8, i, nq_getBit(bits, i));
    nq_setModuleBounded(qrcode, 8, 7, nq_getBit(bits, 6));
    nq_setModuleBounded(qrcode, 8, 8, nq_getBit(bits, 7));
    nq_setModuleBounded(qrcode, 7, 8, nq_getBit(bits, 8));
    for (int i = 9; i < 15; i++)
        nq_setModuleBounded(qrcode, 14 - i, 8, nq_getBit(bits, i));

    int qrsize = nq_getSize(qrcode);
    for (int i = 0; i < 8; i++)
        nq_setModuleBounded(qrcode, qrsize - 1 - i, 8, nq_getBit(bits, i));
    for (int i = 8; i < 15; i++)
        nq_setModuleBounded(qrcode, 8, qrsize - 15 + i, nq_getBit(bits, i));
    nq_setModuleBounded(qrcode, 8, qrsize - 8, 1);
}

static void nq_drawCodewords(const pnqr_u8 data[], int dataLen, pnqr_u8 qrcode[]) {
    int qrsize = nq_getSize(qrcode);
    int i = 0;
    for (int right = qrsize - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int vert = 0; vert < qrsize; vert++) {
            for (int j = 0; j < 2; j++) {
                int x = right - j;
                int upward = ((right + 1) & 2) == 0;
                int y = upward ? qrsize - 1 - vert : vert;
                if (!nq_getModuleBounded(qrcode, x, y) && i < dataLen * 8) {
                    int dark = nq_getBit(data[i >> 3], 7 - (i & 7));
                    nq_setModuleBounded(qrcode, x, y, dark);
                    i++;
                }
            }
        }
    }
}

static void nq_applyMask(const pnqr_u8 functionModules[], pnqr_u8 qrcode[], int mask) {
    int qrsize = nq_getSize(qrcode);
    for (int y = 0; y < qrsize; y++) {
        for (int x = 0; x < qrsize; x++) {
            if (nq_getModuleBounded(functionModules, x, y)) continue;
            int invert;
            switch (mask) {
                case 0:  invert = (x + y) % 2 == 0;                    break;
                case 1:  invert = y % 2 == 0;                          break;
                case 2:  invert = x % 3 == 0;                          break;
                case 3:  invert = (x + y) % 3 == 0;                    break;
                case 4:  invert = (x / 3 + y / 2) % 2 == 0;            break;
                case 5:  invert = x * y % 2 + x * y % 3 == 0;          break;
                case 6:  invert = (x * y % 2 + x * y % 3) % 2 == 0;    break;
                case 7:  invert = ((x + y) % 2 + x * y % 3) % 2 == 0;  break;
                default: return;
            }
            int val = nq_getModuleBounded(qrcode, x, y);
            nq_setModuleBounded(qrcode, x, y, val ^ invert);
        }
    }
}

static int nq_finderPenaltyCountPatterns(const int runHistory[7]) {
    int n = runHistory[1];
    int core = n > 0 && runHistory[2] == n && runHistory[3] == n * 3 &&
               runHistory[4] == n && runHistory[5] == n;
    return (core && runHistory[0] >= n * 4 && runHistory[6] >= n ? 1 : 0)
         + (core && runHistory[6] >= n * 4 && runHistory[0] >= n ? 1 : 0);
}

static void nq_finderPenaltyAddHistory(int currentRunLength, int runHistory[7], int qrsize) {
    if (runHistory[0] == 0)
        currentRunLength += qrsize;
    nq_memmove(&runHistory[1], &runHistory[0], 6 * sizeof(runHistory[0]));
    runHistory[0] = currentRunLength;
}

static int nq_finderPenaltyTerminateAndCount(int currentRunColor, int currentRunLength,
        int runHistory[7], int qrsize) {
    if (currentRunColor) {
        nq_finderPenaltyAddHistory(currentRunLength, runHistory, qrsize);
        currentRunLength = 0;
    }
    currentRunLength += qrsize;
    nq_finderPenaltyAddHistory(currentRunLength, runHistory, qrsize);
    return nq_finderPenaltyCountPatterns(runHistory);
}

// ---- Быстрый скоринг масок для QR до 32 модулей (версии 1..3) ----
// Маски периодичны по x и y с периодом 6; бит x = инверсия модуля (x, y).
static const pnqr_u32 NQ_MASK32[8][12] = {
    {
        0x55555555u, 0xAAAAAAAAu, 0x55555555u, 0xAAAAAAAAu,
        0x55555555u, 0xAAAAAAAAu, 0x55555555u, 0xAAAAAAAAu,
        0x55555555u, 0xAAAAAAAAu, 0x55555555u, 0xAAAAAAAAu
    },
    {
        0xFFFFFFFFu, 0x00000000u, 0xFFFFFFFFu, 0x00000000u,
        0xFFFFFFFFu, 0x00000000u, 0xFFFFFFFFu, 0x00000000u,
        0xFFFFFFFFu, 0x00000000u, 0xFFFFFFFFu, 0x00000000u
    },
    {
        0x49249249u, 0x49249249u, 0x49249249u, 0x49249249u,
        0x49249249u, 0x49249249u, 0x49249249u, 0x49249249u,
        0x49249249u, 0x49249249u, 0x49249249u, 0x49249249u
    },
    {
        0x49249249u, 0x24924924u, 0x92492492u, 0x49249249u,
        0x24924924u, 0x92492492u, 0x49249249u, 0x24924924u,
        0x92492492u, 0x49249249u, 0x24924924u, 0x92492492u
    },
    {
        0xC71C71C7u, 0xC71C71C7u, 0x38E38E38u, 0x38E38E38u,
        0xC71C71C7u, 0xC71C71C7u, 0x38E38E38u, 0x38E38E38u,
        0xC71C71C7u, 0xC71C71C7u, 0x38E38E38u, 0x38E38E38u
    },
    {
        0xFFFFFFFFu, 0x41041041u, 0x49249249u, 0x55555555u,
        0x49249249u, 0x41041041u, 0xFFFFFFFFu, 0x41041041u,
        0x49249249u, 0x55555555u, 0x49249249u, 0x41041041u
    },
    {
        0xFFFFFFFFu, 0xC71C71C7u, 0xDB6DB6DBu, 0x55555555u,
        0x6DB6DB6Du, 0x71C71C71u, 0xFFFFFFFFu, 0xC71C71C7u,
        0xDB6DB6DBu, 0x55555555u, 0x6DB6DB6Du, 0x71C71C71u
    },
    {
        0x55555555u, 0x38E38E38u, 0x71C71C71u, 0xAAAAAAAAu,
        0xC71C71C7u, 0x8E38E38Eu, 0x55555555u, 0x38E38E38u,
        0x71C71C71u, 0xAAAAAAAAu, 0xC71C71C7u, 0x8E38E38Eu
    }
};

static const pnqr_u64 NQ_MASK64[8][12] = {
    {
        0x5555555555555555ULL, 0xAAAAAAAAAAAAAAAAULL, 0x5555555555555555ULL, 0xAAAAAAAAAAAAAAAAULL,
        0x5555555555555555ULL, 0xAAAAAAAAAAAAAAAAULL, 0x5555555555555555ULL, 0xAAAAAAAAAAAAAAAAULL,
        0x5555555555555555ULL, 0xAAAAAAAAAAAAAAAAULL, 0x5555555555555555ULL, 0xAAAAAAAAAAAAAAAAULL
    },
    {
        0xFFFFFFFFFFFFFFFFULL, 0x0000000000000000ULL, 0xFFFFFFFFFFFFFFFFULL, 0x0000000000000000ULL,
        0xFFFFFFFFFFFFFFFFULL, 0x0000000000000000ULL, 0xFFFFFFFFFFFFFFFFULL, 0x0000000000000000ULL,
        0xFFFFFFFFFFFFFFFFULL, 0x0000000000000000ULL, 0xFFFFFFFFFFFFFFFFULL, 0x0000000000000000ULL
    },
    {
        0x9249249249249249ULL, 0x9249249249249249ULL, 0x9249249249249249ULL, 0x9249249249249249ULL,
        0x9249249249249249ULL, 0x9249249249249249ULL, 0x9249249249249249ULL, 0x9249249249249249ULL,
        0x9249249249249249ULL, 0x9249249249249249ULL, 0x9249249249249249ULL, 0x9249249249249249ULL
    },
    {
        0x9249249249249249ULL, 0x4924924924924924ULL, 0x2492492492492492ULL, 0x9249249249249249ULL,
        0x4924924924924924ULL, 0x2492492492492492ULL, 0x9249249249249249ULL, 0x4924924924924924ULL,
        0x2492492492492492ULL, 0x9249249249249249ULL, 0x4924924924924924ULL, 0x2492492492492492ULL
    },
    {
        0x71C71C71C71C71C7ULL, 0x71C71C71C71C71C7ULL, 0x8E38E38E38E38E38ULL, 0x8E38E38E38E38E38ULL,
        0x71C71C71C71C71C7ULL, 0x71C71C71C71C71C7ULL, 0x8E38E38E38E38E38ULL, 0x8E38E38E38E38E38ULL,
        0x71C71C71C71C71C7ULL, 0x71C71C71C71C71C7ULL, 0x8E38E38E38E38E38ULL, 0x8E38E38E38E38E38ULL
    },
    {
        0xFFFFFFFFFFFFFFFFULL, 0x1041041041041041ULL, 0x9249249249249249ULL, 0x5555555555555555ULL,
        0x9249249249249249ULL, 0x1041041041041041ULL, 0xFFFFFFFFFFFFFFFFULL, 0x1041041041041041ULL,
        0x9249249249249249ULL, 0x5555555555555555ULL, 0x9249249249249249ULL, 0x1041041041041041ULL
    },
    {
        0xFFFFFFFFFFFFFFFFULL, 0x71C71C71C71C71C7ULL, 0xB6DB6DB6DB6DB6DBULL, 0x5555555555555555ULL,
        0xDB6DB6DB6DB6DB6DULL, 0x1C71C71C71C71C71ULL, 0xFFFFFFFFFFFFFFFFULL, 0x71C71C71C71C71C7ULL,
        0xB6DB6DB6DB6DB6DBULL, 0x5555555555555555ULL, 0xDB6DB6DB6DB6DB6DULL, 0x1C71C71C71C71C71ULL
    },
    {
        0x5555555555555555ULL, 0x8E38E38E38E38E38ULL, 0x1C71C71C71C71C71ULL, 0xAAAAAAAAAAAAAAAAULL,
        0x71C71C71C71C71C7ULL, 0xE38E38E38E38E38EULL, 0x5555555555555555ULL, 0x8E38E38E38E38E38ULL,
        0x1C71C71C71C71C71ULL, 0xAAAAAAAAAAAAAAAAULL, 0x71C71C71C71C71C7ULL, 0xE38E38E38E38E38EULL
    }
};

static int nq_popcount32(pnqr_u32 x) {
    x = x - ((x >> 1) & 0x55555555u);
    x = (x & 0x33333333u) + ((x >> 2) & 0x33333333u);
    x = (x + (x >> 4)) & 0x0F0F0F0Fu;
    return (int)((x * 0x01010101u) >> 24);
}

// N3 (1:1:3:1:1 с 4 светлыми модулями по краям) через массив длин серий.
// Точное совпадение с исходным run-history алгоритмом Nayuki, но без
// сдвига истории на каждом переходе.
static int nq_lineN3Bits(pnqr_u32 bits, int size, pnqr_u32 valid) {
    int runs[72];
    int nr = 0, p = 0, color = 0;
    pnqr_u32 changes = (bits ^ (bits << 1)) & valid;
    while (changes != 0) {
        int x = __builtin_ctz(changes);
        changes &= changes - 1;
        runs[nr++] = x - p;
        color ^= 1;
        p = x;
    }
    runs[nr++] = size - p;
    if (color == 1) runs[nr++] = 0;   // виртуальная светлая серия в конце
    if (nr < 7) return 0;             // нужно минимум 7 серий: L D L D L D L
    runs[0] += size;                   // виртуальное светлое поле слева
    runs[nr - 1] += size;              // и справа
    int res = 0;
    for (int k = 1; k + 5 < nr; k += 2) {
        int n = runs[k];
        if (runs[k + 1] == n && runs[k + 2] == n * 3 &&
            runs[k + 3] == n && runs[k + 4] == n) {
            int left = runs[k - 1], right = runs[k + 5];
            res += (right >= n * 4 && left >= n) + (left >= n * 4 && right >= n);
        }
    }
    return res;
}

static int nq_lineN1Bits(pnqr_u32 r, int size, pnqr_u32 valid) {
    pnqr_u32 nr = (~r) & valid;
    pnqr_u32 win = (size >= 5) ? ((1u << (size - 4)) - 1u) : 0u;
    pnqr_u32 s1 = (r & (r >> 1) & (r >> 2) & (r >> 3) & (r >> 4)) & win;
    pnqr_u32 s0 = (nr & (nr >> 1) & (nr >> 2) & (nr >> 3) & (nr >> 4)) & win;
    pnqr_u32 st1 = s1 & ~(r << 1);
    pnqr_u32 st0 = s0 & ~(nr << 1);
    return nq_popcount32(s1) + nq_popcount32(s0)
         + 2 * (nq_popcount32(st1) + nq_popcount32(st0));
}

// Транспонирование битовой матрицы 32x32: a'[x] bit y == a[y] bit x.
static void nq_transpose32(pnqr_u32 a[32]) {
    pnqr_u32 m = 0x0000FFFFu;
    for (int j = 16; j != 0; ) {
        for (int k = 0; k < 32; k = (k + j + 1) & ~j) {
            pnqr_u32 t = ((a[k] >> j) ^ a[k + j]) & m;
            a[k] ^= t << j;
            a[k + j] ^= t;
        }
        j >>= 1;
        if (j) m ^= m << j;
    }
}

static long nq_penaltyRows32(const pnqr_u32 rows[32], int size) {
    pnqr_u32 valid = (size == 32) ? 0xFFFFFFFFu : ((1u << size) - 1u);
    long result = 0;
    for (int y = 0; y < size; y++) {
        result += nq_lineN1Bits(rows[y], size, valid);
        result += nq_lineN3Bits(rows[y], size, valid) * NQ_PENALTY_N3;
    }
    for (int y = 0; y < size - 1; y++) {
        pnqr_u32 a = rows[y], b = rows[y + 1];
        pnqr_u32 v1 = a & b;
        pnqr_u32 v0 = (~a & ~b) & valid;
        pnqr_u32 blk1 = v1 & (v1 >> 1);
        pnqr_u32 blk0 = v0 & (v0 >> 1);
        result += (long)(nq_popcount32(blk1) + nq_popcount32(blk0)) * NQ_PENALTY_N2;
    }
    int dark = 0;
    for (int y = 0; y < size; y++) dark += nq_popcount32(rows[y]);

    pnqr_u32 cols[32];
    for (int i = 0; i < 32; i++) cols[i] = 0;
    for (int y = 0; y < size; y++) cols[y] = rows[y];
    nq_transpose32(cols);
    for (int x = 0; x < size; x++) {
        result += nq_lineN1Bits(cols[x], size, valid);
        result += nq_lineN3Bits(cols[x], size, valid) * NQ_PENALTY_N3;
    }

    int total = size * size;
    int diff = dark * 20 - total * 10;
    if (diff < 0) diff = -diff;
    int k = (diff + total - 1) / total - 1;
    result += (long)k * NQ_PENALTY_N4;
    return result;
}

// ---- Быстрый 64-битный скоринг масок для QR v4..v10 (размеры 33..57) ----
static int nq_popcount64(pnqr_u64 x) {
    x = x - ((x >> 1) & 0x5555555555555555ULL);
    x = (x & 0x3333333333333333ULL) + ((x >> 2) & 0x3333333333333333ULL);
    x = (x + (x >> 4)) & 0x0F0F0F0F0F0F0F0FULL;
    return (int)((x * 0x0101010101010101ULL) >> 56);
}

static int nq_lineN3Bits64(pnqr_u64 bits, int size, pnqr_u64 valid) {
    int runs[80];
    int nr = 0, p = 0, color = 0;
    pnqr_u64 changes = (bits ^ (bits << 1)) & valid;
    while (changes != 0) {
        int x = __builtin_ctzll(changes);
        changes &= changes - 1;
        runs[nr++] = x - p;
        color ^= 1;
        p = x;
    }
    runs[nr++] = size - p;
    if (color == 1) runs[nr++] = 0;
    if (nr < 7) return 0;
    runs[0] += size;
    runs[nr - 1] += size;
    int res = 0;
    for (int k = 1; k + 5 < nr; k += 2) {
        int n = runs[k];
        if (runs[k + 1] == n && runs[k + 2] == n * 3 &&
            runs[k + 3] == n && runs[k + 4] == n) {
            int left = runs[k - 1], right = runs[k + 5];
            res += (right >= n * 4 && left >= n) + (left >= n * 4 && right >= n);
        }
    }
    return res;
}

static int nq_lineN1Bits64(pnqr_u64 r, int size, pnqr_u64 valid) {
    pnqr_u64 nr = (~r) & valid;
    pnqr_u64 win = (size >= 5) ? ((1ULL << (size - 4)) - 1ULL) : 0ULL;
    pnqr_u64 s1 = (r & (r >> 1) & (r >> 2) & (r >> 3) & (r >> 4)) & win;
    pnqr_u64 s0 = (nr & (nr >> 1) & (nr >> 2) & (nr >> 3) & (nr >> 4)) & win;
    pnqr_u64 st1 = s1 & ~(r << 1);
    pnqr_u64 st0 = s0 & ~(nr << 1);
    return nq_popcount64(s1) + nq_popcount64(s0)
         + 2 * (nq_popcount64(st1) + nq_popcount64(st0));
}

static void nq_transpose64(pnqr_u64 a[64]) {
    pnqr_u64 m = 0x00000000FFFFFFFFULL;
    for (int j = 32; j != 0; ) {
        for (int k = 0; k < 64; k = (k + j + 1) & ~j) {
            pnqr_u64 t = ((a[k] >> j) ^ a[k + j]) & m;
            a[k] ^= t << j;
            a[k + j] ^= t;
        }
        j >>= 1;
        if (j) m ^= m << j;
    }
}

static long nq_penaltyRows64(const pnqr_u64 rows[64], int size) {
    pnqr_u64 valid = (size == 64) ? ~0ULL : ((1ULL << size) - 1ULL);
    long result = 0;
    for (int y = 0; y < size; y++) {
        result += nq_lineN1Bits64(rows[y], size, valid);
        result += nq_lineN3Bits64(rows[y], size, valid) * NQ_PENALTY_N3;
    }
    for (int y = 0; y < size - 1; y++) {
        pnqr_u64 a = rows[y], b = rows[y + 1];
        pnqr_u64 v1 = a & b;
        pnqr_u64 v0 = (~a & ~b) & valid;
        pnqr_u64 blk1 = v1 & (v1 >> 1);
        pnqr_u64 blk0 = v0 & (v0 >> 1);
        result += (long)(nq_popcount64(blk1) + nq_popcount64(blk0)) * NQ_PENALTY_N2;
    }
    int dark = 0;
    for (int y = 0; y < size; y++) dark += nq_popcount64(rows[y]);

    pnqr_u64 cols[64];
    for (int i = 0; i < 64; i++) cols[i] = 0;
    for (int y = 0; y < size; y++) cols[y] = rows[y];
    nq_transpose64(cols);
    for (int x = 0; x < size; x++) {
        result += nq_lineN1Bits64(cols[x], size, valid);
        result += nq_lineN3Bits64(cols[x], size, valid) * NQ_PENALTY_N3;
    }

    int total = size * size;
    int diff = dark * 20 - total * 10;
    if (diff < 0) diff = -diff;
    int k = (diff + total - 1) / total - 1;
    result += (long)k * NQ_PENALTY_N4;
    return result;
}

static pnqr_u64 nq_readRowBits64(const pnqr_u8 buf[], int bitPos, int size) {
    int byteIdx = bitPos >> 3;
    int off = bitPos & 7;
    int nbytes = (off + size + 7) >> 3;   // для size<=57 максимум 8 байт
    pnqr_u64 v = 0;
    for (int k = 0; k < nbytes; k++)
        v |= (pnqr_u64)buf[1 + byteIdx + k] << (8 * k);
    pnqr_u64 mask = (size == 64) ? ~0ULL : ((1ULL << size) - 1ULL);
    return (v >> off) & mask;
}

static void nq_rowsDrawFormatBits64(pnqr_u64 rows[64], int qrsize, int ecl, int mask) {
    static const int table[] = {1, 0, 3, 2};
    int data = table[ecl] << 3 | mask;
    int rem = data;
    for (int i = 0; i < 10; i++)
        rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    int bits = (data << 10 | rem) ^ 0x5412;
#define NQ_RSET64(xx, yy, bb) do { \
        if (bb) rows[yy] |= (pnqr_u64)(1ULL << (xx)); \
        else    rows[yy] &= ~(pnqr_u64)(1ULL << (xx)); \
    } while (0)
    for (int i = 0; i <= 5; i++) NQ_RSET64(8, i, (bits >> i) & 1);
    NQ_RSET64(8, 7, (bits >> 6) & 1);
    NQ_RSET64(8, 8, (bits >> 7) & 1);
    NQ_RSET64(7, 8, (bits >> 8) & 1);
    for (int i = 9; i < 15; i++) NQ_RSET64(14 - i, 8, (bits >> i) & 1);
    for (int i = 0; i < 8; i++) NQ_RSET64(qrsize - 1 - i, 8, (bits >> i) & 1);
    for (int i = 8; i < 15; i++) NQ_RSET64(8, qrsize - 15 + i, (bits >> i) & 1);
    NQ_RSET64(8, qrsize - 8, 1);
#undef NQ_RSET64
}

static void nq_writeRows64(pnqr_u8 qrcode[], const pnqr_u64 rows[64], int size) {
    pnqr_u64 valid = (size == 64) ? ~0ULL : ((1ULL << size) - 1ULL);
    pnqr_u64 acc = 0;
    int accBits = 0, out = 1;
    for (int y = 0; y < size; y++) {
        acc |= (rows[y] & valid) << accBits;
        accBits += size;
        while (accBits >= 8) {
            qrcode[out++] = (pnqr_u8)(acc & 0xFF);
            acc >>= 8;
            accBits -= 8;
        }
    }
    if (accBits > 0) qrcode[out] = (pnqr_u8)(acc & 0xFF);
}

static pnqr_u32 nq_readRowBits32(const pnqr_u8 buf[], int bitPos, int size) {
    int byteIdx = bitPos >> 3;
    int off = bitPos & 7;
    int nbytes = (off + size + 7) >> 3;
    pnqr_u64 v = 0;
    for (int k = 0; k < nbytes; k++)
        v |= (pnqr_u64)buf[1 + byteIdx + k] << (8 * k);
    pnqr_u32 mask = (size == 32) ? 0xFFFFFFFFu : ((1u << size) - 1u);
    return (pnqr_u32)((v >> off) & mask);
}

static void nq_rowsDrawFormatBits(pnqr_u32 rows[32], int qrsize, int ecl, int mask) {
    static const int table[] = {1, 0, 3, 2};
    int data = table[ecl] << 3 | mask;
    int rem = data;
    for (int i = 0; i < 10; i++)
        rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    int bits = (data << 10 | rem) ^ 0x5412;
#define NQ_RSET(xx, yy, bb) do {         if (bb) rows[yy] |= (pnqr_u32)(1u << (xx));         else    rows[yy] &= ~(pnqr_u32)(1u << (xx));     } while (0)
    for (int i = 0; i <= 5; i++) NQ_RSET(8, i, (bits >> i) & 1);
    NQ_RSET(8, 7, (bits >> 6) & 1);
    NQ_RSET(8, 8, (bits >> 7) & 1);
    NQ_RSET(7, 8, (bits >> 8) & 1);
    for (int i = 9; i < 15; i++) NQ_RSET(14 - i, 8, (bits >> i) & 1);
    for (int i = 0; i < 8; i++) NQ_RSET(qrsize - 1 - i, 8, (bits >> i) & 1);
    for (int i = 8; i < 15; i++) NQ_RSET(8, qrsize - 15 + i, (bits >> i) & 1);
    NQ_RSET(8, qrsize - 8, 1);
#undef NQ_RSET
}

static void nq_writeRows32(pnqr_u8 qrcode[], const pnqr_u32 rows[32], int size) {
    pnqr_u32 valid = (size == 32) ? 0xFFFFFFFFu : ((1u << size) - 1u);
    pnqr_u64 acc = 0;
    int accBits = 0, out = 1;
    for (int y = 0; y < size; y++) {
        acc |= (pnqr_u64)(rows[y] & valid) << accBits;
        accBits += size;
        while (accBits >= 8) {
            qrcode[out++] = (pnqr_u8)(acc & 0xFF);
            acc >>= 8;
            accBits -= 8;
        }
    }
    if (accBits > 0) qrcode[out] = (pnqr_u8)(acc & 0xFF);
}

static long nq_getPenaltyScore(const pnqr_u8 qrcode[]) {
    int qrsize = nq_getSize(qrcode);
    long result = 0;

    for (int y = 0; y < qrsize; y++) {
        int runColor = 0;
        int runX = 0;
        int runHistory[7] = {0};
        for (int x = 0; x < qrsize; x++) {
            if (nq_getModuleBounded(qrcode, x, y) == runColor) {
                runX++;
                if (runX == 5) result += NQ_PENALTY_N1;
                else if (runX > 5) result++;
            } else {
                nq_finderPenaltyAddHistory(runX, runHistory, qrsize);
                if (!runColor)
                    result += nq_finderPenaltyCountPatterns(runHistory) * NQ_PENALTY_N3;
                runColor = nq_getModuleBounded(qrcode, x, y);
                runX = 1;
            }
        }
        result += nq_finderPenaltyTerminateAndCount(runColor, runX, runHistory, qrsize) * NQ_PENALTY_N3;
    }
    for (int x = 0; x < qrsize; x++) {
        int runColor = 0;
        int runY = 0;
        int runHistory[7] = {0};
        for (int y = 0; y < qrsize; y++) {
            if (nq_getModuleBounded(qrcode, x, y) == runColor) {
                runY++;
                if (runY == 5) result += NQ_PENALTY_N1;
                else if (runY > 5) result++;
            } else {
                nq_finderPenaltyAddHistory(runY, runHistory, qrsize);
                if (!runColor)
                    result += nq_finderPenaltyCountPatterns(runHistory) * NQ_PENALTY_N3;
                runColor = nq_getModuleBounded(qrcode, x, y);
                runY = 1;
            }
        }
        result += nq_finderPenaltyTerminateAndCount(runColor, runY, runHistory, qrsize) * NQ_PENALTY_N3;
    }

    for (int y = 0; y < qrsize - 1; y++) {
        for (int x = 0; x < qrsize - 1; x++) {
            int color = nq_getModuleBounded(qrcode, x, y);
            if (color == nq_getModuleBounded(qrcode, x + 1, y) &&
                color == nq_getModuleBounded(qrcode, x, y + 1) &&
                color == nq_getModuleBounded(qrcode, x + 1, y + 1))
                result += NQ_PENALTY_N2;
        }
    }

    int dark = 0;
    for (int y = 0; y < qrsize; y++) {
        for (int x = 0; x < qrsize; x++) {
            if (nq_getModuleBounded(qrcode, x, y)) dark++;
        }
    }
    int total = qrsize * qrsize;
    int k = (int)((nq_labs(dark * 20L - total * 10L) + total - 1) / total) - 1;
    result += k * NQ_PENALTY_N4;
    return result;
}

// ---- сегменты ----
static int nq_calcSegmentBitLength(int mode, size_t numChars) {
    if (numChars > (size_t)NQ_INT16_MAX) return NQ_LENGTH_OVERFLOW;
    long result = (long)numChars;
    if (mode == NQ_MODE_NUMERIC)
        result = (result * 10 + 2) / 3;
    else if (mode == NQ_MODE_ALPHANUMERIC)
        result = (result * 11 + 1) / 2;
    else if (mode == NQ_MODE_BYTE)
        result *= 8;
    else if (mode == NQ_MODE_KANJI)
        result *= 13;
    else if (mode == NQ_MODE_ECI && numChars == 0)
        result = 3 * 8;
    else
        return NQ_LENGTH_OVERFLOW;
    if (result > NQ_INT16_MAX) return NQ_LENGTH_OVERFLOW;
    return (int)result;
}

static size_t nq_calcSegmentBufferSize(int mode, size_t numChars) {
    int temp = nq_calcSegmentBitLength(mode, numChars);
    if (temp == NQ_LENGTH_OVERFLOW) return NQ_SIZE_MAX;
    return ((size_t)temp + 7) / 8;
}

static int nq_numCharCountBits(int mode, int version) {
    int i = (version + 7) / 17;
    switch (mode) {
        case NQ_MODE_NUMERIC: {
            static const int temp[] = {10, 12, 14};
            return temp[i];
        }
        case NQ_MODE_ALPHANUMERIC: {
            static const int temp[] = {9, 11, 13};
            return temp[i];
        }
        case NQ_MODE_BYTE: {
            static const int temp[] = {8, 16, 16};
            return temp[i];
        }
        case NQ_MODE_KANJI: {
            static const int temp[] = {8, 10, 12};
            return temp[i];
        }
        case NQ_MODE_ECI:
            return 0;
        default:
            return -1;
    }
}

static int nq_getTotalBits(const NayukiQrSegment segs[], size_t len, int version) {
    long result = 0;
    for (size_t i = 0; i < len; i++) {
        int numChars = segs[i].numChars;
        int bitLength = segs[i].bitLength;
        int ccbits = nq_numCharCountBits(segs[i].mode, version);
        if (ccbits < 0 || numChars >= (1L << ccbits))
            return NQ_LENGTH_OVERFLOW;
        result += 4L + ccbits + bitLength;
        if (result > NQ_INT16_MAX)
            return NQ_LENGTH_OVERFLOW;
    }
    return (int)result;
}

static NayukiQrSegment nq_makeNumeric(const char *digits, pnqr_u8 buf[]) {
    NayukiQrSegment result;
    size_t len = pnqr_strlen(digits);
    result.mode = NQ_MODE_NUMERIC;
    int bitLen = nq_calcSegmentBitLength(result.mode, len);
    result.numChars = (int)len;
    if (bitLen > 0)
        pnqr_memset(buf, 0, ((size_t)bitLen + 7) / 8);
    result.bitLength = 0;

    unsigned int accumData = 0;
    int accumCount = 0;
    for (; *digits != 0; digits++) {
        char c = *digits;
        accumData = accumData * 10 + (unsigned int)(c - '0');
        accumCount++;
        if (accumCount == 3) {
            nq_appendBitsToBuffer(accumData, 10, buf, &result.bitLength);
            accumData = 0;
            accumCount = 0;
        }
    }
    if (accumCount > 0)
        nq_appendBitsToBuffer(accumData, accumCount * 3 + 1, buf, &result.bitLength);
    result.data = buf;
    return result;
}

static NayukiQrSegment nq_makeAlphanumeric(const char *text, pnqr_u8 buf[]) {
    NayukiQrSegment result;
    size_t len = pnqr_strlen(text);
    result.mode = NQ_MODE_ALPHANUMERIC;
    int bitLen = nq_calcSegmentBitLength(result.mode, len);
    result.numChars = (int)len;
    if (bitLen > 0)
        pnqr_memset(buf, 0, ((size_t)bitLen + 7) / 8);
    result.bitLength = 0;

    unsigned int accumData = 0;
    int accumCount = 0;
    for (; *text != 0; text++) {
        int idx = nq_alnumIndex(*text);
        if (idx < 0) idx = 0;
        accumData = accumData * 45 + (unsigned int)idx;
        accumCount++;
        if (accumCount == 2) {
            nq_appendBitsToBuffer(accumData, 11, buf, &result.bitLength);
            accumData = 0;
            accumCount = 0;
        }
    }
    if (accumCount > 0)
        nq_appendBitsToBuffer(accumData, 6, buf, &result.bitLength);
    result.data = buf;
    return result;
}

static int nq_encodeSegmentsAdvanced(const NayukiQrSegment segs[], size_t len, int ecl,
        int minVersion, int maxVersion, int mask, int boostEcl,
        pnqr_u8 tempBuffer[], pnqr_u8 qrcode[], int *outMask) {
    if (minVersion < NQ_VERSION_MIN || maxVersion > NQ_VERSION_MAX ||
        minVersion > maxVersion || (ecl < 0 || ecl > 3) ||
        mask < -1 || mask > 7) {
        qrcode[0] = 0;
        if (outMask) *outMask = 0;
        return 0;
    }

    int version, dataUsedBits;
    for (version = minVersion; ; version++) {
        int dataCapacityBits = nq_getNumDataCodewords(version, ecl) * 8;
        dataUsedBits = nq_getTotalBits(segs, len, version);
        if (dataUsedBits != NQ_LENGTH_OVERFLOW && dataUsedBits <= dataCapacityBits)
            break;
        if (version >= maxVersion) {
            qrcode[0] = 0;
            if (outMask) *outMask = 0;
            return 0;
        }
    }

    for (int i = NQ_ECC_MEDIUM; i <= NQ_ECC_HIGH; i++) {
        if (boostEcl && dataUsedBits <= nq_getNumDataCodewords(version, i) * 8)
            ecl = i;
    }

    pnqr_memset(qrcode, 0, (size_t)NQ_BUFFER_LEN_FOR_VERSION(version));
    int bitLen = 0;
    for (size_t i = 0; i < len; i++) {
        const NayukiQrSegment *seg = &segs[i];
        nq_appendBitsToBuffer((unsigned int)seg->mode, 4, qrcode, &bitLen);
        nq_appendBitsToBuffer((unsigned int)seg->numChars, nq_numCharCountBits(seg->mode, version), qrcode, &bitLen);
        for (int j = 0; j < seg->bitLength; j++) {
            int bit = (seg->data[j >> 3] >> (7 - (j & 7))) & 1;
            nq_appendBitsToBuffer((unsigned int)bit, 1, qrcode, &bitLen);
        }
    }

    int dataCapacityBits = nq_getNumDataCodewords(version, ecl) * 8;
    int terminatorBits = dataCapacityBits - bitLen;
    if (terminatorBits > 4) terminatorBits = 4;
    nq_appendBitsToBuffer(0, terminatorBits, qrcode, &bitLen);
    nq_appendBitsToBuffer(0, (8 - bitLen % 8) % 8, qrcode, &bitLen);

    for (pnqr_u8 padByte = 0xEC; bitLen < dataCapacityBits; padByte ^= 0xEC ^ 0x11)
        nq_appendBitsToBuffer(padByte, 8, qrcode, &bitLen);

    nq_addEccAndInterleave(qrcode, version, ecl, tempBuffer);
    nq_initializeFunctionModules(version, qrcode);
    nq_drawCodewords(tempBuffer, nq_getNumRawDataModules(version) / 8, qrcode);
    nq_drawLightFunctionModules(qrcode, version);
    nq_initializeFunctionModules(version, tempBuffer);

    int maskApplied = 0;
    if (mask == NQ_MASK_AUTO) {
        int qrsize = nq_getSize(qrcode);
        if (qrsize <= 32) {
            // Быстрый путь (версии 1..3, размеры 21/25/29): битовая матрица в u32.
            pnqr_u32 base[32], func[32], rows[32], bestRows[32];
            pnqr_u32 valid = (qrsize == 32) ? 0xFFFFFFFFu : ((1u << qrsize) - 1u);
            for (int y = 0; y < qrsize; y++) {
                base[y] = nq_readRowBits32(qrcode, y * qrsize, qrsize);
                func[y] = nq_readRowBits32(tempBuffer, y * qrsize, qrsize);
            }
            long minPenalty = NQ_LONG_MAX;
            for (int m = 0; m < 8; m++) {
                for (int y = 0; y < qrsize; y++)
                    rows[y] = base[y] ^ (NQ_MASK32[m][y % 12] & ~func[y] & valid);
                nq_rowsDrawFormatBits(rows, qrsize, ecl, m);
                long penalty = nq_penaltyRows32(rows, qrsize);
                if (penalty < minPenalty) {
                    minPenalty = penalty;
                    mask = m;
                    for (int y = 0; y < qrsize; y++) bestRows[y] = rows[y];
                }
            }
            nq_writeRows32(qrcode, bestRows, qrsize);
            maskApplied = 1;
        } else if (qrsize <= 57) {
            // Быстрый путь для v4..v10 (размеры 33..57): та же битовая логика в u64.
            pnqr_u64 base[64], func[64], rows[64], bestRows[64];
            pnqr_u64 valid = (1ULL << qrsize) - 1ULL;
            for (int y = 0; y < qrsize; y++) {
                base[y] = nq_readRowBits64(qrcode, y * qrsize, qrsize);
                func[y] = nq_readRowBits64(tempBuffer, y * qrsize, qrsize);
            }
            long minPenalty = NQ_LONG_MAX;
            for (int m = 0; m < 8; m++) {
                for (int y = 0; y < qrsize; y++)
                    rows[y] = base[y] ^ (NQ_MASK64[m][y % 12] & ~func[y] & valid);
                nq_rowsDrawFormatBits64(rows, qrsize, ecl, m);
                long penalty = nq_penaltyRows64(rows, qrsize);
                if (penalty < minPenalty) {
                    minPenalty = penalty;
                    mask = m;
                    for (int y = 0; y < qrsize; y++) bestRows[y] = rows[y];
                }
            }
            nq_writeRows64(qrcode, bestRows, qrsize);
            maskApplied = 1;
        } else {
            long minPenalty = NQ_LONG_MAX;
            for (int i = 0; i < 8; i++) {
                nq_applyMask(tempBuffer, qrcode, i);
                nq_drawFormatBits(ecl, i, qrcode);
                long penalty = nq_getPenaltyScore(qrcode);
                if (penalty < minPenalty) {
                    mask = i;
                    minPenalty = penalty;
                }
                nq_applyMask(tempBuffer, qrcode, i);
            }
        }
    }
    if (!maskApplied) {
        nq_applyMask(tempBuffer, qrcode, mask);
        nq_drawFormatBits(ecl, mask, qrcode);
    }
    if (outMask) *outMask = mask;
    return 1;
}

static int nq_encodeText(const char *text, pnqr_u8 tempBuffer[], pnqr_u8 qrcode[],
        int ecl, int minVersion, int maxVersion, int mask, int boostEcl, int *outMask) {
    size_t textLen = pnqr_strlen(text);
    if (textLen == 0)
        return nq_encodeSegmentsAdvanced(0, 0, ecl, minVersion, maxVersion,
                                         mask, boostEcl, tempBuffer, qrcode, outMask);
    size_t bufLen = (size_t)NQ_BUFFER_LEN_FOR_VERSION(maxVersion);

    NayukiQrSegment seg;
    if (nq_isNumeric(text)) {
        if (nq_calcSegmentBufferSize(NQ_MODE_NUMERIC, textLen) > bufLen)
            goto fail;
        seg = nq_makeNumeric(text, tempBuffer);
    } else if (nq_isAlphanumeric(text)) {
        if (nq_calcSegmentBufferSize(NQ_MODE_ALPHANUMERIC, textLen) > bufLen)
            goto fail;
        seg = nq_makeAlphanumeric(text, tempBuffer);
    } else {
        if (textLen > bufLen)
            goto fail;
        for (size_t i = 0; i < textLen; i++)
            tempBuffer[i] = (pnqr_u8)text[i];
        seg.mode = NQ_MODE_BYTE;
        seg.bitLength = nq_calcSegmentBitLength(seg.mode, textLen);
        if (seg.bitLength == NQ_LENGTH_OVERFLOW)
            goto fail;
        seg.numChars = (int)textLen;
        seg.data = tempBuffer;
    }
    return nq_encodeSegmentsAdvanced(&seg, 1, ecl, minVersion, maxVersion,
                                     mask, boostEcl, tempBuffer, qrcode, outMask);

fail:
    qrcode[0] = 0;
    if (outMask) *outMask = 0;
    return 0;
}

static pnqr_u8 pnqr_getModule(PnQr *qr, pnqr_u8 x, pnqr_u8 y) {
    if (!qr || !qr->modules || x >= qr->size || y >= qr->size) return 0;
    int index = (int)y * (int)qr->size + (int)x;
    return (pnqr_u8)((qr->modules[(index >> 3) + 1] >> (index & 7)) & 1);
}


// ============================================================
// ============================================================
// Комбинированная этикетка: QR слева + значение по центру + QR справа
// ============================================================

#define PNQR_DEMO_ECC      ECC_MEDIUM   // качество: M (~15%)
#define PNQR_MAX_VERSION   10           // до 57x57 модулей — с запасом, без большого стека
#define PNQR_MAX_BYTES     (((4 * PNQR_MAX_VERSION + 17) * (4 * PNQR_MAX_VERSION + 17) + 7) / 8 + 1)

// demo_bmp_save определён ниже в секции демо-рендера.
static BOOL demo_bmp_save(const wchar_t *path, const BYTE *gray, int w, int h);

typedef struct {
    PnQr    qr;
    pnqr_u8 bits[PNQR_MAX_BYTES];
} PnQrImage;

// Кодирует ASCII-строку в QR: ECC Medium, версия 1..PNQR_MAX_VERSION по
// фактическому режиму (numeric/alphanumeric/byte) — минимально необходимая,
// маска выбирается автоматически. Строки, не влезающие в PNQR_MAX_VERSION,
// отклоняются.
static BOOL pn_qr_encode(const char *ascii, PnQrImage *out) {
    if (!ascii || !out) return FALSE;
    size_t len = pnqr_strlen(ascii);
    if (len < 1 || len > 255) return FALSE;
    pnqr_u8 temp[PNQR_MAX_BYTES];
    int mask = 0;
    if (!nq_encodeText(ascii, temp, out->bits, PNQR_DEMO_ECC,
                       NQ_VERSION_MIN, PNQR_MAX_VERSION,
                       NQ_MASK_AUTO, 0 /* boostEcl=false */, &mask))
        return FALSE;
    int size = out->bits[0];
    if (size < 21 || size > 4 * PNQR_MAX_VERSION + 17) return FALSE;
    out->qr.version = (pnqr_u8)((size - 17) / 4);
    out->qr.size = (pnqr_u8)size;
    out->qr.ecc = PNQR_DEMO_ECC;
    out->qr.mode = nq_isNumeric(ascii) ? MODE_NUMERIC
                 : (nq_isAlphanumeric(ascii) ? MODE_ALPHANUMERIC : MODE_BYTE);
    out->qr.mask = (pnqr_u8)mask;
    out->qr.modules = out->bits;
    return TRUE;
}

// LRU-кэш QR-матриц: при печати разных ШК по очереди кодирование QR —
// самая дорогая часть рендера, а пересчёт одной и той же матрицы не нужен.
// 8 слотов × ~0.6 КБ = ~5 КБ статической памяти.
#define QR_CACHE_SLOTS 8

typedef struct {
    char     ascii[256];
    PnQrImage img;
    DWORD    used;
    BOOL     valid;
} QrCacheSlot;

static QrCacheSlot g_qr[QR_CACHE_SLOTS];
static DWORD g_qr_tick;

static BOOL ascii_same(const char *a, const char *b) {
    int i = 0;
    while (a[i] && a[i] == b[i]) i++;
    return a[i] == b[i];
}

// Матрица QR из кэша либо кодирование с запоминанием (вытесняется самая
// давно использованная запись).
static PnQrImage *qr_image(const char *ascii) {
    int slot = -1;

    // 1) попадание в кэш
    for (int i = 0; i < QR_CACHE_SLOTS; i++) {
        if (g_qr[i].valid && ascii_same(g_qr[i].ascii, ascii)) {
            g_qr[i].used = ++g_qr_tick;
            return &g_qr[i].img;
        }
    }

    // 2) свободный слот, иначе — самая давно использованная запись
    for (int i = 0; i < QR_CACHE_SLOTS; i++) {
        if (!g_qr[i].valid) { slot = i; break; }
    }
    if (slot < 0) {
        slot = 0;
        for (int i = 1; i < QR_CACHE_SLOTS; i++)
            if (g_qr[i].used < g_qr[slot].used) slot = i;
    }

    if (!pn_qr_encode(ascii, &g_qr[slot].img)) {
        g_qr[slot].valid = FALSE;
        return NULL;
    }

    int i = 0;
    while (ascii[i] && i < (int)sizeof(g_qr[slot].ascii) - 1) {
        g_qr[slot].ascii[i] = ascii[i];
        i++;
    }
    g_qr[slot].ascii[i] = 0;
    g_qr[slot].used = ++g_qr_tick;
    g_qr[slot].valid = TRUE;
    return &g_qr[slot].img;
}

// Рисует QR в (x,y) с заданным размером модуля; добавляет тихую зону 4 модуля.
static void draw_qr(HDC hdc, PnQrImage *img, int x, int y, int module_px) {
    int side = (img->qr.size + 8) * module_px;
    PatBlt(hdc, x, y, side, side, WHITENESS);

    // Горизонтальные серии тёмных модулей: один PatBlt на серию вместо
    // PatBlt на каждый модуль (для QR v1 это в 2–3 раза меньше вызовов GDI).
    for (int my = 0; my < img->qr.size; my++) {
        int mx = 0;
        while (mx < img->qr.size) {
            if (!pnqr_getModule(&img->qr, (pnqr_u8)mx, (pnqr_u8)my)) { mx++; continue; }

            int run = 1;
            while (mx + run < img->qr.size &&
                   pnqr_getModule(&img->qr, (pnqr_u8)(mx + run), (pnqr_u8)my))
                run++;

            PatBlt(hdc, x + (mx + 4) * module_px, y + (my + 4) * module_px,
                   run * module_px, module_px, BLACKNESS);
            mx += run;
        }
    }
}


// Центрированный текст.
static void center_text(HDC hdc, const wchar_t *text, int cx, int y, int weight, int size) {
    HFONT f = make_font(size, weight, FALSE);
    HGDIOBJ old = SelectObject(hdc, f);
    int tw, th;
    text_extent(hdc, text, &tw, &th);
    TextOutW(hdc, cx - tw / 2, y, text, slen(text));
    SelectObject(hdc, old);
    DeleteObject(f);
}

// Ядро отрисовки комбинированной этикетки: QR слева/справа + значение по центру.
// w,h — размеры этикетки в px; module_px/margin_x/gap_between/prefix_size/suffix_size — в px.
static void draw_qr_label_core(HDC hdc, const wchar_t *text, int w, int h,
                               int module_px, int margin_x, int gap_between,
                               int prefix_size, int suffix_size) {
    // ASCII-преобразование для QR.
    char ascii[256];
    int n = 0;
    for (; text[n] && n < 255; n++) {
        if (text[n] < 32 || text[n] >= 127) return;
        ascii[n] = (char)text[n];
    }
    ascii[n] = 0;
    if (n < 1) return;

    PnQrImage *qr = qr_image(ascii);
    if (!qr) return;

    // Разбиваем значение: всё, кроме последних 4 символов, + последние 4.
    int split = n > 4 ? n - 4 : 0;
    wchar_t prefix[256], suffix[256];
    int k = 0;
    for (int i = 0; i < split && k < 255; i++) prefix[k++] = text[i];
    prefix[k] = 0;
    k = 0;
    for (int i = split; i < n && k < 255; i++) suffix[k++] = text[i];
    suffix[k] = 0;

    // Автоподбор размера модуля: QR максимально крупный, но оставляем
    // минимум места под текст (текст затем авто-сжимается под остаток).
    int qr_modules = qr->qr.size + 8;         // + тихая зона
    if (module_px <= 0) {
        const int min_text_w = 88;
        int avail_w = w - 2 * margin_x - min_text_w;
        int avail_h = h - 4;                  // небольшой вертикальный запас
        int by_w = avail_w / (2 * qr_modules);
        int by_h = avail_h / qr_modules;
        module_px = by_w < by_h ? by_w : by_h;
        if (module_px < 1) module_px = 1;
    } else {
        // Явно заданный module_px (qrModulePx) клампим под размер этикетки,
        // сохраняя минимум места под текст в центре.
        const int min_text_w = 88;
        int avail_w = w - 2 * margin_x - min_text_w;
        int avail_h = h - 4;
        int max_w = avail_w > 0 ? avail_w / (2 * qr_modules) : 0;
        int max_h = avail_h > 0 ? avail_h / qr_modules : 0;
        if (module_px > max_w) module_px = max_w;
        if (module_px > max_h) module_px = max_h;
        if (module_px < 1) module_px = 1;
    }
    if (module_px < 2)
        log_line(L"ВНИМАНИЕ: QR слишком мелкий (module_px < 2), возможна нечитаемость");

    int qr_side = qr_modules * module_px;
    int left_x = margin_x;
    int right_x = w - margin_x - qr_side;
    int qr_y = (h - qr_side) / 2;

    draw_qr(hdc, qr, left_x, qr_y, module_px);
    draw_qr(hdc, qr, right_x, qr_y, module_px);

    // Плотная центральная область между QR.
    // Текст начинается через 2 модуля от края символа (вдвое меньше
    // стандартной тихой зоны в 4 модуля) — визуальный зазор сокращён.
    int quiet_px = 4 * module_px;             // тихая зона символа
    int text_gap = 2 * module_px + gap_between;
    int center_left = left_x + quiet_px + qr->qr.size * module_px + text_gap;
    int center_right = right_x + quiet_px - text_gap;
    int center_w = center_right - center_left;
    int cx = (center_left + center_right) / 2;

    // Автоподбор кегля под ширину центра (суффикс крупнее и жирный).
    {
        HFONT ft = make_font(prefix_size, FW_NORMAL, FALSE);
        HGDIOBJ ot = SelectObject(hdc, ft);
        int tw, th;
        text_extent(hdc, prefix, &tw, &th);
        SelectObject(hdc, ot);
        DeleteObject(ft);
        while (prefix_size > 8 && tw > center_w) {
            prefix_size--;
            ft = make_font(prefix_size, FW_NORMAL, FALSE);
            ot = SelectObject(hdc, ft);
            text_extent(hdc, prefix, &tw, &th);
            SelectObject(hdc, ot);
            DeleteObject(ft);
        }
    }
    {
        HFONT ft = make_font(suffix_size, FW_BOLD, FALSE);
        HGDIOBJ ot = SelectObject(hdc, ft);
        int tw, th;
        text_extent(hdc, suffix, &tw, &th);
        SelectObject(hdc, ot);
        DeleteObject(ft);
        while (suffix_size > 10 && tw > center_w) {
            suffix_size--;
            ft = make_font(suffix_size, FW_BOLD, FALSE);
            ot = SelectObject(hdc, ft);
            text_extent(hdc, suffix, &tw, &th);
            SelectObject(hdc, ot);
            DeleteObject(ft);
        }
    }

    int line_gap = 2;

    // Измеряем суммарную высоту и центрируем по вертикали.
    int pw, ph, sw, sh;
    HFONT f1 = make_font(prefix_size, FW_NORMAL, FALSE);
    HGDIOBJ o1 = SelectObject(hdc, f1);
    text_extent(hdc, prefix, &pw, &ph);
    SelectObject(hdc, o1);
    DeleteObject(f1);

    HFONT f2 = make_font(suffix_size, FW_BOLD, FALSE);
    HGDIOBJ o2 = SelectObject(hdc, f2);
    text_extent(hdc, suffix, &sw, &sh);
    SelectObject(hdc, o2);
    DeleteObject(f2);

    int total_h = ph + line_gap + sh;
    int y0 = (h - total_h) / 2;

    center_text(hdc, prefix, cx, y0, FW_NORMAL, prefix_size);
    center_text(hdc, suffix, cx, y0 + ph + line_gap, FW_BOLD, suffix_size);
}

// Сохраняет содержимое memory-DC (24-bit) в 8-битный grayscale BMP.
// Сохраняет текущую поверхность рендера (g_surf) в 8-битный grayscale BMP.
// Серый буфер переиспользуется между вызовами.
static BOOL demo_save_surface(const wchar_t *path, int w, int h) {
    static BYTE *gray = NULL;
    static size_t gray_cap = 0;

    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) return FALSE;
    if ((size_t)w > ((size_t)-1) / (size_t)h) return FALSE;
    size_t need = (size_t)w * (size_t)h;

    if (!surf_read(w, h)) return FALSE;

    if (need > gray_cap) {
        BYTE *np = (BYTE *)HeapAlloc(GetProcessHeap(), 0, need);
        if (!np) return FALSE;
        if (gray) HeapFree(GetProcessHeap(), 0, gray);
        gray = np;
        gray_cap = need;
    }

    const BYTE *bits = g_surf.bits;
    int stride = g_surf.read_stride;
    for (int y = 0; y < h; y++) {
        const BYTE *row = bits + (size_t)y * (size_t)stride;
        BYTE *dst = gray + (size_t)y * (size_t)w;
        for (int x = 0; x < w; x++) {
            const BYTE *px = row + (size_t)x * 3;
            dst[x] = (BYTE)((30 * px[0] + 59 * px[1] + 11 * px[2]) / 100);
        }
    }

    return demo_bmp_save(path, gray, w, h);
}


// Рендерит QR-этикетку в BMP: создаёт memory-DC, рисует и сохраняет.
// Рендерит QR-этикетку в BMP (--) через общую поверхность.
static BOOL demo_qr_label_render(const wchar_t *text, const wchar_t *path, const Config *c) {
    (void)c;

    const int w = 344, h = 200;
    HDC hdc = surf_begin(w, h);
    if (!hdc) return FALSE;

    draw_qr_label_core(hdc, text, w, h, (int)c->qr_module_px, 4, 1, 32, 48);
    return demo_save_surface(path, w, h);
}


// Демо этикетки «номер + QR товара» (--demo-cell-qr).
// Демо этикетки «номер + QR товара» (--demo-cell-qr).
static BOOL demo_cell_qr_render(const wchar_t *text, const wchar_t *qr_text,
                                const wchar_t *path, const Config *c) {
    const int w = 344, h = 200;
    HDC hdc = surf_begin(w, h);
    if (!hdc) return FALSE;

    draw_number_qr_core(hdc, text, qr_text, c, w, h, 203);
    return demo_save_surface(path, w, h);
}


// Печать комбинированной этикетки (QR слева/справа + значение по центру) на принтер.
static BOOL print_qr_label(const wchar_t *text, const Config *c) {
    if (!c->printer[0]) {
        log_line(L"ОШИБКА QR-этикетки: принтер не выбран");
        return FALSE;
    }

    HDC hdc = CreateDCW(c->printer, c->printer, NULL, NULL);
    if (!hdc) {
        wchar_t m[320];
        scpy(m, 320, L"ОШИБКА QR-этикетки: CreateDCW не удался для ");
        scat(m, 320, c->printer);
        log_line(m);
        return FALSE;
    }

    Sizes s;
    if (!calc_sizes(hdc, c->paper, &s)) {
        log_line(L"ОШИБКА QR-этикетки: неверный размер бумаги");
        DeleteDC(hdc);
        return FALSE;
    }

    // Физические размеры в px (совпадают с демо при 203 dpi).
    int dpi_x = GetDeviceCaps(hdc, LOGPIXELSX);
    int dpi_y = GetDeviceCaps(hdc, LOGPIXELSY);
    int module_px = (int)c->qr_module_px;   // 0 = авто; по умолчанию 3 px
    int margin_x = (int)(0.5 / 25.4 * dpi_x + 0.5);          // 0.5 мм
    int gap_between = (int)(0.125 / 25.4 * dpi_x + 0.5);     // 0.125 мм
    int prefix_size = (int)(4.0 / 25.4 * dpi_y + 0.5);       // 4 мм
    int suffix_size = (int)(6.0 / 25.4 * dpi_y + 0.5);       // 6 мм

    static wchar_t doc[300];
    doc[0] = 0;
    scat(doc, 300, L"QR-этикетка: ");
    scat(doc, 300, text);

    DOCINFOW di;
    int i = 0;
    while (i < (int)sizeof(di)) ((unsigned char *)&di)[i++] = 0;
    di.cbSize = sizeof(DOCINFOW);
    di.lpszDocName = doc;

    if (StartDocW(hdc, &di) <= 0) {
        log_line(L"ОШИБКА QR-этикетки: StartDocW не удался");
        DeleteDC(hdc);
        return FALSE;
    }
    if (StartPage(hdc) <= 0) {
        log_line(L"ОШИБКА QR-этикетки: StartPage не удался");
        AbortDoc(hdc);
        DeleteDC(hdc);
        return FALSE;
    }

    HDC mem = surf_begin(s.width_px, s.height_px);
    BOOL ok = mem != NULL;
    if (ok) {
        draw_qr_label_core(mem, text, s.width_px, s.height_px,
                           module_px, margin_x, gap_between, prefix_size, suffix_size);
        surf_blit(hdc, s.width_px, s.height_px);
    }

    EndPage(hdc);
    EndDoc(hdc);
    DeleteDC(hdc);

    if (!ok) {
        log_line(L"ОШИБКА QR-этикетки: нет поверхности рендера");
        return FALSE;
    }

    wchar_t m[320];
    scpy(m, 320, L"Печать QR-этикетки выполнена: ");
    scat(m, 320, text);
    log_line(m);
    return TRUE;
}

// ============================================================
// Этикетка «номер ячейки + QR товара» (config.json -> qrWithNumber)
// ============================================================

// Раскладка: номер слева, QR справа, без точки в конце.
// Шахматка/обводка здесь не применяются (они работают по всему растру
// этикетки и рассчитаны на одну крупную строку).
static void draw_number_qr_core(HDC hdc, const wchar_t *text,
                                const wchar_t *qr_text, const Config *c,
                                int w, int h, int dpi) {
    // QR кодирует только ASCII (как /print-barcode).
    char ascii[256];
    int n = 0;
    for (; qr_text[n] && n < 255; n++) {
        if (qr_text[n] < 32 || qr_text[n] >= 127) return;
        ascii[n] = (char)qr_text[n];
    }
    ascii[n] = 0;
    if (n < 1) return;

    PnQrImage *qr = qr_image(ascii);         // кэш последней матрицы
    if (!qr) return;                         // слишком длинное значение

    int dpi_x = dpi;
    int margin_x = (int)(w * 0.05);
    int margin_y = (int)(h * 0.05);
    int avail_h = h - 2 * margin_y;

    // Квадрат QR: до 48% ширины для длинных номеров и 40% для коротких —
    // иначе у 1–3-значных номеров QR отбирал ширину, а цифры упирались в неё
    // и не использовали высоту этикетки.
    int digits = count_digits(text);
    int modules = qr->qr.size + 8;           // + тихая зона 4 модуля
    // Зазор между номером и QR — 1 мм (не меньше 4 px).
    int gap = (int)(1.0 / 25.4 * dpi_x + 0.5);
    if (gap < 4) gap = 4;
    int module_px;
    if (c->qr_module_px > 0) {
        module_px = (int)c->qr_module_px;
        int max_by_h = avail_h / modules;
        int avail_w = w - 2 * margin_x - gap - 24; // минимум 24 px под номер
        int max_by_w = avail_w > 0 ? avail_w / modules : 0;
        if (module_px > max_by_h) module_px = max_by_h;
        if (module_px > max_by_w) module_px = max_by_w;
        if (module_px < 1) module_px = 1;
    } else {
        // 0 = прежний авто-подбор: до 48% ширины (40% для 1–3 цифр)
        int qr_percent = digits <= 3 ? 40 : 48;
        int target = (w - 2 * margin_x) * qr_percent / 100;
        if (target > avail_h) target = avail_h;
        module_px = target / modules;
        if (module_px < 1) module_px = 1;
    }
    if (module_px < 2)
        log_line(L"ВНИМАНИЕ: QR слишком мелкий (module_px < 2), возможна нечитаемость");
    int side = modules * module_px;

    int qr_x = w - margin_x - side;
    int qr_y = (h - side) / 2;
    draw_qr(hdc, qr, qr_x, qr_y, module_px);

    // Область под номер — слева от QR.
    int text_w = qr_x - gap;
    if (text_w < 24) return;

    Sizes s;
    s.width_px = text_w;
    s.height_px = h;
    s.margin_x = 4;                 // отступ только для колонтитула (idNum)
    s.margin_y = margin_y;
    s.max_allowed_w = text_w - 8;   // по 4 px от края области

    LabelData d;
    prepare_label_data(text, c, &d);

    // В этом режиме точка не нужна (подчёркивание при endLine остаётся).
    int len = slen(d.main_text);
    if (!d.is_underlined && len > 0 && d.main_text[len - 1] == L'.')
        d.main_text[len - 1] = 0;

    // Шахматка заливает прямоугольник белым и работает по всему растру DC,
    // поэтому при включённой шахматке текст рисуем в отдельный memory-DC
    // шириной text_w, обрабатываем там и только потом переносим на этикетку.
    // Иначе белая заливка затёрла бы часть QR.
    HDC text_dc = hdc;
    HBITMAP text_bmp = NULL;
    HGDIOBJ text_old = NULL;

    if (c->checker) {
        HDC mem = CreateCompatibleDC(hdc);
        HBITMAP bmp = mem ? CreateCompatibleBitmap(hdc, text_w, h) : NULL;
        if (mem && bmp) {
            text_old = SelectObject(mem, bmp);
            PatBlt(mem, 0, 0, text_w, h, WHITENESS);
            text_dc = mem;
            text_bmp = bmp;
        } else {
            if (bmp) DeleteObject(bmp);
            if (mem) DeleteDC(mem);
        }
    }

    SetBkMode(text_dc, TRANSPARENT);

    int y_start = s.margin_y;
    if (d.show_header && d.header_text[0])
        y_start = draw_header(text_dc, d.header_text, &s, d.force_left_header);

    TextLayout tl;
    // Без искусственного ограничения высоты: номер занимает всю доступную
    // высоту этикетки (как в TSPL-сборке), иначе однозначные ячейки
    // печатались заметно мельче.
    draw_main_text(text_dc, d.main_text, &s, y_start, d.is_underlined, d.is_bold,
                   0, &tl);

    if (text_dc != hdc) {
        if (tl.w > 0 && tl.h > 0) {
            if (c->outline) {
                // Контур по рельефу глифа + шахматка внутри.
                apply_checker_with_outline(text_dc, d.main_text, &tl, &s, c, dpi_x);
            } else {
                checker_fill(text_dc, &tl, checker_cell_px(c, dpi_x, count_digits(d.main_text)));
            }
        }
        BitBlt(hdc, 0, 0, text_w, h, text_dc, 0, 0, SRCCOPY);
        SelectObject(text_dc, text_old);
        DeleteObject(text_bmp);
        DeleteDC(text_dc);
    }
}

// Печать этикетки «номер + QR товара».
static BOOL print_text_with_qr(const wchar_t *text, const wchar_t *qr_text,
                               const Config *c) {
    if (!c->printer[0]) {
        log_line(L"ОШИБКА печати (номер+QR): принтер не выбран");
        return FALSE;
    }

    HDC hdc = CreateDCW(c->printer, c->printer, NULL, NULL);
    if (!hdc) {
        wchar_t m[320];
        scpy(m, 320, L"ОШИБКА печати (номер+QR): CreateDCW не удался для ");
        scat(m, 320, c->printer);
        log_line(m);
        return FALSE;
    }

    int dpi = GetDeviceCaps(hdc, LOGPIXELSX);
    int dpi_y = GetDeviceCaps(hdc, LOGPIXELSY);

    Sizes s;
    if (!calc_sizes_dpi(dpi, dpi_y, c->paper, &s)) {
        log_line(L"ОШИБКА печати (номер+QR): неверный размер бумаги");
        DeleteDC(hdc);
        return FALSE;
    }

    static wchar_t doc[400];
    doc[0] = 0;
    scat(doc, 400, L"Ячейка+QR: ");
    scat(doc, 400, text);

    DOCINFOW di;
    int i = 0;
    while (i < (int)sizeof(di)) ((unsigned char *)&di)[i++] = 0;
    di.cbSize = sizeof(DOCINFOW);
    di.lpszDocName = doc;

    if (StartDocW(hdc, &di) <= 0) {
        log_line(L"ОШИБКА печати (номер+QR): StartDocW не удался");
        DeleteDC(hdc);
        return FALSE;
    }
    if (StartPage(hdc) <= 0) {
        log_line(L"ОШИБКА печати (номер+QR): StartPage не удался");
        AbortDoc(hdc);
        DeleteDC(hdc);
        return FALSE;
    }

    HDC mem = surf_begin(s.width_px, s.height_px);
    BOOL ok = mem != NULL;
    if (ok) {
        draw_number_qr_core(mem, text, qr_text, c, s.width_px, s.height_px, dpi);
        surf_blit(hdc, s.width_px, s.height_px);
    }

    EndPage(hdc);
    EndDoc(hdc);
    DeleteDC(hdc);

    if (ok) {
        wchar_t m[460];
        scpy(m, 460, L"Печать с QR выполнена: ");
        scat(m, 460, text);
        scat(m, 460, L" / ");
        scat(m, 460, qr_text);
        if (c->checker) {
            scat(m, 460, c->outline ? L" [checker+outline]" : L" [checker]");
        }
        log_line(m);
    } else {
        log_line(L"ОШИБКА печати (номер+QR): нет поверхности рендера");
    }
    return ok;
}


// ============================================================
// RAW-печать ESC/POS (printerMode = "escpos")
//
// Зачем: при печати через GDI размер «холста» задаёт драйвер Windows, поэтому
// в нём нужно один раз выставить размер этикетки. В raw-режиме мы сами
// формируем ESC/POS-поток (растр GS v 0) и отдаём его спулеру с типом "RAW",
// либо шлём напрямую в TCP :9100. Драйвер при этом — просто труба,
// а размер/зазор/сдвиг задаются командами и настройками PrintNum.
// ============================================================

typedef struct {
    BYTE *p;
    int   len;
    int   cap;
} ByteBuf;

static void bb_free(ByteBuf *b) {
    if (b->p) HeapFree(GetProcessHeap(), 0, b->p);
    b->p = NULL;
    b->len = 0;
    b->cap = 0;
}

static BOOL bb_reserve(ByteBuf *b, int need) {
    if (!b || need < 0 || b->len < 0 || b->cap < 0) return FALSE;

    // Верхний предел буфера: 1 ГиБ - 1 (<= INT_MAX/2, помещается в int).
    const size_t bb_limit = ((size_t)1 << 30) - 1;
    if ((size_t)need > bb_limit || (size_t)b->len > bb_limit - (size_t)need)
        return FALSE;
    size_t required = (size_t)b->len + (size_t)need;
    if (required <= (size_t)b->cap) return TRUE;

    size_t cap = b->cap > 0 ? (size_t)b->cap : 4096;
    while (cap < required) {
        if (cap > bb_limit / 2) { cap = bb_limit; break; }
        cap *= 2;
    }
    if (cap > bb_limit) cap = bb_limit;
    if (cap < required || cap > (size_t)0x3FFFFFFFu) return FALSE;

    BYTE *np = (BYTE *)HeapAlloc(GetProcessHeap(), 0, cap);
    if (!np) return FALSE;
    if (b->p) {
        memcpy(np, b->p, (size_t)b->len);
        HeapFree(GetProcessHeap(), 0, b->p);
    }
    b->p = np;
    b->cap = (int)cap;
    return TRUE;
}

static BOOL bb_put(ByteBuf *b, BYTE v) {
    if (!bb_reserve(b, 1)) return FALSE;
    b->p[b->len++] = v;
    return TRUE;
}

static BOOL bb_put_data(ByteBuf *b, const void *data, int n) {
    if (n <= 0) return TRUE;
    if (!bb_reserve(b, n)) return FALSE;
    memcpy(b->p + b->len, data, (size_t)n);
    b->len += n;
    return TRUE;
}

// "1B 40 1D 76 30 00" → байты (пробелы, запятые, 0x и дефисы игнорируются).
static BOOL raw_init_bytes(const wchar_t *hex, ByteBuf *out) {
    int digits = 0;
    for (int i = 0; hex[i]; i++) {
        wchar_t ch = hex[i];
        if (ch == L'0' && (hex[i + 1] == L'x' || hex[i + 1] == L'X')) { i++; continue; }
        if (ch >= L'0' && ch <= L'9') digits++;
        else if (ch >= L'a' && ch <= L'f') digits++;
        else if (ch >= L'A' && ch <= L'F') digits++;
        else if (ch == L' ' || ch == L',' || ch == L'-') continue;
        else return FALSE;                 // мусор — ошибка, ничего не добавляем
    }
    if ((digits & 1) != 0) return FALSE;   // нечётное число hex-цифр

    int start_len = out->len;
    int hi = -1;
    for (int i = 0; hex[i]; i++) {
        wchar_t ch = hex[i];
        if (ch == L'0' && (hex[i + 1] == L'x' || hex[i + 1] == L'X')) { i++; continue; }
        int v;
        if (ch >= L'0' && ch <= L'9') v = ch - L'0';
        else if (ch >= L'a' && ch <= L'f') v = ch - L'a' + 10;
        else if (ch >= L'A' && ch <= L'F') v = ch - L'A' + 10;
        else continue;
        if (hi < 0) hi = v;
        else {
            if (!bb_put(out, (BYTE)((hi << 4) | v))) {
                out->len = start_len;
                return FALSE;
            }
            hi = -1;
        }
    }
    return TRUE;
}

// Готов ли транспорт (для ответа 503 no printer).
static BOOL raw_ready(const Config *c) {
    if (seq(c->raw_transport, L"tcp")) return c->raw_host[0] != 0;
    return c->printer[0] != 0;
}

// Отправка байтов: спулер RAW (USB/LAN/BT через установленный драйвер)
// или прямой TCP на rawPort (обычно 9100).
static BOOL raw_send(const Config *c, const BYTE *data, int len) {
    if (len <= 0) return FALSE;

    if (seq(c->raw_transport, L"tcp")) {
        if (!c->raw_host[0]) return FALSE;

        char host[128];
        if (!wide_to_utf8(c->raw_host, host, 128)) return FALSE;

        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return FALSE;

        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        BOOL ok = FALSE;

        if (s != INVALID_SOCKET) {
            DWORD snd_timeout = 5000;
            if (setsockopt(s, SOL_SOCKET, SO_SNDTIMEO,
                           (const char *)&snd_timeout, sizeof(snd_timeout)) != 0)
                log_line(L"raw_send: setsockopt SO_SNDTIMEO failed");

            struct sockaddr_in a;
            int i = 0;
            while (i < (int)sizeof(a)) ((unsigned char *)&a)[i++] = 0;
            a.sin_family = AF_INET;
            a.sin_port = htons((unsigned short)c->raw_port);
            a.sin_addr.s_addr = inet_addr(host);

            if (a.sin_addr.s_addr != INADDR_NONE &&
                connect(s, (struct sockaddr *)&a, sizeof(a)) == 0) {
                int sent = 0;
                ok = TRUE;
                while (sent < len) {
                    int n = send(s, (const char *)data + sent, len - sent, 0);
                    if (n <= 0) { ok = FALSE; log_line(L"raw_send: send failed"); break; }
                    sent += n;
                }
            } else {
                log_line(L"raw_send: connect failed");
            }
            closesocket(s);
        } else {
            log_line(L"raw_send: socket failed");
        }

        WSACleanup();
        return ok;
    }

    // Спулер: pDatatype = "RAW" — драйвер не трогает содержимое.
    if (!c->printer[0]) return FALSE;

    HANDLE h = NULL;
    PRINTER_DEFAULTSW pd;
    pd.pDatatype = NULL;
    pd.pDevMode = NULL;
    pd.DesiredAccess = PRINTER_ACCESS_USE;
    if (!OpenPrinterW((LPWSTR)c->printer, &h, &pd)) return FALSE;

    DOC_INFO_1W di;
    di.pDocName = L"PrintNum label";
    di.pOutputFile = NULL;
    di.pDatatype = L"RAW";

    BOOL ok = FALSE;
    if (StartDocPrinterW(h, 1, (LPBYTE)&di)) {
        if (StartPagePrinter(h)) {
            DWORD written = 0;
            if (WritePrinter(h, (LPVOID)data, (DWORD)len, &written) &&
                written == (DWORD)len)
                ok = TRUE;
            EndPagePrinter(h);
        }
        EndDocPrinter(h);
    }
    ClosePrinter(h);
    return ok;
}

// Собирает ESC/POS-поток: ESC @ [+ init hex] + GS v 0 (растр) + протяжка.
// qr_label = TRUE — комбинированная QR-этикетка (/print-barcode).
static BOOL escpos_build(const wchar_t *text, const wchar_t *qr, BOOL qr_label,
                         const Config *c, ByteBuf *out) {
    int w_mm = 0, h_mm = 0;
    if (!parse_paper(c->paper, &w_mm, &h_mm)) return FALSE;

    const int dpi = 203;                       // 80-мм термопринтеры: 203 dpi
    double lwd = (double)w_mm / 25.4 * dpi + 0.5;
    double lhd = (double)h_mm / 25.4 * dpi + 0.5;
    if (!(lwd >= 16.0 && lwd <= 4096.0)) return FALSE;
    if (!(lhd >= 16.0 && lhd <= 4096.0)) return FALSE;
    int lw = (int)lwd;
    int lh = (int)lhd;
    if (lw < 16 || lw > 4096 || lh < 16 || lh > 4096) return FALSE;

    long xoff = c->raw_x_offset_mm_x10;
    if (xoff < 0) xoff = 0;
    if (xoff > 5000) xoff = 5000;
    int off = dtoi_clamped(((double)xoff / 10.0) / 25.4 * dpi + 0.5, 0, 4096);
    if (off < 0) off = 0;
    if (lw > 4096 - off) return FALSE;
    int total_w = lw + off;
    if (total_w <= 0 || total_w > 4096) return FALSE;

    HDC mem = surf_begin(lw, lh);
    if (!mem) return FALSE;

    if (qr_label) {
        draw_qr_label_core(mem, text, lw, lh, (int)c->qr_module_px, 4, 1, 32, 48);
    } else if (c->qr_with_number && qr && qr[0]) {
        draw_number_qr_core(mem, text, qr, c, lw, lh, dpi);
    } else {
        render_text_label(mem, lw, lh, text, c, dpi);
    }

    int bytes_per_row = (total_w + 7) / 8;
    if (bytes_per_row <= 0 || bytes_per_row > 512) return FALSE;
    BOOL ok = surf_read(lw, lh);

    // Одна резервация под весь поток вместо нескольких удвоений ByteBuf.
    if (ok) {
        long gap = c->label_gap_mm_x10;
        if (gap < 0) gap = 0;
        if (gap > 5000) gap = 5000;
        int feed_dots = dtoi_clamped(((double)gap / 10.0) / 25.4 * dpi + 0.5, 0, 4096);
        size_t bpr = (size_t)bytes_per_row;
        size_t lh_sz = (size_t)lh;
        if (bpr == 0 || lh_sz > ((size_t)-1) / bpr) return FALSE;
        size_t raster = bpr * lh_sz;
        size_t feed_blocks = (size_t)feed_dots / 255 + 1;
        if (raster > ((size_t)-1) - 8 - 32 - 3 * feed_blocks) return FALSE;
        size_t expected_sz = 8 + raster + 3 * feed_blocks + 32;
        if (expected_sz > 2147483647u) return FALSE;
        ok = bb_reserve(out, (int)expected_sz);
    }

    if (ok) ok = bb_put(out, 0x1B) && bb_put(out, 0x40);          // ESC @
    if (ok && c->raw_init_hex[0] && !raw_init_bytes(c->raw_init_hex, out)) ok = FALSE;

    if (ok) {
        ok = bb_put_data(out, "\x1D\x76\x30\x00", 4)             // GS v 0 m=0
          && bb_put(out, (BYTE)(bytes_per_row & 0xFF))
          && bb_put(out, (BYTE)((bytes_per_row >> 8) & 0xFF))
          && bb_put(out, (BYTE)(lh & 0xFF))
          && bb_put(out, (BYTE)((lh >> 8) & 0xFF));
    }

    if (ok) {
        static BYTE row[8192];
        for (int y = 0; y < lh && ok; y++) {
            for (int i = 0; i < bytes_per_row; i++) row[i] = 0;
            const BYTE *srow = g_surf.bits + (size_t)y * g_surf.read_stride;
            for (int x = 0; x < lw; x++) {
                const BYTE *px = srow + (size_t)x * 3;
                int g = (30 * px[0] + 59 * px[1] + 11 * px[2]) / 100;
                if (g < 128) {
                    int bit = x + off;
                    int bi_ = bit >> 3;
                    if (bi_ < bytes_per_row) row[bi_] |= (BYTE)(0x80 >> (bit & 7));
                }
            }
            ok = bb_put_data(out, row, bytes_per_row);
        }
    }

    if (ok) {
        // Протяжка на зазор: ESC J n (n до 255 точек), несколько подряд.
        long gap = c->label_gap_mm_x10;
        if (gap < 0) gap = 0;
        if (gap > 5000) gap = 5000;
        int feed = dtoi_clamped(((double)gap / 10.0) / 25.4 * dpi + 0.5, 0, 4096);
        while (feed > 0 && ok) {
            int n = feed > 255 ? 255 : feed;
            ok = bb_put(out, 0x1B) && bb_put(out, 0x4A) && bb_put(out, (BYTE)n);
            feed -= n;
        }
    }

    return ok;
}

// Печать через raw-транспорт (ESC/POS).
static BOOL print_raw(const wchar_t *text, const wchar_t *qr, BOOL qr_label,
                      const Config *c) {
    ByteBuf buf;
    buf.p = NULL;
    buf.len = 0;
    buf.cap = 0;

    if (!escpos_build(text, qr, qr_label, c, &buf)) {
        log_line(L"ОШИБКА raw: не удалось собрать ESC/POS поток");
        bb_free(&buf);
        return FALSE;
    }

    BOOL ok = raw_send(c, buf.p, buf.len);

    wchar_t m[420];
    wchar_t num[32];
    itos(buf.len, num, 32);
    scpy(m, 420, L"RAW ESC/POS: ");
    scat(m, 420, num);
    scat(m, 420, ok ? L" байт отправлено: " : L" байт — ошибка отправки: ");
    scat(m, 420, text);
    if (!qr_label && qr && qr[0]) { scat(m, 420, L" / "); scat(m, 420, qr); }
    log_line(m);

    bb_free(&buf);
    return ok;
}

// ============================================================
// Демо: рендер этикетки в файл без принтера (--demo-file)
// ============================================================

// Побайтовая запись little-endian без выравнивания указателя.
static void put_le16(BYTE *p, unsigned v) {
    p[0] = (BYTE)(v & 0xFF);
    p[1] = (BYTE)((v >> 8) & 0xFF);
}

static void put_le32(BYTE *p, unsigned v) {
    p[0] = (BYTE)(v & 0xFF);
    p[1] = (BYTE)((v >> 8) & 0xFF);
    p[2] = (BYTE)((v >> 16) & 0xFF);
    p[3] = (BYTE)((v >> 24) & 0xFF);
}

// Запись 8-битного grayscale BMP.
static BOOL demo_bmp_save(const wchar_t *path, const BYTE *gray, int w, int h) {
    if (!path || !gray || w <= 0 || h <= 0 || w > 8192 || h > 8192)
        return FALSE;

    const size_t max_file = (size_t)0x7FFFFFFF;
    size_t row_bytes = ((size_t)w + 3) & ~(size_t)3;
    if (row_bytes < (size_t)w) return FALSE;
    if ((size_t)h > max_file / row_bytes) return FALSE;
    size_t image_size = row_bytes * (size_t)h;
    size_t dib_size = (size_t)40 + 256 * 4;
    if (image_size > max_file - 14 - dib_size) return FALSE;
    size_t file_size = 14 + dib_size + image_size;
    if (file_size > max_file) return FALSE;

    BYTE *buf = (BYTE *)HeapAlloc(GetProcessHeap(), 0, file_size);
    if (!buf) return FALSE;
    pnqr_memset(buf, 0, file_size);

    BYTE *p = buf;
    p[0] = 'B'; p[1] = 'M';
    put_le32(p + 2, (unsigned)file_size);
    put_le32(p + 10, (unsigned)(14 + dib_size));
    p += 14;
    put_le32(p + 0, 40);
    put_le32(p + 4, (unsigned)w);
    put_le32(p + 8, (unsigned)(-h));   // top-down
    put_le16(p + 12, 1);
    put_le16(p + 14, 8);   // 8-bit grayscale
    put_le32(p + 20, (unsigned)image_size);
    put_le32(p + 32, 256);
    p += 40;
    for (int i = 0; i < 256; i++) {
        p[0] = (BYTE)i; p[1] = (BYTE)i; p[2] = (BYTE)i; p[3] = 0;
        p += 4;
    }
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) *p++ = gray[(size_t)y * (size_t)w + (size_t)x];
        int pad = (int)row_bytes - w;
        while (pad-- > 0) *p++ = 0;
    }

    HANDLE hf = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) {
        HeapFree(GetProcessHeap(), 0, buf);
        return FALSE;
    }
    DWORD wrote = 0;
    BOOL ok = WriteFile(hf, buf, (DWORD)file_size, &wrote, NULL) &&
              wrote == (DWORD)file_size;
    CloseHandle(hf);
    HeapFree(GetProcessHeap(), 0, buf);
    return ok;
}

// Запись произвольного бинарного файла (для --raw-dump).
static BOOL write_bin_file(const wchar_t *path, const BYTE *data, int len) {
    if (!path || !data || len <= 0) return FALSE;
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    DWORD wrote = 0;
    BOOL ok = WriteFile(h, data, (DWORD)len, &wrote, NULL) && wrote == (DWORD)len;
    CloseHandle(h);
    return ok;
}

// Рендерит номер ячейки в BMP через те же GDI-функции, что и реальная печать.
// Рендерит номер ячейки в BMP через те же GDI-функции, что и реальная печать.
static BOOL demo_render_bmp(const wchar_t *text, const wchar_t *path, const Config *c) {
    const int dpi = 203;
    int w = (int)(43.0 / 25.4 * dpi + 0.5);   // 344
    int h = (int)(25.0 / 25.4 * dpi + 0.5);   // 200

    HDC hdc = surf_begin(w, h);
    if (!hdc) return FALSE;

    render_text_label(hdc, w, h, text, c, dpi);
    return demo_save_surface(path, w, h);
}


// Демо-рендер в BMP (единственный поддерживаемый формат).
static BOOL demo_file(const wchar_t *text, const wchar_t *path, const Config *c) {
    return demo_render_bmp(text, path, c);
}

// ============================================================
// Точка входа
// ============================================================

// Режим эмуляции: PRINTNUM_DRY_RUN=1 → печать не выполняется.
static BOOL is_dry_run(void) {
    wchar_t v[32];
    DWORD n = GetEnvironmentVariableW(L"PRINTNUM_DRY_RUN", v, 32);
    if (n == 0 || n > 31) return FALSE;
    // Приводим к нижнему регистру.
    for (DWORD i = 0; i < n && v[i]; i++)
        if (v[i] >= L'A' && v[i] <= L'Z') v[i] += 32;
    return seq(v, L"1") || seq(v, L"true") || seq(v, L"yes") || seq(v, L"on");
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR cmdline, int show) {
    (void)hInst; (void)hPrev; (void)show; (void)cmdline;

    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    static wchar_t arg_print[256], arg_demo_text[256], arg_demo_path[MAX_PATH];
    static wchar_t arg_qr_text[256], arg_qr_path[MAX_PATH];
    static wchar_t arg_cell_text[256], arg_cell_qr[256], arg_cell_path[MAX_PATH];
    static wchar_t arg_dump_text[256], arg_dump_qr[256], arg_dump_path[MAX_PATH];
    static wchar_t arg_dumpb_text[256], arg_dumpb_path[MAX_PATH];
    const wchar_t *print_arg = NULL;
    const wchar_t *demo_text = NULL, *demo_path = NULL;
    const wchar_t *qr_text = NULL, *qr_path = NULL;
    const wchar_t *cell_text = NULL, *cell_qr = NULL, *cell_path = NULL;
    const wchar_t *dump_text = NULL, *dump_qr = NULL, *dump_path = NULL;
    const wchar_t *dumpb_text = NULL, *dumpb_path = NULL;
    BOOL service_arg = FALSE;
    BOOL install_service_arg = FALSE;
    BOOL uninstall_service_arg = FALSE;

    if (argv) {
        for (int i = 1; i < argc; i++) {
            if (seq(argv[i], L"--print") && i + 1 < argc) {
                scpy(arg_print, 256, argv[++i]);
                print_arg = arg_print;
            } else if (seq(argv[i], L"--demo-file") && i + 2 < argc) {
                scpy(arg_demo_text, 256, argv[++i]);
                scpy(arg_demo_path, MAX_PATH, argv[++i]);
                demo_text = arg_demo_text;
                demo_path = arg_demo_path;
            } else if (seq(argv[i], L"--demo-qr") && i + 2 < argc) {
                scpy(arg_qr_text, 256, argv[++i]);
                scpy(arg_qr_path, MAX_PATH, argv[++i]);
                qr_text = arg_qr_text;
                qr_path = arg_qr_path;
            } else if (seq(argv[i], L"--service")) {
                service_arg = TRUE;
            } else if (seq(argv[i], L"--install-service")) {
                install_service_arg = TRUE;
            } else if (seq(argv[i], L"--uninstall-service")) {
                uninstall_service_arg = TRUE;
            } else if (seq(argv[i], L"--raw-dump") && i + 3 < argc) {
                scpy(arg_dump_text, 256, argv[++i]);   // номер ячейки/полки
                scpy(arg_dump_qr, 256, argv[++i]);     // ШК товара или "-"
                scpy(arg_dump_path, MAX_PATH, argv[++i]);
                dump_text = arg_dump_text;
                dump_qr = arg_dump_qr;
                dump_path = arg_dump_path;
            } else if (seq(argv[i], L"--raw-dump-barcode") && i + 2 < argc) {
                scpy(arg_dumpb_text, 256, argv[++i]);
                scpy(arg_dumpb_path, MAX_PATH, argv[++i]);
                dumpb_text = arg_dumpb_text;
                dumpb_path = arg_dumpb_path;
            } else if (seq(argv[i], L"--demo-cell-qr") && i + 3 < argc) {
                scpy(arg_cell_text, 256, argv[++i]);   // номер ячейки/полки
                scpy(arg_cell_qr, 256, argv[++i]);     // штрихкод товара
                scpy(arg_cell_path, MAX_PATH, argv[++i]);
                cell_text = arg_cell_text;
                cell_qr = arg_cell_qr;
                cell_path = arg_cell_path;
            }
        }
        LocalFree(argv);
    }

    if (install_service_arg) {
        BOOL ok = service_register(TRUE);
        log_line(ok ? L"--install-service: OK"
                    : L"--install-service: ОШИБКА (нужны права администратора?)");
        return ok ? 0 : 1;
    }
    if (uninstall_service_arg) {
        BOOL ok = service_unregister(TRUE);
        if (ok) uninstall_autostart();
        log_line(ok ? L"--uninstall-service: OK"
                    : L"--uninstall-service: ОШИБКА");
        return ok ? 0 : 1;
    }

    // cfg_load/лог нужны только CLI-режимам; для сервера/службы лог-путь
    // определяется внутри service_main (ProgramData) или после fallback (APPDATA).
    {
        BOOL has_cli = (print_arg != NULL) || (demo_text != NULL) ||
                       (qr_text != NULL) || (cell_text != NULL) ||
                       (dump_text != NULL) || (dumpb_text != NULL);
        if (has_cli) {
            cfg_load();
            log_line(L"===== PrintNum.exe запущен =====");
        }
    }

    // Дамп ESC/POS-потока в файл (проверка raw-печати без принтера).
    if ((dump_text && dump_path) || (dumpb_text && dumpb_path)) {
        ByteBuf buf;
        buf.p = NULL;
        buf.len = 0;
        buf.cap = 0;

        BOOL qr_label = dumpb_text != NULL;
        const wchar_t *dt = qr_label ? dumpb_text : dump_text;
        const wchar_t *dq = qr_label ? NULL : (seq(dump_qr, L"-") ? NULL : dump_qr);
        const wchar_t *dp = qr_label ? dumpb_path : dump_path;

        BOOL ok = escpos_build(dt, dq, qr_label, &g_cfg, &buf) &&
                  write_bin_file(dp, buf.p, buf.len);

        wchar_t m[MAX_PATH + 96];
        wchar_t num[32];
        itos(buf.len, num, 32);
        scpy(m, MAX_PATH + 96, ok ? L"ESC/POS поток сохранён (" : L"ОШИБКА raw-dump (");
        scat(m, MAX_PATH + 96, num);
        scat(m, MAX_PATH + 96, L" байт): ");
        scat(m, MAX_PATH + 96, dp);
        log_line(m);

        bb_free(&buf);
        return ok ? 0 : 1;
    }

    // Демо-режим: QR по бокам + значение по центру (последние 4 символа жирно).
    if (qr_text && qr_path) {
        if (demo_qr_label_render(qr_text, qr_path, &g_cfg)) {
            wchar_t m[MAX_PATH + 64];
            scpy(m, MAX_PATH + 64, L"QR-этикетка сохранена: ");
            scat(m, MAX_PATH + 64, qr_path);
            log_line(m);
            return 0;
        }
        log_line(L"ОШИБКА демо QR: не удалось сохранить файл");
        return 1;
    }

    // Демо-режим: номер ячейки + QR товара (тот же расклад, что в печати).
    if (cell_text && cell_qr && cell_path) {
        BOOL has_digit = FALSE, ok_chars = cell_text[0] != 0;
        for (int i = 0; cell_text[i] && ok_chars; i++) {
            wchar_t ch = cell_text[i];
            if (ch >= L'0' && ch <= L'9') has_digit = TRUE;
            else if (ch != L'-' && ch != L' ') ok_chars = FALSE;
        }
        if (!ok_chars || !has_digit) {
            log_line(L"ОТКАЗ демо (номер+QR): не номер ячейки");
            return 1;
        }
        if (demo_cell_qr_render(cell_text, cell_qr, cell_path, &g_cfg)) {
            wchar_t m[MAX_PATH + 64];
            scpy(m, MAX_PATH + 64, L"Этикетка «номер+QR» сохранена: ");
            scat(m, MAX_PATH + 64, cell_path);
            log_line(m);
            return 0;
        }
        log_line(L"ОШИБКА демо (номер+QR): не удалось сохранить файл");
        return 1;
    }

    // Демо-режим: отрисовать номер ячейки в BMP-файл без принтера.
    if (demo_text && demo_path) {
        BOOL has_digit = FALSE, ok_chars = demo_text[0] != 0;
        for (int i = 0; demo_text[i] && ok_chars; i++) {
            wchar_t ch = demo_text[i];
            if (ch >= L'0' && ch <= L'9') has_digit = TRUE;
            else if (ch != L'-' && ch != L' ') ok_chars = FALSE;
        }
        if (!ok_chars || !has_digit) {
            log_line(L"ОТКАЗ демо: не номер ячейки");
            return 1;
        }
        if (demo_file(demo_text, demo_path, &g_cfg)) {
            wchar_t m[MAX_PATH + 64];
            scpy(m, MAX_PATH + 64, L"Демо-этикетка сохранена: ");
            scat(m, MAX_PATH + 64, demo_path);
            log_line(m);
            return 0;
        }
        log_line(L"ОШИБКА демо: не удалось сохранить файл");
        return 1;
    }

    // Служба — режим по умолчанию (и единственный постоянный): графического
    // окна нет. Если процесс запущен SCM — уходим в ServiceMain через
    // StartServiceCtrlDispatcherW. При ручном запуске (двойной клик или
    // --service) диспетчер сразу возвращает ошибку 1063 — работаем как
    // обычный фоновый процесс, как раньше.
    if (!print_arg) {
        SERVICE_TABLE_ENTRYW table[2];
        table[0].lpServiceName = (LPWSTR)PN_SERVICE_NAME;
        table[0].lpServiceProc = service_main;
        table[1].lpServiceName = NULL;
        table[1].lpServiceProc = NULL;
        if (StartServiceCtrlDispatcherW(table)) return 0;

        g_is_service = FALSE;
        log_line(L"===== PrintNum.exe запущен =====");
        log_line(service_arg ? L"Режим: служба (--service, вручную)"
                             : L"Режим: служба (по умолчанию)");
        run_server();
        return 0;
    }

    if (print_arg) {
        // CLI: та же проверка — печатаем только номер ячейки.
        BOOL has_digit = FALSE;
        BOOL ok_chars = print_arg[0] != 0;
        for (int i = 0; print_arg[i] && ok_chars; i++) {
            wchar_t c = print_arg[i];
            if (c >= L'0' && c <= L'9') has_digit = TRUE;
            else if (c != L'-' && c != L' ') ok_chars = FALSE;
        }
        if (!ok_chars || !has_digit) {
            wchar_t m[320];
            scpy(m, 320, L"ОТКАЗ печати: не номер ячейки: ");
            scat(m, 320, print_arg);
            log_line(m);
            return 1;
        }
        if (is_dry_run()) return 0;
        LabelData d;
        prepare_label_data(print_arg, &g_cfg, &d);
        BOOL ok = g_cfg.printer[0] && print_text(print_arg, &g_cfg);
        return ok ? 0 : 1;
    }

    return 0;
}

/* ===== Мини-CRT: только то, что реально нужно, без msvcrt.dll ===== */
size_t my_strlen(const char *s) {
    const char *p = s;
    while (*p) p++;
    return (size_t)(p - s);
}
int my_strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}
void *my_memcpy(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n--) *d++ = *s++;
    return dst;
}
void *my_memset(void *dst, int c, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    while (n--) *d++ = (unsigned char)c;
    return dst;
}
/* Псевдонимы, чтобы линкер находил стандартные имена */
size_t strlen(const char *s)        { return my_strlen(s); }
int strcmp(const char *a, const char *b) { return my_strcmp(a, b); }
void *memcpy(void *d, const void *s, size_t n) { return my_memcpy(d, s, n); }
void *memset(void *d, int c, size_t n)         { return my_memset(d, c, n); }
