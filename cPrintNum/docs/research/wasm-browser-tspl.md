# Исследование: TSPL-движок в браузере (WebAssembly) + тонкий транспорт

Ветка: `research/wasm-browser-tspl` (эксперимент; **в `main` и релиз не идёт**).
Статус: **эксперимент выполнен и проверен** — гипотезы H1–H6 подтверждены
(подробные отчёты агентов и QC: `~/work/wasm-reports/`). Ветка смержена с
актуальным `main` (v2.6.2: нативная служба Windows, TSPL без точки).
Цель — проверить подход **B** из обсуждения:

> Вся логика этикетки (раскладка, QR, TSPL-байты, превью) считается в браузере
> (WASM-модуль из того же C-кода). Локальная служба остаётся только
> **транспортом**: принимает готовые байты и отдаёт их принтеру (USB/спулер/CUPS).
> Для отладки без службы расширение умеет сохранять `.tspl`-файл.

## 1. Что проверяем

| Гипотеза | Критерий успеха | Результат |
|---|---|---|
| H1: ядро `qr.c` + `canvas.c` + `tspl.c` + раскладка компилируются в WASM без ОС-зависимостей | `clang --target=wasm32 -nostdlib` собирает модуль без импортов (кроме памяти), размер ≤ 150 КБ | ✅ 49 134 Б, 0 импортов, 7 экспортов |
| H2: байты TSPL из WASM **побитово** совпадают с нативным `--tspl-dump` | 100% совпадение на матрице параметров (см. §5) | ✅ 223 кейса, 0 расхождений (TSPL+PBM+dims) |
| H3: WASM-модуль грузится в расширении (Chromium 109+) | `WebAssembly.instantiate` в popup/extension page; нужен `'wasm-unsafe-eval'` в CSP MV3 | ✅ проверено в Chromium 156 (headless, распакованное расширение) |
| H4: тонкий транспорт работает — **сделано** | `POST /print-raw` в `src/main.c`: тело = готовые байты → `transport_send_raw`; в `previewDir` кладётся `.bin`; лимит размера (262144); `running=false` → 503 | ✅ + `400 empty`/`400 too large`/`411` без `Content-Length` |
| H5: генерация файла в расширении | popup: «Скачать .tspl» отдаёт файл, совпадающий с `--tspl-dump`; работает при выключенной службе | ✅ скачанные `.tspl`/`.pbm` == native байт-в-байт |
| H6: нативный сервер не сломан | `test_core`, `smoke_tspl.sh`, `build_*.sh` — зелёные | ✅ `/print-number`, `/print-barcode` байт-в-байт как в `main` |

## 2. Архитектура эксперимента

```
extension (Chromium 109+)
├── popup → «QR-этикетка ii»: текст/QR (и др. панели)
│   ├── printnum_engine.wasm  ← собирается из cPrintNum/src/{qr,canvas,tspl,label}.c
│   ├── engine.ts: buildTspl(params) → {tspl: Uint8Array, pbm: Uint8Array, w, h}
│   ├── «Скачать .tspl»  (без службы; файл можно отдать принтеру вручную)
│   └── «Отправить в службу» → POST /print-raw (тело = tspl-байты)
│
└── локальный агент (опционально): src/main.c
    └── POST /print-raw → transport_send_raw(c->printer, body)  (USB/спулер/CUPS)
        + previewDir/label_<tick>.bin (отладка без принтера)
```

Почему так: движок один (C), превью и печать считаются одним кодом
(исчезает дублирование `qrLabel.ts`), служба не знает про TSPL-раскладку —
только «отправь байты». Это же снимает большую часть P1-1 (два сервера):
GDI-служба и TSPL-служба становятся не нужны для генерации.

## 3. План реализации

### 3.1. Выделить переносимый движок (C) — `src/label.c`, `src/label.h`

Из `src/main.c` выносятся (без ОС-зависимостей, без файлового I/O):
`prepare_tspl_label_text`, `draw_tspl_header`, `tspl_font_cell`,
`tspl_font_is_native`, `build_number_label`, `build_barcode_label`,
`make_tspl_options`, `paper_to_px`, `LabelInfo`, нужные хелперы
(`all_digits_str`, `count_digits`, `parse_paper`, …) и параметры раскладки
(подмножество `Config`).

Публичный API (контракт для WASM и нативного кода):

```c
/* label.h */
typedef struct {
    const char *paper;        /* "43*25" */
    const char *text;         /* "163-1" */
    const char *qr;           /* "ii..." | NULL */
    int id_num, end_line, hybrid;
    int checker; long checker_mm_x10;
    int outline; long outline_mm_x100;
    long expand;
    int qr_with_number; long qr_module_px;
    long label_gap_mm_x10;
    const char *tspl_font;    /* "raster" | "7" ... */
} PnLabelParams;              /* 1:1 нужные поля Config; main.c заполняет из Config */

typedef struct {
    uint8_t *tspl; size_t tspl_len;
    uint8_t *pbm;  size_t pbm_len;   /* NULL/0, если want_pbm == 0 */
    int width_px, height_px;
} PnLabelResult;

/* Строит этикетку: TSPL-джоб (+ PBM, если запрошен). 0 = ok, -1 = ошибка.
 * Память результата освобождается pn_label_result_free(). */
int pn_label_build(const PnLabelParams *p, int want_pbm, PnLabelResult *out);
void pn_label_result_free(PnLabelResult *r);
```

`build_*_label` в `main.c` остаются как тонкие обёртки над `pn_label_build`
(чтобы `save_preview_label`/`print_label_canvas` не меняли поведение).

### 3.2. Сборка WASM — `wasm/build_wasm.sh` + `wasm/runtime.c`

- Компилятор: `clang --target=wasm32 -nostdlib -O2 -Wl,--no-entry -Wl,--export-dynamic`
  (в окружении ставится `clang` + `lld`; версия Debian 14+).
- Свой мини-рантайм (`memcpy`, `memset`, `memmove`, `malloc`, `free`, `realloc`):
  bump-аллокатор с free-list поверх линейной памяти, без импортов.
- Файловые функции (`canvas_save_pbm`, `tspl_save_file`) в WASM-сборку не входят
  (`#ifndef PN_WASM`).
- Экспорт: `pn_alloc`, `pn_free`, `pn_label_build` (структуры кладутся в
  линейную память JS-глюком) + `pn_version`.
- JS-глюк: `extension/src/engine/engine.ts` — загрузка `.wasm` через
  `fetch(chrome.runtime.getURL(...))` или инлайн base64; методы
  `buildLabel(params) → {tspl, pbm, width, height}`.
- CSP: в `wxt.config.ts` добавить `'wasm-unsafe-eval'` в
  `content_security_policy.extension_pages`.

### 3.3. Тонкий транспорт — `POST /print-raw` в `src/main.c` (сделано, W4)

- Маршрут `POST /print-raw` в `handle_request` (рядом с `/print-number` и
  `/print-barcode`). Тело — сырые байты принтера; `Content-Type: application/octet-stream`
  не проверяется строго (байты читаются как есть).
- Лимит тела: `PN_RAW_MAX` = **262144** байта. `read_request` читает заголовки
  как раньше, а для `/print-raw` тело складывается в отдельный статический
  буфер `g_raw_buf[PN_RAW_MAX]` (может быть больше `BODY_MAX` = 8192; существующие
  маршруты не затронуты). При `Content-Length > PN_RAW_MAX` тело ограниченно
  дочитывается/отбрасывается, эндпоинт отвечает `400 too large`.
- Проверки и ответы (текстом, `send_text`; CORS как у остальных):
  - `running=false` → `503 stopped` (тело не обрабатывается);
  - тело больше лимита → `400 too large`;
  - тело пустое (`len == 0`) → `400 empty`;
  - задан `previewDir` → байты без изменений пишутся в
    `<previewDir>/label_<tick>.bin` (`next_tick()` — монотонный тик в мс),
    ответ `200 OK` (без обращения к принтеру); при ошибке записи — `500 preview failed`;
  - иначе `transport_send_raw(c->printer, body, len)` → `200 OK` или
    `500 print failed`.
- Авторизация/ CORS — как у остальных эндпоинтов (**в рамках эксперимента не
  меняем**, P0-1 остаётся в плане).
- В `printnum-win7.c` (GDI-служба) **не добавляем** — вне рамок эксперимента.
- Проверка: `tests/smoke_tspl.sh` (блок `/print-raw`): тело `out.tspl` → `200 OK`
  и `cmp` с `label_*.bin`; пустое тело → `400 empty`; тело 262145 байт →
  `400 too large`; `running=false` → `503 stopped` с возвратом `running=true`;
  без `previewDir` (stub-транспорт) → `200 OK` и `cmp` с `sent.bin`.

### 3.4. Расширение — QR-этикетка ii через WASM (панель-эксперимент удалена)

По итогам проверки на реальном ПК: BT SPP на компьютере не поднялся (COM-порт
не появился/не соединился), поэтому Web Serial (`serialTransport.ts`) и
план Web Bluetooth убраны. Отдельная панель «TSPL-движок (WASM, исследование)»
(`WasmPanel.tsx`) удалена, а её возможности переехали в штатную панель
**«QR-этикетка ii»**:

- `src/entrypoints/popup/BarcodeGenerator.tsx`: этикетка `[QR] ii… [QR]`
  строится в браузере WASM-движком `buildBarcode()` (`engine.ts`), превью —
  точный PBM-растр из движка (canvas) вместо SVG-дубликата `qrLabel.ts`
  (файл удалён); дебаунс 180 мс, ленивая загрузка wasm; валидация текста —
  `validateQrText` (только ASCII 32–126);
- «Печать через PrintNum» → готовые TSPL-байты уходят в службу
  `POST /print-raw` (служба — только транспорт); при `404/501` (GDI-служба
  без `/print-raw`) показывается подсказка про TSPL-сборку;
- «Печать из браузера» → окно `window.print()` с PNG-растром из того же PBM
  (размер страницы в мм по `paper`);
- `src/utils/printTransport.ts`: `sendRawTspl(bytes)` (POST /print-raw с
  таймаутом и `status` в ошибке), `downloadTsplFile`, `parsePbm`,
  `validateCellText`/`validateQrText`;
- существующая автопечать/настройки не менялись.

Проверено в Chromium 156 (headless, распакованное расширение):
панель «QR-этикетка ii» строит превью 344×200 (TSPL 8686 Б, PBM 8611 Б) для
`ii19382868529`, «Печать через PrintNum» → `label_*.bin` в `previewDir`
**байт-в-байт совпадает** с нативным `wasm/native_barcode_dump`
(`pn_barcode_build`), не-ASCII ввод отклоняется, JS-исключений 0.

## 4. Что НЕ входит в эксперимент

- WebUSB / Web Serial / Web Bluetooth — отложено: BT SPP на тестовом ПК не
  поднялся (COM-порт не соединился); при необходимости вернёмся к native
  `serial:COMx` в службе или к BLE GATT на реальном принтере.
- Изменения в `release.yml`/`ci.yml`/`main` (слияние ветки — отдельное решение).
- Исправление P0-1 (CORS/Origin-токен) — в плане улучшений.
- GDI-служба `printnum-win7.c`.

## 5. План тестов работоспособности

### T1. Нативный регресс (обязателен после рефакторинга)
```bash
cd cPrintNum
gcc -O2 -Wall -Wextra -Werror -Isrc src/qr.c src/canvas.c src/tspl.c src/label.c tests/test_core.c -o /tmp/test_core && /tmp/test_core
sh tests/smoke_tspl.sh
```

### T2. Побитовая сверка WASM ↔ native (`tests/wasm_parity.mjs`)
Матрица параметров (генерируется скриптом, ~30–60 кейсов):
- Ячейки: `163-1`, `1`, `12`, `9999`, `5-3`, `1-22`; полка `-88`;
- QR: есть/нет; 17–21 модуль; `qrModulePx` 0/2/3/4;
- Бумага: `43*25`, `30*20`, `58*40`, `100*150`;
- `tsplFont`: `raster`, `7`; `idNum`/`endLine`/`hybrid` true/false;
- `checker` true/false, `outline` true/false, `expand` 0/500;
- Некорректный ввод: несуществующая бумага → ошибка (−1) и там, и там;
  `''`, `'12345'`, пустой QR — **известный пробел**: движок/CLI формат не
  проверяют (валидация живёт в HTTP-обработчиках `main.c`), harness проверяет
  паритет native↔WASM, а исследовательская панель валидирует ввод сама
  (`validateCellText`/`validateQrText`).
Для каждого кейса: native `./dist/printnum-linux --tspl-dump text qr out.tspl`
(или `cli_tspl_dump` c `PN_*`-параметрами) и WASM `buildLabel(params)` →
`cmp` байтов TSPL и PBM. Ожидание: 0 расхождений.

### T3. Загрузка модуля (Node = V8, тот же движок, что Chromium)
```bash
node cPrintNum/tests/wasm_load.mjs   # instantiate + 50 вызовов (+5 прогрев): память стабилизируется на 4 страницах
```

### T4. Тонкий транспорт (`smoke_tspl.sh` + новые проверки)
- `POST /print-raw` с валидными байтами → `200 OK`, в `previewDir` появился `.bin`, совпадающий с отправленным;
- пустое тело → `400 empty`; тело > лимита → `400 too large`;
- без `Content-Length` → `411 length required` (не усекать молча);
- `running=false` → `503 stopped`;
- без `previewDir` и без принтера → `500 print failed` (на stub-транспорте: `200 OK`).

### T5. Расширение
```bash
cd cPrintNum/extension
npm run format:check && npm run compile && npm run build
node --test tests/printTransport.test.mjs   # 9 тестов: parsePbm, sendRawTspl, валидация ввода
```
- В `output/chrome-mv3` есть `printnum_engine.wasm` и он указан в манифесте/CSP;
- ручная проверка (или e2e в Chromium, если он есть в окружении):
  popup → «Исследование» → сгенерировать → «Скачать .tspl» (служба выключена) →
  файл совпадает с native `--tspl-dump`; затем включить службу с `previewDir` →
  «Отправить в службу» → в `previewDir` появился `.bin`, равный скачанному `.tspl`.

### T6. Ограничения среды тестирования (честно)
- В этом окружении: Debian ARMv7, `clang 14` + `wasm-ld`, Node 22.23,
  Chromium 156 (headless, e2e расширения выполнен), но реального принтера нет —
  транспорт проверяется через stub/previewDir; физическая печать — на стороне
  пользователя. Windows/macOS-сборки и Chrome 109 конкретно не запускались
  (WASM-генерация от ОС не зависит).
- Windows 7/10/11 Spooler-транспорт под `/print-raw` тестируется в CI/локально
  владельцем; WASM-генерация от ОС не зависит.

## 6. Риски эксперимента

| Риск | Митигация |
|---|---|
| `clang --target=wasm32` без wasi-sysroot: нет libc | свой мини-рантайм (malloc/memcpy) в `wasm/runtime.c`; проверить `wasm-objdump -x` — ноль импортов |
| Различия float-арифметики native (ARMv7) ≠ wasm | сравнение байтов TSPL/PBM на матрице; при расхождении — целочисленные формулы (в движке уже в основном целочисленные) |
| `'wasm-unsafe-eval'` в MV3 | Chrome 102+ (у нас минимум 109) — допустимо; проверить сборку манифеста |
| Размер `.wasm` в пакете расширения | ориентир ≤ 150 КБ; WXT/Vite кладёт ассет как есть |
| Память: malloc без free в WASM | free-list + тест повторных вызовов (T3) |
| `POST /print-raw` — ещё одна дыра без auth | в эксперименте не выключаем P0-1 из плана; эндпоинт задокументирован как research |

## 7. Итоги и отчёты

| Что | Где |
|---|---|
| Отчёты исполнителей (W1 движок, W2 WASM, W3 расширение, W4 `/print-raw`) | `~/work/wasm-reports/w1-engine.md` … `w4-print-raw.md` |
| Итерации: exp.1 — WASM+панель; exp.2 — Web Serial (SPP); exp.3 — QR-этикетка ii через WASM, панель/Web Serial убраны | теги `v2.6.3-wasm-exp.1/.2/.3` |
| Независимая проверка (QC): H1–H6, e2e в Chromium, чек-лист ручной проверки | `~/work/wasm-reports/qc-review.md` |
| Итоговая сводка | `~/work/wasm-reports/RESULT.md` |

Кратко: движок этикетки теперь один (`src/label.c`), WASM-модуль собирается без
импортов и даёт байт-в-байт те же TSPL/PBM, что нативный сервер; расширение умеет
генерировать `.tspl/.pbm` без службы, а служба получила тонкий `POST /print-raw`.
Известные ограничения: реальный принтер и Windows/macOS-сборки не проверялись,
`/print-raw` без авторизации (P0-1 вне рамок эксперимента), формат ячейки/QR
валидируется в HTTP-слое и панели, но не в `pn_label_build`.
