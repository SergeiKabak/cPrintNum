# PrintNum — база знаний проекта

> Единый источник правды по проекту для людей и ИИ-агентов.
> Объединяет прежний `README.md` (C-служба) и `extension/README.md` (браузерное
> расширение). Всё, что описано ниже, проверено по исходникам и по живому
> прогону службы под Wine (`./wine-ctl.sh test` → `27 passed, 0 failed`).

**Что это:** два компонента, которые работают только вместе.

1. **Сервер** — две реализации с общим HTTP-контрактом на `127.0.0.1:5000`:
   - **GDI/ESC-POS служба** — `printnum-win7.c` → `printnum-win7.exe`. Один файл,
     без CRT, печать этикеток через Win32 GDI + Spooler или RAW ESC/POS.
     Целевая ОС — **Windows 7 SP1 x64** (Win10/11 тоже работают).
   - **TSPL-служба (кроссплатформенная)** — `src/` (`main.c`, `qr.c`, `canvas.c`,
     `tspl.c`, `transport_{win,mac,linux}.c`) → `dist/printnum-win7.exe`,
     `dist/printnum-mac`, `dist/printnum-linux`. Печать по TSPL (BITMAP/PRINT) через
     спулер/CUPS/USB; см. §3.16–3.17 и [`docs/platform-matrix.md`](./docs/platform-matrix.md).
2. **Клиент** — браузерное расширение Chromium (`extension/`, WXT + Preact + TS).
   Живёт на `https://turbo-pvz.ozon.ru/*`, ловит номера ячеек/полок и отправляет
   их в сервер по HTTP.

Без запущенного сервера расширение печатать не может (в popup горит
«Печать не активна»), без расширения сервер печатает только по `curl`/CLI.

```
Ozon (turbo-pvz.ozon.ru)
  ├─ XHR/fetch ответы ──► pageHook (MAIN) ─┐
  ├─ DOM приёмки ──────────────────────┐  │
  └─ кнопка «копировать» ШК ──┐        │  │
                              ▼        ▼  ▼
                    content scripts (ISOLATED) / popup
                              │  chrome.runtime.sendMessage
                              ▼
                    background.js (service worker)
                              │  fetch http://127.0.0.1:5000/...
                              ▼
   GDI-служба (Windows)       ── GDI/Spooler ──► принтер этикеток 43×25 мм
   TSPL-служба (Win/macOS/Linux) ── spooler/CUPS/USB ──► принтер этикеток
```

---

> 📋 Текущий статус и план (2.6.2), бэклог и известные проблемы — в
> [`docs/status-and-roadmap.md`](./docs/status-and-roadmap.md). Матрица платформ —
> [`docs/platform-matrix.md`](./docs/platform-matrix.md), правила разработки и
> обязательные проверки — [`docs/development-rules.md`](./docs/development-rules.md).

## Содержание

- [1. Быстрый старт](#1-быстрый-старт)
- [2. Карта репозитория](#2-карта-репозитория)
- [3. Сервер (C-служба)](#3-сервер-c-служба)
- [4. Клиент (расширение)](#4-клиент-расширение)
- [5. Связь сервер ↔ клиент](#5-связь-сервер--клиент)
- [6. Инварианты и подводные камни](#6-инварианты-и-подводные-камни)
- [7. Рецепты изменений](#7-рецепты-изменений)
- [8. Проверка и тесты](#8-проверка-и-тесты)
- [9. История, устаревшее, мёртвый код](#9-история-устаревшее-мёртвый-код)
- [10. Глоссарий](#10-глоссарий)

---

## 1. Быстрый старт

### 1.1. Пользователь Windows (GDI)

1. Распаковать `dist/PrintNum-<версия>-windows.zip` в любую папку, например
   `C:\PrintNum\`. Внутри папка `PrintNum/`: **расширение** в `extension/`
   (`manifest.json`, `background.js`, `content-scripts/`, `chunks/`, `assets/`,
   `icon/`), **приложение** рядом (`printnum-win7.exe`,
   `config.json`, `install.ps1`, `update-extension.ps1`, `README.txt`).
2. Запустить `printnum-win7.exe` — сразу служба (режим по умолчанию, флаг
   `--service` не обязателен): HTTP-сервер `127.0.0.1:5000`, без окон и
   консоли. Графического интерфейса нет. Лог: `%APPDATA%\PrintNum\log.txt`.
3. Установить расширение: Chrome Web Store **или** из того же архива —
   `chrome://extensions` → «Режим разработчика» → «Загрузить распакованное» →
   выбрать **эту же папку** (manifest.json в её корне). Перезагрузить
   открытые вкладки Ozon. В репозитории сборка расширения лежит в
   `extension/output/chrome-mv3`.
4. В popup расширения: «Настройки печати» → выбрать принтер и размер этикетки
   (по умолчанию `43*25`). Шахматка, обводка и «QR товара рядом с номером»
   включены по умолчанию — при необходимости выключаются там же.
5. В драйвере принтера **вручную задать тот же размер бумаги**, иначе этикетка
   печатается пустой/смещённой.
6. Если браузер всё же спросит разрешение на доступ к локальной сети
   (адрес `127.0.0.1`) — разрешить. В `host_permissions` манифеста указан
   `http://127.0.0.1/*` (см. §4.2), в Chrome 109+ это штатный доступ без промпта;
   `localhost` в манифесте намеренно нет (на macOS его занимает AirPlay).

### 1.2. Пользователь macOS/Linux (TSPL)

1. Взять `printnum-tspl-<версия>-macos` / `printnum-tspl-<версия>-linux` из
   Releases или собрать: `./build_mac.sh` (Xcode CLT) / `./build_linux.sh`
   (gcc + `libusb-1.0-0-dev`). Для доступа к USB на Linux без root нужно
   udev-правило (`SUBSYSTEM=="usb", ATTRS{bInterfaceClass}=="07", TAG+="uaccess"`).
2. Запустить бинарник — служба на `127.0.0.1:5000` (флаг `--service` не
   обязателен). Проверка: `curl -s http://127.0.0.1:5000/`. Лог —
   `<каталог конфига>/log.txt`.
3. Выбрать принтер: `./dist/printnum-mac --list-printers` (или
   `./dist/printnum-linux --list-printers`) → `printer` в popup или
   `POST /config {"printer":"...","paper":"43*25"}`. На macOS принтер может
   быть CUPS-очередью (`cups:…`) или USB-устройством (`usb:…`), см. §3.17.
4. Загрузить то же расширение (`printnum-extension-<версия>.zip`).
5. Автозагрузка: `POST /service/install` — на macOS LaunchAgent
   (`~/Library/LaunchAgents/com.printnum.service.plist`, после входа
   пользователя); на Linux — заглушка (`{"ok": true}`, ничего не ставит,
   см. §3.16). Автообновление расширения `POST /update/extension` работает на
   macOS и Linux.
6. Проверка без принтера: `--tspl-dump <text> <qr|-> out.tspl`,
   `--pbm <text> <qr|-> out.pbm`, `previewDir` → PBM.
7. Конфиг: macOS `~/Library/Application Support/PrintNum`, Linux
   `~/.config/PrintNum`; переопределяется `PRINTNUM_CONFIG_DIR`.

### 1.3. Разработчик (сборка под все ОС)

```bash
# сервер GDI (Windows 7 x64, кросс-компиляция)
brew install mingw-w64
./build.sh                      # exe + сборка расширения + dist/*.zip
SKIP_EXTENSION=1 ./build.sh     # только exe (если нет Node.js)

# живой прогон GDI-службы под Wine
./wine-ctl.sh start             # сборка (если нужно) + запуск в фоне
./wine-ctl.sh test              # smoke-тест всех эндпоинтов (27 проверок)
./wine-ctl.sh logs | stop | reset | restart

# сервер TSPL (нативно под текущую ОС)
./build_mac.sh                  # macOS → dist/printnum-mac
./build_linux.sh                # Linux (libusb-1.0-0-dev) → dist/printnum-linux
CC=x86_64-w64-mingw32-gcc ./build_win.sh   # Windows → dist/printnum-win7.exe

# TSPL: юнит-тест ядра + smoke CLI/HTTP (Linux/macOS)
gcc -O2 -Wall -Wextra -Werror -Isrc src/qr.c src/canvas.c src/tspl.c tests/test_core.c -o /tmp/test_core && /tmp/test_core
sh tests/smoke_tspl.sh

# CLI без принтера
./dist/printnum-mac --tspl-dump "163-1" "ii19382868529" out.tspl
./dist/printnum-mac --pbm "163-1" "ii19382868529" out.pbm

# клиент
cd extension
npm install                     # или pnpm install
npm run dev                     # WXT: output/chrome-mv3 + браузер
npm run compile                 # tsc --noEmit (сейчас проходит без ошибок)
npm run build                   # production-сборка
npm run zip                     # output/chrome-mv3.zip
```

Порт: сервер слушает **жёстко 5000** (`DEFAULT_PORT` в C), расширение берёт
порт из `VITE_PRINTNUM_PORT` **на этапе сборки** (`.env`, по умолчанию 5000).
Если менять порт — менять в двух местах и пересобирать расширение.

Обязательный минимум проверок перед PR и правила добавления функционала — в
[`docs/development-rules.md`](./docs/development-rules.md).

---

## 2. Карта репозитория

```
cPrintNum/
├── printnum-win7.c          # GDI/ESC-POS служба (Windows): HTTP, конфиг, GDI+RAW-печать, QR (5153 строки)
├── src/                     # кроссплатформенный TSPL-движок (см. §3.16)
│   ├── main.c
│   ├── qr.c / qr.h
│   ├── canvas.c / canvas.h
│   ├── tspl.c / tspl.h
│   └── transport.h + transport_{win,mac,linux}.c
├── build.sh                 # GDI exe (MinGW) + сборка расширения + единый zip
├── build_win.sh             # Windows TSPL exe → dist/printnum-win7.exe
├── build_mac.sh             # macOS TSPL → dist/printnum-mac
├── build_linux.sh           # Linux TSPL (libusb) → dist/printnum-linux
├── wine-ctl.sh              # запуск/остановка/логи/smoke-тест GDI-службы под Wine
├── tests/                   # test_core.c, test_transport_stub.c, smoke_tspl.sh
├── scripts/                 # install.ps1, update-extension.ps1, release.sh
├── config.json              # рабочий конфиг для сборки (копируется в dist/)
├── dist/                    # printnum-win7.exe (GDI и TSPL) + config.json + PrintNum-<ver>-windows.zip
│                            # + printnum-mac/printnum-linux (после build_*);
│                            # release/ — тот же архив + extension-only zip + update-extension.ps1 + SHA256SUMS
├── printnum-win7.exe        # артефакт сборки GDI: служба (подсистема Windows)
├── (демо-BMP не хранятся в репозитории: генерируются через --demo-*)
├── (compile_commands.json в .gitignore — при необходимости генерируется
│    локально через `compiledb make`; в репозитории его нет)
├── docs/                    # features.md, status-and-roadmap.md, development-rules.md,
│                            # platform-matrix.md, privacy.md, edge-store-listing.md,
│                            # заметки по API Ozon (ozon-api-notes.txt)
├── .cache/clangd/index/     # локальный кэш clangd — не трогать, не коммитить
├── .DS_Store                # мусор macOS
├── extension/               # КЛИЕНТ: WXT-расширение (см. §4)
└── README.md                # этот файл
```

### 2.1. `extension/` — подробно

```
extension/
├── public/                  # статика → копируется в output как есть
│   └── icon/                # 16/32/48/96/128.png → manifest.icons
│                            # ВАЖНО: WXT ищет publicDir в КОРНЕ проекта
│                            # (public), а не в src/public
├── src/
│   ├── entrypoints/         # точки входа WXT (файл = артефакт, см. §4.3)
│   │   ├── background.ts            # service worker: очередь печати, инъекция pageHook
│   │   ├── sendPrintNum.content.ts  # document_start: DOM-наблюдатель + приём postMessage
│   │   ├── pageHook.unlisted.ts     # MAIN-world: перехват XHR/fetch (номер из ответа, ШК из запроса)
│   │   ├── labelCopy.content.ts     # «копировать» ШК → chrome.storage
│   │   ├── hotkeyToggle.content.ts  # Ctrl+O — выкл/вкл печать + тост
│   │   ├── debtorWatch.content.ts   # сверка clientId с базой должников + тост
│   │   └── popup/                   # окно расширения
│   │       ├── index.html           # точка входа popup (link на ~/assets/main.css)
│   │       ├── main.tsx             # render(<App/>, #root)
│   │       ├── App.tsx              # 7 компонентов: UpdateBanner, StatusPrinting, PrintSettingsPanel, AutoPrintPanel, RulesPanel, DebtorsPanel, BarcodeGenerator
│   │       ├── statusPrinting.tsx   # GET / → «Печать активна/не активна»
│   │       ├── PrintSettingsPanel.tsx # GET/POST /config, /papers, /listPrinters, /service*
│   │       ├── AutoPrintPanel.tsx   # режим автопечати в chrome.storage (autoPrint)
│   │       ├── RulesPanel.tsx       # правила перехвата: статус, rules.json, импорт, песочница, захват
│   │       ├── DebtorsPanel.tsx     # база должников: CRUD + импорт/экспорт JSON
│   │       └── BarcodeGenerator.tsx # превью QR-этикетки + печать (HTTP / browser)
│   ├── utils/
│   │   ├── api.ts               # HTTP-клиент сервера + тип PrintSettings
│   │   ├── autoPrint.ts         # обработка события печати в background
│   │   ├── autoPrintSettings.ts # ключи storage, дефолты, нормализация, типы
│   │   ├── ozonRules.ts         # декларативные правила перехвата (DEFAULT_RULES + evaluateRules)
│   │   ├── rulesStore.ts        # загрузка rules.json, кэш/TTL, валидация (background)
│   │   ├── ozonPlacements.ts    # обёртка: normalizePlacement, parsePlacement, isInterestingUrl
│   │   ├── ozonSessions.ts      # разбор /giveout/Sessions → пары clientId ↔ отправление
│   │   ├── debtors.ts           # локальная база должников (chrome.storage)
│   │   ├── toast.ts             # плашка в правом верхнем углу
│   │   ├── constants.ts         # SELECTORS (3 шт.), regex ячейки/ШК, путь приёмки
│   │   ├── printTransport.ts    # WASM→служба: POST /print-raw, PBM-парсер, валидация
│   │   ├── engine/engine.ts     # загрузка printnum_engine.wasm + buildLabel/buildBarcode
│   │   ├── observer.ts          # подписка на смену URL + observe(document.body)
│   │   ├── giveoutGuard.ts      # блокировка кнопок выдачи должнику (disabled + перехват клика)
│   │   ├── updateCheck.ts       # проверка latest.json, версии, баннер обновления
│   │   └── scannerSimulator.ts  # dev-эмулятор сканера (в prod вырезается)
│   ├── components/preact/button.tsx # единственный UI-компонент (кнопка)
│   ├── hooks/useStorageValue.ts # одиночное значение в chrome.storage (AutoPrintPanel)
│   ├── lib/utils.ts             # cn() = clsx + tailwind-merge
│   └── assets/main.css          # Tailwind + CSS-переменные темы (подключён в popup)
├── output/chrome-mv3/       # ГОТОВОЕ расширение (production-сборка WXT):
│                            #   manifest.json, background.js, pageHook.js,
│                            #   content-scripts/{sendPrintNum,labelCopy}.js,
│                            #   popup.html, chunks/, assets/, icon/
│                            # именно ЭТА папка грузится как unpacked extension
│                            # и именно её содержимое попадает в dist-архив;
│                            # `npm run zip` дополнительно делает output/chrome-mv3.zip
├── .wxt/                    # сгенерированные типы WXT (wxt prepare), не редактировать
├── example.html             # сохранённая страница Ozon (дамп, в .gitignore)
├── example_files/           # CSS/JS-ассеты того дампа (в .gitignore)
├── node_modules/            # зависимости
├── wxt.config.ts            # filterEntrypoints, manifest, outDir, vite (preact alias)
├── package.json             # v2.6.2, скрипты dev/build/compile/zip
├── package-lock.json        # npm (pnpm-lock.yaml удалён — один пакетный менеджер)
├── tsconfig.json            # strict, preact jsx, алиасы @ ~ @@ ~~
├── tailwind.config.js       # rem→px через postcss-rem-to-px (popup в px)
├── postcss.config.js        # tailwind + rem-to-px + autoprefixer
├── .env.example             # VITE_PRINTNUM_PORT=5000
├── .gitignore               # node_modules, output, .wxt, example.html, example_files
└── README.md                # после объединения — короткая ссылка на этот файл
```

Всего в `extension/src/` — 35 файлов; всё, что не достижимо из семи
`INCLUDED_ENTRYPOINTS`, удалено (см. §4.14 и §9).

### 2.2. Состояние git

- Git-корень — родительская папка репозитория (`ghrel/`), проект целиком в
  `cPrintNum/`.
- Старые пути (`src-printnum/`, `extension/`, `docs/`, `amvera/`, `dist-*`)
  удалены из дерева, но доступны в истории.
- `.gitignore` родителя игнорирует `*.exe`, `node_modules`, `dist`, `.env`.
- Текущая версия — **2.6.2** (`extension/package.json`, `docs/latest.json`, тег `v2.6.2`).

---

## 3. Сервер (C-служба)

### 3.1. Сборка

`build.sh` собирает один exe из одного исходника:

| Артефакт | Флаги | Назначение |
|---|---|---|
| `printnum-win7.exe` | `-mwindows` | подсистема Windows: ни окна, ни консоли; служба (GUI нет) |

Общие флаги:

```bash
x86_64-w64-mingw32-gcc -municode -O2 -s -Wall -static \
  -nostdlib -e wWinMain -ffreestanding -fno-builtin \
  -ffunction-sections -Wl,--gc-sections \
  printnum-win7.c -o printnum-win7.exe \
  -lgcc -lkernel32 -luser32 -lgdi32 -lwinspool -lws2_32 -lshell32
```

`build.sh` после сборки проверяет отсутствие `api-ms-win-crt*` в импортах,
собирает расширение и пакует **один** архив — `dist/PrintNum-<версия>-windows.zip`,
он же уходит в GitHub Releases:

```
PrintNum-<версия>-windows.zip
└── PrintNum/
    ├── extension/         ← manifest.json внутри extension/
    │   ├── manifest.json
    │   ├── background.js
    │   └── content-scripts/  chunks/  assets/  icon/
    ├── printnum-win7.exe  ← служба
    ├── config.json
    ├── install.ps1        ← автоустановка
    ├── update-extension.ps1  ← автообновление расширения (вызывается службой)
    └── README.txt
```

`scripts/release.sh` ничего не переупаковывает: копирует этот архив в
`dist/release/`, добавляет `extension`-only zip, exe по отдельности,
`install.ps1`/`update-extension.ps1` и `SHA256SUMS.txt`.

Почему так: распаковал один раз — запускаешь exe и **эту же папку** грузишь
как unpacked extension (`chrome://extensions` → «Загрузить распакованное»).
`build.sh` делает только единый архив; отдельный `printnum-extension-<ver>.zip`
собирает `scripts/release.sh` (см. §4.18).

> `extension/output/chrome-mv3` — это и есть **папка готового расширения**
> (production-сборка WXT). Её содержимое `build.sh` кладёт в корень архива.
> Для Chrome Web Store нужен архив **без** `.exe`: `cd extension && npm run zip`
> → `extension/output/printnum-<версия>-chrome.zip` (manifest в корне).
>
> ⚠️ `npm run dev` пишет в ту же папку **dev**-сборку (с эмулятором сканера).
> `./build.sh` пересобирает production, но если запускали только `npm run dev`,
> в архив попадёт dev-версия — перед релизом делайте `npm run build`.

Порядок в `build.sh`: exe → расширение → упаковка.

- Расширение собирается через `npm run build` (WXT), если есть
  `extension/node_modules` и `npm`. Если npm нет — используется готовая
  сборка `extension/output/chrome-mv3` (с предупреждением).
- Совсем без сборки расширения скрипт падает с подсказкой, чтобы релизный
  архив не остался без расширения. Собрать только exe:
  `SKIP_EXTENSION=1 ./build.sh` (архив будет без файлов расширения).
- Версия расширения в логе берётся из `output/chrome-mv3/manifest.json`.
- `.DS_Store`/`__MACOSX` в архивы не попадают.

**Не использовать `-fdata-sections`**: множество static-буферов в отдельных
секциях раздувает PE из-за выравнивания.

### 3.2. Почему без CRT и что это значит для правок

`-nostdlib -e wWinMain` → нельзя вызывать `malloc/free`, `printf`, `strlen`,
`swprintf`, `qsort` и т.п. В конце файла определены `strlen`, `strcmp`,
`memcpy`, `memset` (псевдонимы `my_*`). Свои утилиты wide-строк:
`slen/scpy/scat/seq/sascii/sstr/stoi/itos`, память — `HeapAlloc/HeapFree`,
форматирование — `wsprintfW/wsprintfA` из user32.

### 3.3. Карта файла `printnum-win7.c`

| Строки | Секция |
|---|---|
| 1–44 | шапка: контракт API, пути, команда сборки; `DEFAULT_PORT 5000`, `MAX_PAPERS 16`, `JSON_MAX 8192`, `BODY_MAX 4096` |
| 45–236 | мини-утилиты wide-строк, UTF-8↔UTF-16, JSON-escape, `Config` |
| 237–367 | `cfg_defaults`, `app_dir`/`cfg_path` (`%APPDATA%\PrintNum`), файлы, `log_line` |
| 368–767 | мини-JSON (`json_key/str/bool/long/papers`), `cfg_load/save`, `cfg_to_json`, `cfg_to_api_json` (+`features`), `cfg_apply_json` |
| 768–855 | принтеры: `list_printers` (EnumPrinters L4), `status_printer` (GetPrinter L2 + флаги), `printer_online_cached` |
| 856–999 | автозагрузка: старый `Startup\PrintNum.cmd`, `schtasks.exe` (`autostart_task_exists`, `install_autostart`, `uninstall_autostart`), `spawn_detached_service` (`--service`, `CREATE_NO_WINDOW`) |
| 1000–1122 | автообновление расширения: `update_version_valid`, `update_url_valid`, `find_update_script`, `run_update_script` → `update-extension.ps1` |
| 1123–1227 | бизнес-логика этикетки: `is_all_digits`, `is_shelf_text`, `is_kgt`, `prepare_label_data` (полка, hybrid/expand, header, точка/подчёркивание) |
| 1228–1926 | GDI: шрифты, `calc_sizes`, `LabelSurface`, `draw_header`, `measure_ink`, `draw_main_text`, `checker_fill`, `checker_cell_px`, `outline_pen_px`, `apply_checker_with_outline`, `draw_label`, `render_text_label` |
| 1927–2007 | прототипы превью/QR + `preview_label` (`previewDir` → BMP) |
| 2008–2106 | `print_text`, `print_qr_label`, `print_text_with_qr`, `raw_ready`, `print_raw` (прототипы/выбор пути печати) |
| 2107–2267 | HTTP: `send_response` (CORS), `send_json`, `send_text`, `read_request` |
| 2268–2575 | `handle_request`: роутинг (`/`, `/status-printer`, `/listPrinters`, `/papers`, `/config`, `/service`, `/print-number`, `/print-barcode`, `/update/extension`, `/service/install\|uninstall`) |
| 2576–2669 | `run_server` (bind/accept) |
| 2670–3899 | QR-энкодер Nayuki qrcodegen (MIT, ECC Medium, v1–v10) + bitset-скоринг масок (v1–v3 u32, v4–v10 u64), GF(256)-таблицы |
| 3900–4184 | `pn_qr_encode`, `draw_qr`, `draw_qr_label_core` |
| 4185–4295 | `demo_qr_label_render`, `print_qr_label` |
| 4296–4420 | `draw_number_qr_core` — комбинированная QR-этикетка |
| 4421–4789 | `print_text_with_qr` |
| 4790–4905 | `print_raw` — RAW ESC/POS (спулер `spooler` / TCP `tcp`) |
| 4906–4938 | `demo_render_bmp` (`--demo-file`) |
| 4939–5127 | `wWinMain`: разбор argv, `PRINTNUM_DRY_RUN`, выбор режима |
| 5128–5153 | мини-CRT (`strlen/strcmp/memcpy/memset`) |

### 3.4. Зависимости (только системные DLL Win7 SP1)

| DLL | Что используется |
|---|---|
| `KERNEL32` | файлы/каталоги/процессы/память/время, `MultiByteToWideChar`/`WideCharToMultiByte`, `GetCommandLineW`, `LocalFree` |
| `USER32` | `wsprintfW` / `wsprintfA` (замена CRT-форматирования) |
| `GDI32` | `CreateFontW`, `GetTextExtentPoint32W`, `TextOutW`, DC/bitmap, `GetDIBits`/`SetDIBits`, `PatBlt`/`BitBlt`, `CreateDCW`, `StartDocW/StartPage/EndPage/EndDoc`, `GetDeviceCaps` |
| `WINSPOOL.DRV` | `OpenPrinterW`, `GetPrinterW`, `EnumPrintersW`, печать через драйвер |
| `WS2_32` | Winsock 2.2: `socket/bind/listen/accept/recv/send`, `setsockopt(SO_REUSEADDR)` |
| `SHELL32` | `CommandLineToArgvW` (разбор `--print`, `--demo-*`) |

`api-ms-win-crt-*` отсутствуют — принципиальное требование (чистая Win7).

### 3.5. Конфиг

Файл: `%APPDATA%\PrintNum\config.json` (UTF-8). Каталог создаётся при старте.
Совместим по полям с прежними Rust/Python-версиями.

| Ключ | Тип | Дефолт в коде | Смысл |
|---|---|---|---|
| `printer` | string | `""` | имя принтера Windows; пусто → печать невозможна (503 `no printer`) |
| `previewDir` | string | `""` | папка для BMP вместо печати (TSPL-служба — PBM); недоступный путь → `500 preview failed` (до 2.2.7 отвечало `200 OK` молча); для разработки — `cPrintNum/preview` (в `.gitignore`) |
| `paper` | string | `"43*25"` | размер этикетки в мм, формат `Ш*В` |
| `idNum` | bool | `false` | показывать «хвост» после дефиса (`163-1` → мелкое `-1`) |
| `endLine` | bool | `false` | `true` — подчёркивание; `false` — точка в конце (в TSPL-сборке точка не ставится, только подчёркивание при `true`) |
| `hybrid` | bool | `false` | гибридный формат: номер ≥ `expand` → крупно вторая часть |
| `expand` | number | `500` | порог для `hybrid` (минимум 1) |
| `running` | bool | `true` | глобальный выключатель печати |
| `papers` | string[] | 8 значений | список размеров для `GET /papers` (до 16, имя ≤31 символа) |
| `checker` | bool | **`true`** | шахматная заливка цифры (экономия термоголовки) |
| `checkerMm` | number | `10` | верхняя граница клетки в 0.1 мм; сам размер зависит от числа цифр, минимум 2 px (см. §3.10) |
| `outline` | bool | `true` | сплошная обводка по контуру глифа (работает вместе с `checker`) |
| `outlineMm` | number | `5` | толщина обводки в **0.01 мм** (5 = 0.05 мм ≈ 1 px) — одинаковая для любого числа цифр |
|  |  |  | ⚠️ единица изменилась: раньше было 0.1 мм (5 = 0.5 мм), теперь 0.01 мм; значения 1–12 = 0.01–0.12 мм (при 203 dpi всё ≤0.125 мм рисуется 1 px) |
| `qrWithNumber` | bool | **`true`** | печатать QR товара рядом с номером ячейки (без точки) |
| `qrModulePx` | number | **`3`** | размер модуля QR в px: 3 = 0.375 мм при 203 dpi (−44% чёрных точек QR); `4` — прежний вид; `0` — старый авто-подбор; диапазон 0..8 |
| `printerMode` | string | `"gdi"` | `"gdi"` — печать через драйвер Windows; `"escpos"` — raw ESC/POS без настроек драйвера |
| `labelGapMm` | number (0.1 мм) | `30` | зазор между этикетками (die-cut), 30 = 3 мм; только `escpos` |
| `rawXOffsetMm` | number (0.1 мм) | `0` | сдвиг картинки вправо внутри ленты; только `escpos` |
| `rawTransport` | string | `"spooler"` | `"spooler"` (USB/LAN/BT через спулер, `pDatatype:RAW`) или `"tcp"` |
| `rawHost` | string | `""` | IP принтера для `rawTransport:"tcp"` |
| `rawPort` | number | `9100` | TCP-порт raw-печати |
| `rawInitHex` | string | `""` | hex-байты после `ESC @` (сервисные команды модели, напр. калибровка) |
| `tsplFont` | string | `"raster"` | только TSPL-служба: `"raster"` — текст растеризуется в 1-bit холст; `"1"`…`"8"` — встроенный шрифт TSPL (`"7"` — OCR-B 21×27, команда `TEXT` после `BITMAP`). GDI-служба ключ игнорирует; в popup не редактируется (только `POST /config`) |

Дефолтный список `papers`: `43*25, 30*20, 40*30, 50*70, 58*40, 60*40, 75*120, 100*150`.

Важно:

- Дефолт `checker` в коде обеих служб — `true` (`printnum-win7.c:264`,
  `src/main.c:492`); `config.json` и `dist/config.json` его повторяют — это
  просто рабочий конфиг сборки.
- `features` в файл **не пишется**: `cfg_to_json()` (диск) и
  `cfg_to_api_json()` (API) — разные функции.
- Mini-JSON не полноценный: `json_key` ищет `"key"` и пропускает `:`, пробелы;
  числа читаются только с цифры (в кавычках тоже), отрицательные не
  поддерживаются; вложенность кроме `papers` не разбирается.
- Неизвестные ключи и значения неверного типа **игнорируются** (старое
  расширение не ломает новый сервер и наоборот).
- `papers: []` игнорируется (иначе не осталось бы вариантов выбора).
- **Дефолты применяются только к новому конфигу.** Уже сохранённый
  `%APPDATA%\PrintNum\config.json` имеет приоритет: если в нём
  `checker:false`, после обновления экзешника шахматка не включится сама.
  Варианты: переключить в popup или удалить `config.json` (создастся заново
  с дефолтами: `checker/outline/qrWithNumber = true`).

### 3.6. Логи и файлы

| Путь | Что |
|---|---|
| `%APPDATA%\PrintNum\config.json` | настройки при обычном запуске |
| `%APPDATA%\PrintNum\log.txt` | лог обычного запуска (UTF-8, append) |
| `%ProgramData%\PrintNum\config.json` | настройки службы Windows `PrintNum` |
| `%ProgramData%\PrintNum\log.txt` | лог службы Windows |
| Служба Windows `PrintNum` | автозагрузка (SCM, тип запуска «авто»); создаётся `--install-service` / `/service/install` / `install.ps1 -Service` |
| `%APPDATA%\...\Startup\PrintNum.cmd`, задача `PrintNum` | старые способы автозагрузки: распознаются и удаляются |

Переопределение каталога конфига/лога — переменная `PRINTNUM_CONFIG_DIR`.
Служба Windows запускается SCM как `"<путь к exe>" --service`.

### 3.7. API-контракт (полный, проверен на живой службе)

Базовый URL: `http://127.0.0.1:5000`. Порт **не настраивается** в этой версии.
Сервер однопоточный, одно соединение = один запрос (`Connection: close`).

Каждый ответ содержит CORS-заголовки:

```
Access-Control-Allow-Origin: *
Access-Control-Allow-Methods: GET, POST, OPTIONS
Access-Control-Allow-Headers: Content-Type
```

| Метод | Путь | Тело запроса | Успех | Ошибки |
|---|---|---|---|---|
| GET | `/` | — | `200` `{"status": true}` | — |
| GET | `/status-printer` | — | `200` `{"printerOnline": true\|false}` | — |
| GET | `/listPrinters` | — | `200` `{"listPrinters":["..."]}` (до 8; TSPL — до 16) | — |
| GET | `/papers` | — | `200` `{"papers":["43*25",...]}` | — |
| GET | `/config` | — | `200` полный конфиг + `"features"`: GDI — `["shelf-dash","qr-number","qr-module-px"]`; TSPL — +`"tspl-raw"`, `"tspl-font"` | — |
| GET | `/service` | — | `200` `{"installed": true\|false}` | — |
| POST | `/config` | частичный JSON-объект | `200` полный конфиг + `features` | `400` `{"error": "ожидается JSON-объект"}` |
| POST | `/print-number` | `{"text":"163-1", "qr":"ii19382868529"}` (`qr` необязателен) | `200` `OK` (text/plain) | `400` `no text` / `not a cell number` / `empty` / `cell digits 1..4` / `non-ascii qr`; `503` `stopped`; `500` `print failed` / `preview failed`. **Только GDI:** дополнительно `503` `no printer` / `printer offline` (проверка статуса принтера; TSPL-служба статус не опрашивает) |
| POST | `/print` | как `/print-number` | `200` `OK` | только TSPL-служба (`src/main.c:2281`): алиас `/print-number`; GDI-служба → `404` |
| POST | `/print-barcode` | `{"text":"ii19382868529"}` | `200` `OK` | `400` `no text` / `non-ascii`; `503` `stopped` (в GDI также `no printer` / `printer offline`); `500` `print failed` |
| POST | `/service/install` | `{}` (тело не читается) | Windows: `200` `{"ok": true}` — регистрирует службу Windows (SCM) `PrintNum` (автозапуск при загрузке); macOS: `200` `{"ok": true, "path": "..."}` — LaunchAgent; Linux: `200` `{"ok": true}` — заглушка | Windows: `500` `{"error": "не удалось установить службу (нужны права администратора)"}`; macOS: `500` `{"error": "ошибка установки"}` |
| POST | `/service/uninstall` | `{}` (тело не читается) | Windows: `200` `{"ok": true}` — останавливает (если вызван из службы) и удаляет службу `PrintNum`, чистит старые задачу/Startup; macOS: `200` `{"ok": true}`; Linux: `200` `{"ok": true}` — заглушка | Windows: `500` `{"error": "ошибка удаления службы"}`; macOS: `500` `{"error": "ошибка удаления"}` |
| POST | `/update/extension` | `{"version":"2.6.0","url":"https://github.com/SergeiKabak/cPrintNum/releases/download/v2.6.0/printnum-extension-2.6.0.zip"}` (`url` необязателен) | `200` `{"ok": true, "version": "2.6.0"}` | `400` `bad version` / `bad url`; `500` `{"error":"..."}` |
| OPTIONS | любой | — | `204`, пустое тело | — |
| * | неизвестный путь | — | — | `404` `{"error": "not found"}` |

Отдельно про JSON-экранирование в `POST /config`: `json_str` раскрывает
`\\`, `\"`, `\/`, `\n`, `\t`, `\r`, `\b`, `\f` и `\uXXXX`. До версии 2.2.6
экранирование не раскрывалось, поэтому `previewDir` (`"Z:\\tmp\\pn-prev"`)
сохранялся с удвоенными слэшами, и при каждом сохранении настроек их
становилось вдвое больше.

Если задан `previewDir`, `/print-number` и `/print-barcode` **не печатают**:
этикетка рендерится тем же кодом в BMP (TSPL-служба — в PBM) в этой папке,
ответ — `200 OK`. Принтер при этом не нужен и не проверяется — удобно
тестировать всю цепочку «Ozon → расширение → HTTP → файл».

На TSPL-службе есть отличия поведения (`src/main.c`): `/print` — алиас
`/print-number`; `/update/extension` работает на macOS/Linux (нативный
`curl` + `unzip`) и отдаёт `501 {"error": "not implemented"}` на Windows;
`/service/install|uninstall` на Linux — заглушка `{"ok": true}`,
`/service` → `{"installed": false}` (подробно — §3.16).

Особенности реализации, о которых нужно знать:

- Метод определяется по префиксу: `POST…` → POST, `OPTIONS…` → OPTIONS,
  **всё остальное считается GET** (поэтому `PUT /config` даст `404`).
- `Content-Type` не проверяется; тело читается после `\r\n\r\n` целиком.
- Query-строка отбрасывается: `GET /config?x=1` работает как `GET /config`.
- Лимиты GDI-службы (`printnum-win7.c`): тело ≤ `BODY_MAX` (4096
  wide-символов), буфер запроса 8192 байта, JSON-документ ≤ `JSON_MAX 8192`,
  путь ≤ 255, `papers` ≤ 16. В TSPL-службе (`src/main.c:68-74`) лимиты выше:
  `JSON_CAP 32768`, `BODY_MAX 8192`, `HEADER_MAX 8192`, `MAX_PAPERS 16`.
- Авторизации нет: любой локальный процесс может менять конфиг и печатать.
  Сервер слушает только loopback (`INADDR_LOOPBACK`), backlog 8.
- `POST /config` применяет только валидные ключи, затем **сразу пишет файл**
  и возвращает полный конфиг (источник правды для UI).
- `POST /print-barcode` игнорирует поля `moduleMm`/`heightMm` (наследие
  Code128-контракта) — геометрия считается автоматически.

Примеры:

```bash
curl -s http://127.0.0.1:5000/
# {"status": true}

curl -s -X POST http://127.0.0.1:5000/config \
  -H 'Content-Type: application/json' -d '{"printer":"Zebra ZD230","hybrid":true}'
# полный конфиг + features

curl -s -X POST http://127.0.0.1:5000/print-number \
  -H 'Content-Type: application/json' -d '{"text":"163-1"}'
# OK

curl -s -X POST http://127.0.0.1:5000/print-number \
  -H 'Content-Type: application/json' -d '{"text":"-88"}'
# OK  (полка; при running=false или без принтера → 503)
```

### 3.8. Валидация `/print-number`

Порядок проверок (до санитизации) — аналог `is_printable` из Rust:

1. нет `text` → `400 no text`;
2. допустимы только `0-9`, `-`, пробел, и хотя бы одна цифра → иначе
   `400 not a cell number` (сюда попадают `Возврат-1`, `Прямой поток - 5`,
   `ii18725308927`, `---`);
3. санитизация: остаются только цифры и `-` (пробелы **удаляются**);
   пусто → `400 empty`;
   **в каждой части номера не больше 4 цифр** (максимум ячейки 9999):
   `163-1`, `1234`, `1234-1234`, `-1234` — ок; `12345`, `12345-1`, `1-12345`,
   `-12345` → `400 cell digits 1..4`;
   необязательный `qr` (штрихкод товара) проверяется на ASCII 32..126 →
   иначе `400 non-ascii qr`; пустой `qr` = печатать как обычно;
4. `running == false` → `503 stopped`;
5. `printer == ""` → `503 no printer`;
6. принтер offline/error/paper jam/paper out → `503 printer offline`;
7. печать → `200 OK` или `500 print failed`.

Следствия:

- `"163 1"` превратится в `"1631"` (пробел выброшен) — на этикетке будет `1631.`
- Полка кодируется ведущим дефисом: `-88` → этикетка `-88.` (или `-88`
  подчёркнутым при `endLine:true`). Отдельного эндпоинта для полок нет.
- Кириллица в `/print-number` невозможна, поэтому ветка `is_kgt()` в
  `prepare_label_data()` в этой сборке **недостижима** (КГТ печатался только
  старой Rust-версией). Не «исправлять» это, не изменив сначала валидацию.

### 3.9. Логика этикетки (`prepare_label_data`)

| Вход | `idNum`/`hybrid` | Результат |
|---|---|---|
| `163-1` | `idNum:false` | крупно `163.` |
| `163-1` | `idNum:true` | крупно `163.`, мелко `-1` справа сверху |
| `163-1` | `hybrid:true, expand:500` | крупно `163.`, мелко `-1` (163 < 500) |
| `600-1` | `hybrid:true, expand:500` | мелко `600-` слева сверху, крупно `1.` (рокировка) |
| `163-1` | `endLine:true` | крупно `163` с подчёркиванием |
| `-88` | любое | одной строкой `-88.` / `-88` (без разбиения по дефису) |
| `163` | `hybrid:*` | `163.` (нет дефиса → нет header) |

Алгоритм: разбить по **первому** дефису; `hybrid && все цифры && значение ≥
expand` → bold + рокировка (число в `main`, префикс в `header`, header слева,
дефис приклеен к header); иначе `main` = левая часть, `header` = правая
(показывается только при `idNum`, дефис перед ней); в конце — `endLine`
(подчёркивание) либо точка.

### 3.10. Рендер (`draw_label` / `draw_main_text`)

- Поля: 5% ширины/высоты с каждой стороны (`margin_x`, `margin_y`).
- Колонтитул: шрифт = 20% высоты этикетки, Arial, обычный; сверху справа
  (или слева при рокировке).
- Основной текст: подбор кегля **линейной экстраполяцией** от реперного
  размера 100 px (`by_w`, `by_h`), затем цикл уменьшения до вписывания,
  минимум 6 px; шрифт Arial, `FW_BOLD` при bold, `underline` при endLine.
  Это 2–3 GDI-вызова вместо ~50 шагов «+1 px» — важно для старого железа.
- **Клетка шахматки зависит от количества цифр** в крупной строке
  (`checker_cell_px`), 203 dpi:

  | Цифр | Клетка | В пикселях |
  |---|---|---|
  | 1 | 0.5 мм | 4 px |
  | 2 | 0.25 мм | 2 px |
  | 3 | 0.125 мм | **2 px** (минимум) |
  | 4+ | 0.05 мм | **2 px** (минимум) |

  Пол 2 px обязателен: 1 px на термобумаге 203 dpi печатается «серым» и
  шахматка визуально исчезает (проверено на реальной печати).

  `checkerMm` работает как **верхняя граница**: если в настройках меньше —
  берётся настройка. Цифры считаются в `main_text` (дефис, точка, пробелы не
  учитываются), поэтому `-1234` = 4 цифры.
- **Толщина обводки** — ровно `outlineMm` для любого количества цифр, без
  масштабирования (`outline_pen_px`). Единица — **0.01 мм**, по умолчанию
  `5` = 0.05 мм; при 203 dpi это меньше пикселя, поэтому рисуется 1 px
  (минимально возможный контур). Такой тонкий контур не съедает штрих:
  шахматка видна и на 4-значных полках. `outlineMm: 0` — без контура.
- DPI для пересчёта мм→px берётся из DC, но у memory-DC (демо, ESC/POS)
  поднимается до 203 (`label_dpi`): иначе превью рисовало бы клетку и зазор
  вдвое мельче, чем реальная печать на 203 dpi.
- `checker:true` + `outline:true` (`apply_checker_with_outline`):
  1. вся этикетка рисуется в memory-DC;
  2. читаются пиксели (`GetDIBits`, 24-bit top-down);
  3. чёрные пиксели, у которых в радиусе `outlineMm` есть белый/край,
     остаются сплошными (контур);
  4. внутренние заливаются «шахматкой» с клеткой `checkerMm` (гасится каждая
     вторая клетка), результат возвращается `BitBlt`.
  Контур точно повторяет глиф, включая низ `4`, и не выходит за границы.
- `checker:true` + `outline:false`: `checker_fill()` гасит **каждую вторую**
  клетку сетки по прямоугольнику текста (паритет — по абсолютным координатам
  DC, как и внутри обводки).
  > Раньше здесь заливались *все* клетки — `checker:true` без обводки печатал
  > пустую этикетку (цифры стирались). Исправлено в `checker_fill()`, общая
  > функция для обычной этикетки, демо и режима «номер + QR».
- В режиме «номер + QR» (`qrWithNumber`) текст рисуется в отдельный
  memory-DC шириной под номер, шахматка/обводка применяются там и результат
  переносится `BitBlt` — поэтому **оба эффекта работают вместе с QR** и не
  затирают код (раньше chessboard в этом режиме отключался).
- `PRINTNUM_DRY_RUN` на HTTP-печать **не влияет** — только на CLI `--print`.

### 3.11. Комбинированная QR-этикетка (`/print-barcode`)

Макет:

```
    [QR]    ii1938286    [QR]
              8529
```

- QR кодирует **всё** значение; Byte mode; **ECC Medium (~15%)**;
  версия — автоматически минимальная под длину (поддержаны 1–10,
  `PNQR_MAX_VERSION 10`); тихая зона 4 модуля; размер модуля — `qrModulePx`
  (по умолчанию 3 px, клампится под этикетку).
- Два одинаковых QR: слева и справа.
- Текст по центру: последние 4 символа — **жирным на новой строке**,
  остальное — обычным.
- Геометрия: поля 0.5 мм, зазор 0.125 мм, текст 4 мм / суффикс 6 мм,
  минимум места под текст 88 px, модуль QR — авто (максимально крупный),
  зазор между QR и текстом = 2 модуля + gap, межстрочный зазор 2 px.
- Размер этикетки берётся из `paper` (`calc_sizes`), DPI — из драйвера.
- Допустимы только ASCII 32..126 → иначе `400 non-ascii`.
- Кодировщик — [QR Code generator library (C) by Project Nayuki](https://www.nayuki.io/page/qr-code-generator-library)
  (MIT), адаптирован под single-file/no-CRT/no-malloc: статические функции с
  префиксом `nq_`, свои `memset/memmove/strlen`. Матрица и маска проверены
  побитово против эталона Nayuki (включая v4..v10).

### 3.12. Этикетка «номер + QR товара» (`qrWithNumber`)

Управляется флагом `qrWithNumber` (popup → «QR товара рядом с номером»),
**по умолчанию включён**. Печатается, только если в запросе есть `qr`
(штрихкод товара из ответа Ozon); если `qr` нет — обычная этикетка.

Раскладка (`draw_number_qr_core`):

```
┌─────────────────────────────┐
│                             │
│   163            ▓▓▓▓▓▓     │   номер слева (авто-кегль),
│                  ▓▓▓▓▓▓     │   QR справа (ECC Medium, авто-версия),
│                  ▓▓▓▓▓▓     │   точка в конце НЕ рисуется
└─────────────────────────────┘
```

- QR кодирует штрихкод товара целиком (`ii…`), тихая зона 4 модуля,
  модуль — `qrModulePx` (по умолчанию 3 px = 0.375 мм при 203 dpi, клампится
  под доступную ширину/высоту; `0` — старый авто-подбор: 40% ширины для
  1–3 цифр и 48% для 4+).
- Номер занимает область слева, зазор до QR — 1 мм (у QR уже есть тихая
  зона); отступы области — 4 px, кегль подбирается тем же `draw_main_text`,
  что и в обычной этикетке; `endLine` (подчёркивание) работает, точка — нет.
- Кегль подбирается по **фактическим чернилам** текста (`measure_ink`:
  рендер в scratch-DC + сканирование пикселей), а не по ascent+descent —
  иначе внизу оставался пустой descent и цифры были мельче, чем можно.
  Подгонка двухшаговая: пропорциональный пересчёт по измеренной высоте,
  затем уточнение.
- Высота цифр в режиме «номер + QR» **не ограничивается искусственно** —
  номер занимает всю доступную высоту этикетки (как в TSPL-сборке).
  Фактически при 43×25 мм: `1` — 176 px, `12` — 149 px, `123` — 99 px,
  `1234` — 74 px (для 3–4 цифр ограничение уже по ширине слева от QR).
- `checker`/`outline` **работают и здесь**: текст рендерится в отдельный
  memory-DC под номер, там заливается шахматкой/обводится и переносится
  на этикетку — QR остаётся целым.
- В лог пишется, что именно напечатано:
  `Печать с QR выполнена: 163-1 / ii19382868529 [checker+outline]`
  (обычная — `Печать выполнена: 163-1 [checker]`).
  Если в запросе был `qr`, а флаг выключен:
  `QR не напечатан: qrWithNumber выключен (ii…)`.
- Проверить без принтера:

```bash
wine printnum-win7.exe --demo-cell-qr "163-1" "ii19382868529" label.bmp
wine printnum-win7.exe --demo-cell-qr "-88"   "ii8923223139"  shelf.bmp
sips -s format png label.bmp --out label.png && zbarimg -q --raw label.png
```

### 3.13. RAW-печать ESC/POS (`printerMode: "escpos"`)

Зачем: при печати через GDI размер «холста» задаёт драйвер Windows — в нём
нужно один раз выставить размер этикетки, иначе будет пусто/смещено.
В raw-режиме приложение **само** формирует поток команд и отдаёт его спулеру
с `pDatatype = "RAW"` (драйвер — просто труба) или шлёт в TCP `:9100`.
Ни драйверных настроек бумаги, ни статуса спулера не требуется.

Поток (80-мм ESC/POS-принтеры, 203 dpi, 576 точек печатной ширины):

```
ESC @                       сброс
[rawInitHex]                необязательные байты (калибровка/режим модели)
GS v 0 0 xL xH yL yH data   растр: bytes_per_row = ceil((offset+width)/8)
ESC J n (×N)                протяжка на зазор (labelGapMm)
```

- Картинка рисуется тем же кодом, что и GDI-печать: номер + QR + шахматка
  (`render_text_label` / `draw_number_qr_core`), `--print-barcode` —
  `draw_qr_label_core`.
- Размер этикетки — из `paper` (`Ш*В`), конвертация мм → точки по 203 dpi.
- `rawXOffsetMm` — сдвиг вправо (если этикетка на ленте не с краю).
- `labelGapMm` — протяжка после растра (die-cut зазор).
- `rawTransport: "spooler"` — `OpenPrinter` + `StartDocPrinter(DOC_INFO_1{
  pDatatype:"RAW"})` + `WritePrinter`; работает для USB/LAN/Bluetooth, если
  принтер установлен в Windows. `"tcp"` — прямой `connect` на `rawHost:rawPort`
  (нужен IP, не имя).
- В лог: `RAW ESC/POS: <N> байт отправлено: 163-1 / ii…`.
- Проверка без бумаги: `--raw-dump` / `--raw-dump-barcode` (см. §3.14).

> ⚠️ Die-cut лента без датчика зазора: printer сам зазор не ищет — позиция
> держится на точности протяжки. Если накапливается сдвиг, один раз
> откалибруйте принтер (кнопка/утилита производителя) и при необходимости
> доложите сервисные байты в `rawInitHex`, а протяжку подстройте `labelGapMm`.

### 3.14. CLI, демо-режимы, служба

| Команда | Поведение |
|---|---|
| `printnum-win7.exe` (без аргументов) | HTTP-сервер: при запуске SCM работает как служба Windows, при ручном запуске — обычный фоновый процесс |
| `printnum-win7.exe --service` | то же явно (binPath службы Windows `PrintNum`); при ручном запуске — фоновый процесс |
| `printnum-win7.exe --install-service` | зарегистрировать/обновить службу Windows `PrintNum` (автозапуск) и запустить её; нужны права администратора |
| `printnum-win7.exe --uninstall-service` | остановить и удалить службу Windows `PrintNum`; нужны права администратора |
| `printnum-win7.exe --print "163-1"` | разовая печать; та же валидация; код выхода 0/1 |
| `set PRINTNUM_DRY_RUN=1` + `--print` | ничего не печатает, сразу `return 0` |
| `printnum-win7.exe --demo-file "45" label.bmp` | рендер обычной этикетки в BMP (344×200, 43×25 мм @203 dpi), без принтера |
| `printnum-win7.exe --demo-file "-88" shelf.bmp` | то же для полки |
| `printnum-win7.exe --demo-qr "ii19382868529" label.bmp` | рендер QR-этикетки в BMP |
| `printnum-win7.exe --demo-cell-qr "163-1" "ii19382868529" out.bmp` | рендер этикетки «номер + QR товара» в BMP |
| `printnum-win7.exe --raw-dump "163-1" "ii19382868529" label.bin` | готовый ESC/POS-поток в файл (`-` вместо ШК = без QR) |
| `printnum-win7.exe --raw-dump-barcode "ii19382868529" bc.bin` | ESC/POS-поток комбинированной QR-этикетки |

Демо использует **те же** GDI-функции, что и печать (`prepare_label_data`,
`draw_label`, `draw_qr_label_core`), поэтому это честный предпросмотр.
Формат BMP — 8-bit grayscale, top-down, единственный поддерживаемый.

Сервер: `run_server()` с `select`-ожиданием 250 мс на Windows, чтобы
обрабатывать STOP/SHUTDOWN службы; ошибки bind/listen/WSAStartup пишутся
в лог и завершают процесс. `SO_REUSEADDR` включён, чтобы перезапуск был
мгновенным.

### 3.15. Ограничения сервера (важно для планирования правок)

| Ограничение | Следствие |
|---|---|
| Порт жёстко `DEFAULT_PORT 5000` | `PRINTNUM_PORT`/`.env` **не работают** (в отличие от старой Rust-версии) |
| Однопоточный `accept`-цикл | запросы строго последовательны; расширение сериализует печать (`printChain`) |
| Нет keep-alive | 1 запрос = 1 TCP-соединение |
| `BODY_MAX 4096` / `JSON_MAX 8192` | большие тела/конфиги обрезаются |
| Список принтеров ≤ 8, буфер 4096 | на машинах с десятками принтеров список усечён |
| Нет dry-run для HTTP | эмуляция печати возможна только через `--demo-*` |
| Нет native messaging | клиент работает только по HTTP (см. §4.13); `--native-host` не реализован |
| Нет очистки очереди спулера | `SetPrinter(PURGE)` не вызывается (нужны права ADMINISTER) |
| Нет аутентификации | доверять только loopback-периметру |

### 3.16. Кроссплатформенная TSPL-служба (`src/`, `build_win.sh`, `build_mac.sh`, `build_linux.sh`)

Отдельный кроссплатформенный движок печати на TSPL живёт в `src/` с версии
2.5.0 (раньше — ветка `feat/tspl-crossplatform`, уже в `main`). Старая служба
`printnum-win7.c` и `build.sh` оставлены без изменений для обратной
совместимости Windows 7. Матрица платформ — в
[`docs/platform-matrix.md`](./docs/platform-matrix.md).

**Состав (`cPrintNum/src/`):**

| Файл | Назначение |
|---|---|
| `main.c` | HTTP-сервер `127.0.0.1:5000`, конфиг, раскладка этикетки, CLI, preview в PBM |
| `qr.c` / `qr.h` | QR-энкодер (Project Nayuki, MIT): ECC Medium, версии 1–10 (21×21…57×57), режимы Numeric/Alphanumeric/Byte |
| `canvas.c` / `canvas.h` | 1-bit монохромный холст (bit 1 = чёрный), встроенный растровый шрифт 5×7 (латиница/цифры/базовая кириллица), отрисовка QR, сохранение PBM (P4) |
| `tspl.c` / `tspl.h` | Сборка TSPL/TSPL2-пакета: заголовок, BITMAP-данные, хвост PRINT |
| `transport.h` | Платформенная граница: `init/shutdown`, `list_printers`, `send_raw`, `last_error` |
| `transport_win.c` | Windows: USB-принтеры через SetupAPI (`GUID_DEVINTERFACE_USBPRINT`) + спулер RAW (`OpenPrinterA`/`StartDocPrinterA`/`WritePrinter`) |
| `transport_mac.c` | macOS: IOKit USB + CUPS RAW |
| `transport_linux.c` | Linux: прямой USB через `libusb-1.0` (класс Printer 7, Bulk OUT endpoint, авто-detach `usblp`) |
| `../build_win.sh` | Сборка MinGW-w64 (`CC=x86_64-w64-mingw32-gcc`), результат `dist/printnum-win7.exe` |
| `../build_mac.sh` | Сборка Clang (`clang`, IOKit/CoreFoundation/cups), результат `dist/printnum-mac` |
| `../build_linux.sh` | Сборка gcc + `-lusb-1.0`, результат `dist/printnum-linux` |
| `../tests/` | `test_core.c` (юнит-тест ядра без транспорта), `test_transport_stub.c` (заглушка транспорта), `smoke_tspl.sh` (CLI + HTTP smoke на Linux/macOS) |

**Архитектура.** `canvas` рисует этикетку в 1-bit буфере (1 = чёрный,
строки сверху вниз, bit7 = левый пиксель). `tspl_build` формирует готовый
поток для TSPL-принтера на 203 dpi: `SIZE <w> mm, <h> mm`, `GAP <gap> mm,
<offset> mm`, `DIRECTION <0|1>`, при необходимости `DENSITY`/`SPEED`, `CLS`,
`BITMAP 0,0,<stride>,<height>,1,<бинарные данные>` и хвост
`\r\nPRINT <copies>,1\r\n`. Полярность TSPL обратная холсту: в `BITMAP`
**0 = чёрный (прожиг)**, поэтому каждый байт данных холста инвертируется
(`~byte`). Транспорт выбирается на этапе сборки (`transport_win.c`,
`transport_mac.c` или `transport_linux.c`); для тестов на Linux/macOS
используется `test_transport_stub.c`.

**API и конфиг.** Контракт HTTP API сохранён: `GET /`, `/config`, `/papers`,
`/listPrinters`, `/status-printer`, `/service`; `POST /config`,
`/print-number` (и алиас `/print`), `/print-barcode`, `/service/install|uninstall`,
`/update/extension`; `OPTIONS` → `204`. В `GET /config` и ответах `POST /config`
есть `features: ["shelf-dash","qr-number","qr-module-px","tspl-raw","tspl-font"]`
(`src/main.c:640-641`). Лимиты выше GDI-службы: `JSON_CAP 32768`,
`BODY_MAX 8192`, `HEADER_MAX 8192`, `MAX_PAPERS 16` (`src/main.c:68-74`).
`previewDir` сохраняет предпросмотр в PBM (`label_<текст>_<тики>.pbm`).
`POST /print-barcode` повторяет прежний макет `draw_qr_label_core`: два
одинаковых QR слева и справа, между ними текст в две строки (последние 4
символа — жирным), поля 0.5 мм и зазор 0.125 мм, модуль QR — `qrModulePx`
(по умолчанию 3 px) с клампингом под этикетку.
Шрифт номера выбирается полем конфига `tsplFont`: `"raster"` (по умолчанию,
текст рисуется в 1-bit растр холста) или встроенный шрифт TSPL `"1"`..`"8"`
(например `"7"` — OCR-B 21×27 точек, передаётся командой
`TEXT x,y,"7",0,xmul,ymul,"164-10"` после BITMAP; множители подбираются
целыми под свободную область). В `features` это отражено как `tspl-font`;
в popup `tsplFont` не редактируется — задаётся через конфиг/`POST /config`.
В TSPL-сборке точка в конце номера не добавляется (`endLine:false` —
без точки и без подчёркивания), а растровый кегль занимает всю доступную
высоту области — без ограничения 63%, как в GDI.
`previewDir` (PBM) при нативном шрифте показывает только растр QR — текст
рисует прошивка принтера; для визуального превью OCR-B можно использовать
внешний рендер шрифта.
Режим шахматки (`checker`, `checkerMm`, `outline`, `outlineMm`) применяется
в TSPL-рендерере только к этикеткам ячейки/полки (не к QR-этикетке
`/print-barcode` и не к QR): контур глифа остаётся чёрным, внутренние пиксели
заливаются шахматкой с шагом `checkerMm`; по умолчанию включён и экономит
~30–45% чёрных точек текста. `checker:false` — сплошные цифры. На QR-этикетке
`/print-barcode` текст всегда печатается сплошным без шахматки.
Каталог конфига: Windows `%APPDATA%\PrintNum`, macOS
`~/Library/Application Support/PrintNum`, Linux `~/.config/PrintNum`;
переопределяется переменной `PRINTNUM_CONFIG_DIR`.

**CLI:**

Имена бинарников: `dist/printnum-win7.exe` (Windows TSPL; GDI-служба с тем же
именем лежит в корне `cPrintNum/`), `dist/printnum-mac`, `dist/printnum-linux`.

| Команда | Поведение |
|---|---|
| `<бинарник> [--service]` | HTTP-сервер на `127.0.0.1:5000` |
| `<бинарник> --tspl-dump <text> <qr\|-> <out.tspl>` | сохранить готовый TSPL-поток в файл (без принтера) |
| `<бинарник> --pbm <text> <qr\|-> <out.pbm>` | сохранить этикетку в PBM (P4) |
| `<бинарник> --list-printers` | список принтеров через выбранный транспорт |

**Сборка и проверки.**

```bash
# Windows (кросс-компиляция MinGW-w64)
CC=x86_64-w64-mingw32-gcc ./build_win.sh      # -> dist/printnum-win7.exe
# macOS
./build_mac.sh                                # -> dist/printnum-mac
# Linux (нужен libusb-1.0-0-dev)
./build_linux.sh                              # -> dist/printnum-linux
# Юнит-тест ядра без транспорта (Linux/macOS)
gcc -O2 -Wall -Wextra -Werror -Isrc src/qr.c src/canvas.c src/tspl.c tests/test_core.c -o /tmp/test_core && /tmp/test_core
# Smoke CLI + HTTP с транспортной заглушкой (Linux/macOS, нужен curl)
sh tests/smoke_tspl.sh
```

**Автозагрузка и обновление:**

- Windows: `POST /service/install` регистрирует службу Windows (SCM) `PrintNum` (`SERVICE_AUTO_START`, автозапуск при загрузке; `install.ps1 -Service`, `printnum-win7.exe --install-service`; `src/main.c:1037-1094`);
- macOS: `POST /service/install` создаёт LaunchAgent `~/Library/LaunchAgents/com.printnum.service.plist` (`RunAtLoad`, запуск только после входа пользователя; LaunchDaemon не реализован) (`src/main.c:2106-2137`);
- Linux: `/service/install` — **заглушка** `200 {"ok": true}`, ничего не ставит; `GET /service` → `{"installed": false}`; `/service/uninstall` → `200 {"ok": true}` (`src/main.c:2498-2500, 2520-2521, 2226`);
- `GET /service` проверяет наличие службы/plist (`src/main.c:2216-2229`), `POST /service/uninstall` удаляет (`src/main.c:2503-2524`); старые задача Планировщика и `Startup\PrintNum.cmd` вычищаются (`src/main.c:1004-1011`);
- `POST /update/extension`: на macOS и Linux — нативно (`/usr/bin/curl` + `/usr/bin/unzip`, атомарная замена папки расширения с backup/rollback; `src/main.c:1949-2079`); на Windows TSPL-сборке — `501 {"error": "not implemented"}` (`src/main.c:2435-2472`, строка 2469) — там работает GDI-служба с `update-extension.ps1`.

**Ограничения:**
- TSPL-поток проверен юнит-тестом ядра, PBM-предпросмотром и smoke с
  заглушкой транспорта; на macOS печать через CUPS-очередь проверена на живом
  принтере (см. §3.17), на **Windows и Linux** реальная печать на железе ещё
  не проводилась.
- Linux-транспорт использует прямой USB через `libusb-1.0` (интерфейс класса
  Printer `bInterfaceClass == 7`, Bulk OUT endpoint). Нужен пакет
  `libusb-1.0-0-dev` при сборке; для печати без root — udev-правило
  (`SUBSYSTEM=="usb", ATTRS{bInterfaceClass}=="07", MODE="0666"` или `TAG+="uaccess"`).
  Интерфейсы vendor-specific (class `0xFF`) не перечисляются — если принтер
  не виден в `--list-printers`, проверьте его `lsusb -v` и при необходимости
  добавьте класс в `find_printer_interface()`.
- `libusb`-транспорт проверен сборкой и запуском `--list-printers` в CI/на
  Linux-хосте; реальная отправка на USB-принтер требует железа.

---

### 3.17. macOS: нативная сборка и печать через USB/CUPS

На macOS служба собирается нативно (Clang + IOKit + CUPS), без Wine.

**Сборка:**

```bash
cd cPrintNum
./build_mac.sh          # -> dist/printnum-mac
```

**Посмотреть принтеры:**

```bash
./dist/printnum-mac --list-printers
```

При USB-C подключении принтер может появиться как CUPS-очередь (`cups:IPRT_IP_802BT`)
или как USB-устройство (`usb:...`).

**Запустить сервер:**

```bash
./dist/printnum-mac           # HTTP на 127.0.0.1:5000
```

**Выбрать принтер и напечатать:**

```bash
# выбрать принтер (имя из --list-printers)
curl -s -X POST http://127.0.0.1:5000/config \
  -H 'Content-Type: application/json' \
  -d '{"printer":"IPRT_IP_802BT","paper":"43*25"}'

# этикетка ячейки с QR товара (TSPL -> CUPS RAW -> USB)
curl -s -X POST http://127.0.0.1:5000/print-number \
  -H 'Content-Type: application/json' \
  -d '{"text":"163-1","qr":"ii19382868529"}'

# комбинированная QR-этикетка
curl -s -X POST http://127.0.0.1:5000/print-barcode \
  -H 'Content-Type: application/json' \
  -d '{"text":"ii19382868529"}'
```

**Предпросмотр без принтера (PBM / TSPL-дамп):**

```bash
./dist/printnum-mac --tspl-dump "163-1" "ii19382868529" /tmp/label.tspl
./dist/printnum-mac --pbm "163-1" "ii19382868529" /tmp/label.pbm
cat /tmp/label.tspl   # должно быть: SIZE 43 mm, 25 mm / GAP 3 mm, 0 mm
```

**Конфиг** лежит в `~/Library/Application Support/PrintNum/config.json`
(переопределяется переменной `PRINTNUM_CONFIG_DIR`).

**Автозагрузка и автообновление на macOS:**

- `POST /service/install` создаёт `~/Library/LaunchAgents/com.printnum.service.plist` (`RunAtLoad=true`, запуск при входе пользователя); `GET /service` проверяет plist, `POST /service/uninstall` удаляет;
- `POST /update/extension` нативно скачивает `printnum-extension-<ver>.zip` через `/usr/bin/curl`, распаковывает `/usr/bin/unzip` и атомарно заменяет папку расширения (backup/rollback);
- папка расширения ищется в `PRINTNUM_EXTENSION_DIR`, рядом с бинарником (`extension/`) или по профилям Chrome/Chromium/Edge/Supermium/Opera в `~/Library/Application Support/...`;
- для запуска сервера до входа пользователя нужен системный LaunchDaemon (не реализован; LaunchAgent работает после входа).

**Ограничения на macOS:**
- Прямой USB-транспорт через `IOKit WritePipe` работает для интерфейсов
  класса Printer (`bInterfaceClass == 7`). Для vendor-specific устройств
  (как IPRT LABELPrinter, `bDeviceClass = 0`) используется CUPS-очередь:
  TSPL-поток отдаётся в `CUPS_FORMAT_RAW` и уходит по USB-кабелю.
- Физическая проверка на принтере IP-802BT проведена: печать через
  CUPS-очередь `IPRT_IP_802BT` возвращает `OK`, данные уходят на принтер.

---

## 4. Клиент (расширение)

### 4.1. Стек и версии

`package.json` → `name: printnum`, `version: 2.6.2`, `type: module`.

| Компонент | Технология |
|---|---|
| Каркас | WXT 0.21 |
| UI | Preact 10 (+ `preact/compat` алиасы на `react`/`react-dom`) |
| Язык | TypeScript 5 (`npm run compile` = `tsc --noEmit`, проходит) |
| Стили | Tailwind 3 + `@thedutchcoder/postcss-rem-to-px` (в popup всё в px) |
| Иконки | lucide-preact |
| QR | qrcode-generator (typeNumber 0 = авто, ECC `M`, Byte) |
| Сборщик | Vite (внутри WXT), target es2022 |

Скрипты: `dev`, `dev:firefox`, `build`, `build:firefox`, `zip`,
`zip:firefox`, `compile`, `postinstall: wxt prepare`.

### 4.2. `wxt.config.ts`

- `filterEntrypoints` — **белый список** (7 точек входа): `background`,
  `popup`, `sendPrintNum`, `hotkeyToggle`, `debtorWatch`, `labelCopy`, `pageHook`.
  Файлы вне списка остаются в `src/`, но не собираются и не регистрируются.
- `manifest.permissions`: `storage`, `scripting` (только то, что реально
  используется; `nativeMessaging` удалён — см. §4.13).
- `host_permissions`: `http://127.0.0.1/*` (локальная служба, любой порт),
  `https://turbo-pvz.ozon.ru/*` (`scripting.executeScript` в MAIN-мир и инъекция
  `pageHook`), `https://sergeikabak.github.io/*` (`rules.json` и `latest.json`
  с GitHub Pages). `http://localhost/*` в манифесте **нет** — на macOS
  `localhost` отвечает AirPlay; CI валит сборку при `localhost` в
  `host_permissions`.
- `srcDir: src`, `outDir: output` → `output/chrome-mv3`.
- `vite`: JSX automatic + `preact`, `target: es2022`,
  `modulePreload.polyfill: false` (CSP MV3 запрещает inline-скрипты),
  алиасы `react → preact/compat`.

### 4.3. Что реально попадает в сборку

Из `output/chrome-mv3/manifest.json` (проверено):

| Артефакт | Источник | Регистрация |
|---|---|---|
| `background.js` | `entrypoints/background.ts` | `background.service_worker` |
| `content-scripts/sendPrintNum.js` | `entrypoints/sendPrintNum.content.ts` | `content_scripts`, `document_start` |
| `content-scripts/labelCopy.js` | `entrypoints/labelCopy.content.ts` | `content_scripts` (idle) |
| `content-scripts/hotkeyToggle.js` | `entrypoints/hotkeyToggle.content.ts` | `content_scripts`, `document_start` |
| `content-scripts/debtorWatch.js` | `entrypoints/debtorWatch.content.ts` | `content_scripts`, `document_start` |
| `pageHook.js` | `entrypoints/pageHook.unlisted.ts` | **не** в manifest; инъекция из background |
| `popup.html` + `chunks/*` + `assets/*` | `entrypoints/popup/*` | `action.default_popup` |
| `icon/*.png` | `public/icon/*.png` | `manifest.icons` (автоподхват WXT) |

Других entrypoint'ов нет: всё, что не достижимо из `filterEntrypoints` и
`App.tsx`, удалено (см. §4.14, §9). `publicDir` у WXT — **корень проекта**
(`public/`), поэтому `src/public/` раньше не копировалась вообще.

### 4.4. Потоки данных

**A. Автопечать по ответам Ozon (рекомендуемый режим `xhr`)**

```
Ozon XHR/fetch (2xx)
  → pageHook.js (MAIN world): isInterestingUrl → parsePlacement
  → window.postMessage({source:"PrintNum", type:"PLACEMENT", payload})
  → sendPrintNum.content.ts (ISOLATED): проверка event.source/origin, normalizePlacement
  → chrome.runtime.sendMessage({action:"printAuto", payload})
  → background.ts: printChain → handleAutoPrint
      → настройки из chrome.storage (autoPrint)
      → проверка режима/полок/упаковки и дедупликации
      → GET /config (кэш features 30 с) — только для полок
      → POST /print-number {text, qr?}   # qr — ШК товара из того же ответа
      → запись lastAutoPrintEvent / lastAutoPrint
```

**B. DOM-режим (как раньше)**

```
страница /receiving-v2/main
  → MutationObserver(document.body)
  → SELECTORS.numprint = 'div[class^="_list_"] div[class^="_shelfTag_"]'
  → тексты фильтруются CELL_CODE_RE (1–4 цифры), первые 10
  → первый запуск = только запоминание; далее при изменении списка
    печатается первый текст (origin "dom", dedupe "none")
  → тот же sendMessage → background → POST /print-number
```

**C. Ручная QR-этикетка / настройки (popup)**

```
popup BarcodeGenerator → buildQrLabelSvg (локально, canvas-измерение)
  → «Печать через PrintNum»: HTTP POST /print-barcode
  → «Печать из браузера»: новый window с тем же SVG + window.print()
popup PrintSettingsPanel → GET /config,/papers,/listPrinters,/service
  → POST /config (частичный патч) / POST /service/install|uninstall
```

**D. Подхват штрихкода**

```
клик по кнопке «копировать» на Ozon
  → labelCopy.content.ts (capture): button → [class*="_copyButton_"] → textarea[class*="_textarea_"]
  → LABEL_BARCODE_RE ^ii\d{9,14}$ → chrome.storage.local["lastCopiedLabel"]
  → BarcodeGenerator читает при открытии + слушает storage.onChanged
```

### 4.5. HTTP-клиент (`src/utils/api.ts`)

```ts
const PORT = import.meta.env.VITE_PRINTNUM_PORT || "5000";
const API_BASE = `http://127.0.0.1:${PORT}`;
```

| Функция | Запрос | Возврат |
|---|---|---|
| `sendServer.get(domain?, endpoint?)` | `GET ${domain}/${endpoint}` | `Response` |
| `sendServer.post(endpoint, body)` | `POST ${API_BASE}/${endpoint}` с JSON | `Response` |
| `getSettings()` | `GET /config` | `PrintSettings \| null` (null при любой ошибке) |
| `saveSettings(patch)` | `POST /config` | `{ok:true, settings}` \| `{ok:false, error}` |
| `getPapers()` | `GET /papers` | `string[]` ([] при ошибке) |
| `getPrinters()` | `GET /listPrinters` | `string[]` |
| `getServiceStatus()` | `GET /service` | `boolean` |
| `installService()` | `POST /service/install` | `{ok, error?}` |
| `uninstallService()` | `POST /service/uninstall` | `{ok, error?}` |

`PrintSettings`: `printer`, `paper`, `idNum`, `endLine`, `hybrid`, `expand`,
`running`, `qrWithNumber`, `checker`, `checkerMm`, `outline`, `outlineMm`,
`printerMode`, `labelGapMm`, `rawXOffsetMm`, `rawTransport`, `rawHost`,
`rawPort`, `previewDir`, `papers`, `features?` — имена совпадают с `config.json`.
`tsplFont` (`"raster"` / `"1".."8"`) есть в конфиге TSPL-службы, но в
`PrintSettings` и popup его нет — задаётся только через `POST /config` (см. §3.5).
Все функции «мягко» глотают сетевые ошибки: popup показывает
«Приложение PrintNum не запущено» вместо исключения.

### 4.6. Ключи `chrome.storage.local`

| Ключ | Пишет | Читает | Формат |
|---|---|---|---|
| `autoPrint` | background (`onInstalled`), AutoPrintPanel | sendPrintNum, debtorWatch, background | `{mode, shelf, packing, resolve, dedupeMs, overlapGuardMs, receiveUrl, receiveAddressPath, receiveQrPath}` |
| `lastAutoPrint` | background | background (дедуп) | `{text, kind, at}` |
| `recentAutoPrints` | background | background (дедуп) | `{text, kind, at}[]` — последние 200 печатей |
| `lastAutoPrintEvent` | background | AutoPrintPanel | `{text, kind, ok, status, error?, at}` |
| `lastCopiedLabel` | labelCopy | BarcodeGenerator | `string` (`ii…`) |
| `debtors` | popup (DebtorsPanel) | debtorWatch | `{id, clientId, name?, note?, at}[]` |

`autoPrint` дефолт (`DEFAULT_AUTO_PRINT`): `mode:"dom"`, `shelf:true`,
`packing:true`, `resolve:true`, `dedupeMs:5000`, `overlapGuardMs:1000`,
`receiveUrl:"/p-api/inbound/Receive/ReceiveByScanV2"`,
`receiveAddressPath:"article.articles[*].article.position.address"`,
`receiveQrPath:"article.articles[*].article.label"` — URL-подстрока приёмки и
JSON-пути к номеру/QR настраиваются в popup («Приёмка по скану: URL и поля
ответа»); пустой URL отключает перехват приёмки, пустой путь включает
встроенный резервный разбор.
`onInstalled`: если ключа нет — новая установка получает `mode:"xhr"`,
обновление — `mode:"dom"`; если пользователь уже менял — не трогается.

### 4.7. Автопечать: правила фильтрации

`isAllowed(placement, settings)`:

| Условие | Результат |
|---|---|
| `mode === "off"` | не печатать |
| `placement.kind === "shelf"` и `!settings.shelf` | не печатать |
| `placement.endpoint === "transferPacking"` и `!settings.packing` | не печатать |
| `origin === "dom"` и `mode === "xhr"` | не печатать |
| `origin === "xhr"` и `mode === "dom"` | не печатать |

`isDuplicate()`:

- ячейка из резолвера (`dedupe:"consecutive"`): тот же `text`+`kind`
  в пределах `dedupeMs` — подавить;
- режим `both`: тот же `text` в пределах `overlapGuardMs` — подавить
  (DOM и XHR сообщают об одном размещении).

Печать **не ретраится** (повтор может напечатать лишнюю этикетку).

## Откуда берётся QR товара

Источники ячейки (все дают `article.address`-подобное поле):

| Эндпоинт | Где лежит ячейка | QR |
|---|---|---|
| `/p-api/inbound/Resolver/GetResolveEntity` | `article.address` | `article.label` → `article.barcode` |
| `/p-api/inbound/Receive/ReceiveByScanV2` (приёмка по скану; URL/пути настраиваются) | `article.articles[*].article.position.address` | `article.articles[*].article.label` (fallback `barcode` / Entity/Find) |
| `/p-api/wms-selector/MicroFFTransferApi/TransferByBarcodeArticle` | `transferSuccess.cell` (ячейка `382` **или** полка `Полка 88`) | `transferSuccess.barcode` (`scanit`/`name`) |
| `/p-api/wms-selector/MicroFFTransferApi/TransferPackingArticle` | `success.cell` | `success.barcode` |
| `/api2/article-tracking/Entity/full-info` (возвраты) | `article.address` вида `Возврат-27` → полка `-27` | `article.name` (номер отправления) |

Основной источник — **`/p-api/inbound/Resolver/GetResolveEntity`**: в его
ответе есть и адрес ячейки (`article.address`), и код товара
(`article.label` — номер отправления, `article.barcode` — ШК/КИЗ).

`Movement/put/v2` **не используется**: его ответ короткий (`articlePositions`,
~105 байт) и штрихкода не содержит.

**Что попадает в QR — всегда `label`, потом `barcode`.** Приоритет именно
такой, потому что у товаров с КИЗ (Честный ЗНАК) `article.barcode` — это
DataMatrix целиком:

```json
{"article": {
  "barcode": "0104610331214944215*e&&0IiceSok\u001d9100C4\u001d92dZWWjaB4mu0…==",
  "label":   "0121553149-0095-1",
  "address": "226"
}}
```

В нём есть непечатаемые разделители (`\u001d`), `*` и base64 — в QR на
этикетке 43×25 мм это не влезает и не сканируется. Поэтому `pickQrCode()`
берёт `label`, а `barcode` — только если `label` нет или он битый. Правило
для выбранного кода одно: печатный ASCII 32..126, до 64 символов
(`QR_PAYLOAD_RE`); сервер принимает любую такую строку в поле `qr`.

Проверено на реальном ответе КИЗ-товара: `label: "0121553149-0095-1"` →
QR = `0121553149-0095-1`; если `label` отсутствует, а `barcode` валиден
(`ii…`) — берётся он.

Резолвер срабатывает на каждый скан, поэтому печать по нему можно выключить
галочкой «По резолверу приёмки (GetResolveEntity)» (`resolve`).

Для перемещений (`TransferByBarcodeArticle` / `TransferPackingArticle`) номер
берётся из ответа — `transferSuccess.cell` / `success.cell`, причём в **двух**
видах (с 2.2.8):

```json
{"transferSuccess": {"cell": "382", "barcode": {"scanit": "ii15036578797"}}}
{"transferSuccess": {"cell": "Полка 88", "barcode": {"name": "ii8923223139"}}}
```

- `"382"`, `"163-1"` → **ячейка** (`kind: "cell"`), печатается как есть;
- `"Полка 88"` → **полка** (`kind: "shelf"`) → `-88`.

До 2.2.8 разбирался только вариант «Полка N», поэтому при перемещении в обычную
ячейку (`cell: "382"`) этикетка молча не печаталась. ШК для QR берётся из
`transferSuccess.barcode` (`scanit`/`name`), затем из корневого `barcode`,
затем `findBarcode`; иначе — из тела запроса.

`pageHook` (MAIN) перехватывает и запрос, и ответ:

1. на `open`/`send` (и в `fetch`) сохраняет URL и тело запроса;
2. на `load` парсит ответ → номер ячейки/полки (`parsePlacement`);
3. если в ответе нет `qr` — берёт `ii\d{9,14}` из тела запроса
   (`barcodeFromBody`: сначала `JSON.parse`, затем regex для form-urlencoded).

`findBarcode()` обходит объект до 8 уровней, ≤2000 узлов, ≤50 элементов
массива, ≤80 ключей.

В DOM-режиме ответов нет вообще, поэтому QR не печатается — для этикеток
«номер + QR» нужен режим автопечати `xhr` или `both`. Отладочный чек-лист:
`Movement/put/v2` больше не обрабатывается, смотри ответы
`Resolver/GetResolveEntity`. Кнопка «копировать»
используется только для генератора QR в popup, в автопечать она не попадает.
Полка перед печатью требует `features` c `shelf-dash`; если сервер старый —
событие с ошибкой «Обновите PrintNum: поддержка полок (-88) не найдена»,
ячейки продолжают печататься.

`background` дополнительно держит `printChain` (promise-цепочку), чтобы
этикетки уходили в порядке событий — сервер однопоточный.

### 4.8. `pageHook` (MAIN world)

- Зачем MAIN: перехват «нативных» `XMLHttpRequest`/`fetch` страницы нужен в её
  мире. Manifest-ключ `content_scripts[].world: "MAIN"` работает только с
  Chrome 111, а на Windows 7 максимум Chrome 109 → инъекция
  `chrome.scripting.executeScript({world:"MAIN", files:["pageHook.js"]})`
  (Chrome 95+).
- Инъекцию инициирует `sendPrintNum` сообщением `injectPageHook` (с backoff
  250·2ⁿ мс, до 5 попыток — service worker может ещё просыпаться).
- Guard от повторной инъекции: `window.__printNumHookV1`.
- Перехват: `XMLHttpRequest.prototype.open/send` (слушатель `load`,
  только 2xx, `responseURL`), `window.fetch` (клон ответа, `json()`).
- Вместе с URL запоминается **тело запроса** (`WeakMap`): из него берётся
  штрихкод товара, если в ответе его нет.
- Фильтр URL — `isInterestingUrl()` по правилам `DEFAULT_RULES` (`ozonRules.ts`);
  парсинг — `parsePlacement()` → `evaluateRules()`. Ошибки разбора глушатся,
  чтобы не ломать страницу.
- Dev: `window.PrintNumHook = {emit, parsePlacement, isInterestingUrl}`,
  лог `[PrintNum:hook] перехват установлен`.

Перехватываемые ответы (`src/utils/ozonPlacements.ts`):

| Эндпоинт Ozon (подстрока) | Поле | Результат |
|---|---|---|
| `…/MicroFFTransferApi/TransferByBarcodeArticle` | `transferSuccess.cell` | полка `-88` |
| `…/MicroFFTransferApi/TransferPackingArticle` | `success.cell` | полка `-57` (переупаковка) |
| `/p-api/inbound/Resolver/GetResolveEntity` | `article.address` | ячейка `1`, а QR — из `article.barcode` / `article.label` (`ii…` или номер отправления) |
| `/api2/article-tracking/Entity/full-info` | `article.address` (только возвраты: `Возврат-27` → `-27`) | `article.name` (номер отправления) |

**Возвраты (`Entity/Find` → `Entity/full-info`).** При работе с возвратами
Ozon сначала находит `entityId` запросом `POST /p-api/article-tracking/Entity/Find`
(`{"entity":{"id":"302334777851000","name":"0126029219-0319-5",…}}`),
а затем запрашивает
`GET /api2/article-tracking/Entity/full-info?entityId=…&entitySubType=ArticlePosting&entityType=Article`.
В ответе `article.address` = `"Возврат-27"`, `article.name` = номер
отправления, `article.statusGroup` = `"Return"`. `pageHook` перехватывает
`full-info` и печатает полку `-27` (QR — из `article.name` / `article.label`).
Обычные ячейки из `full-info` не печатаются: их уже отдают резолвер и
приёмка, чтобы не было дублей.

Дополнительно из **того же** ответа извлекается штрихкод товара
(`findBarcode`): обход JSON в глубину (≤6, ≤400 узлов) и первое совпадение
с `^ii\d{9,14}$`. Он попадает в `Placement.qr` и уходит в
`POST /print-number` — сервер печатает его как QR рядом с номером
(если включён `qrWithNumber`). Если ШК в ответе нет — печатается обычная
этикетка. В DOM-режиме `qr` нет (в разметке страницы ШК не берём).

`"Ozon Полка-88"` → `-88` (`shelfToCode`, поддерживает `Полка 88`,
`Полка—88` и т.п.). Тип (`cell`/`shelf`) определяется **по тексту**, а не по
сообщению страницы.

### 4.9. `sendPrintNum.content.ts`

- `runAt: "document_start"` — чтобы bridge был готов до первых XHR.
- `matches: https://turbo-pvz.ozon.ru/*`.
- Валидирует `postMessage`: `event.source === window`,
  `event.origin === location.origin`, `data.source === "PrintNum"`,
  `data.type === "PLACEMENT"`, затем `normalizePlacement`.
- Держит копию настроек `autoPrint` и слушает `storage.onChanged`.
- DOM-наблюдатель включается только на `workPathNames.recommendation`
  (`/receiving-v2/main`), при `mode` `xhr`/`off` не работает.
- При устаревшем контексте расширения (`!chrome.runtime.id`) молча выходит.
- Регистрирует эмулятор сканера (dev) и на `onSimulatedScan` отправляет номер
  в ту же цепочку (`origin:"scanner"`, антидубль 500 мс).

### 4.10. `labelCopy.content.ts`

- Слушает `click` в фазе capture на `document`.
- Поднимается от цели клика сразу к обёртке `[class*="_copyButton_"]`
  (`button` в цепочке не обязателен) и читает значение из
  `textarea[class*="_textarea_"]`.
- **Критично:** Ozon кладёт ШК в атрибут, а не в свойство:
  `<textarea value="ii8923223139">`. Для `<textarea>` content-атрибут `value`
  **не отражается** в `el.value` (там `""`), поэтому читается
  `el.value || el.getAttribute("value") || el.textContent`. Если textarea
  в разметке не окажется — ШК ищется регуляркой в тексте блока
  (`._target_` с видимым значением).
- Буфер обмена **не используется** (нет `clipboardRead`), текст уведомлений
  не парсится.
- Фильтр: только `^ii\d{9,14}$` (номер отправления `0114344617-0034-1` и
  название товара отсекаются) → `chrome.storage.local["lastCopiedLabel"]`.
- Селекторы частичные (`*=`) — имена классов Ozon содержат хэш сборки.
- Проверено на реплике разметки Ozon (все 6 кейсов: атрибут `value`, текст
  в textarea, отсутствие textarea, номер отправления, название товара,
  клик мимо блока).

### 4.11. Popup

`App.tsx` рендерит 7 компонентов по порядку:

1. **UpdateBanner** — баннер новой версии (из `latest.json` на GitHub Pages),
   кнопка «Обновить автоматически» (`POST /update/extension`) и ручная
   проверка обновлений; при уже применённой версии повторно не предлагает
   (`appliedVersion`, см. §4.18).
2. **StatusPrinting** — `GET /` → «Печать активна» / «Печать не активна»
   (подсказка «Проверьте, что приложение PrintNum запущено»).
3. **PrintSettingsPanel** — `GET /config`, `/papers`, `/listPrinters`,
   `/service`; переключатель `running`, принтер, размер этикетки, флаги
   `idNum`/`endLine`/`hybrid` + `expand` (порог виден только при `hybrid`),
   кнопка «Обновить», блок автозагрузки (`/service/install|uninstall`).
   Патчи оптимистичные: сначала локально, потом `POST /config`; при ошибке —
   перечитывание реального состояния. Fallback-список бумаги `["30*20"]`.
   Есть выбор **«Режим печати»** — `gdi` / `escpos` (raw ESC/POS) — и для
   `escpos`: «Зазор, мм», «Сдвиг вправо, мм», «Транспорт», «IP принтера».
   Есть чекбоксы **«QR товара рядом с номером»** (`qrWithNumber`),
   **«Шахматка (экономия термоголовки)»** (`checker` + `checkerMm`, мм) и
   **«Обводка по контуру»** (`outline` + `outlineMm`, мм).
4. **AutoPrintPanel** — режим (`xhr`/`dom`/`both`/`off`), «Полки (-88)»,
   «При упаковке», `dedupeMs`, предупреждение при старом сервере, последнее
   событие автопечати, настройки приёмки по скану (`receiveUrl` и JSON-пути).
5. **RulesPanel** — «Правила перехвата Ozon»: активный конфиг и источник
   (`встроенные`/`rules.json`/локальный импорт), URL `rules.json`, импорт и
   сброс к `DEFAULT_RULES`, песочница разбора, захват нераспознанных ответов
   (см. §7.1).
6. **DebtorsPanel** — база должников (`debtors`): CRUD, импорт/экспорт JSON,
   диагностика `debtorStats`, галки блокировки кнопки выдачи (`debtorBlockGiveout`)
   и блокировки ШК не с выдачи (`scanGuard`, см. §4.17).
7. **BarcodeGenerator** — ввод текста, SVG-превью, кнопки «Печать через
   PrintNum» (HTTP POST `/print-barcode`) и «Печать из браузера», подхват
   `lastCopiedLabel`.

Тёмная тема: `App` ставит класс `dark` на `<html>` по
`prefers-color-scheme` (Tailwind `darkMode: ["class"]`).

Скриншоты для магазина в репозитории больше не хранятся (удалены как
неиспользуемые — `publish/*`, `light|dark/home.png`).

Иконки расширения лежат в `public/icon/` и попадают в `manifest.icons`.
Это важно: WXT ищет `publicDir` в **корне проекта**, поэтому прежняя
папка `src/public/` в сборку не попадала совсем (иконок в manifest не было).

### 4.12. QR-этикетка ii — генерация в браузере (WASM, ветка research)

Панель «QR-этикетка ii» (`BarcodeGenerator.tsx`) строит этикетку
`[QR] ii… [QR]` **в браузере** WASM-движком (`engine.buildBarcode()` —
тот же C-код `src/label.c + qr.c + canvas.c + tspl.c`, собранный в wasm32):

- превью — точный PBM-растр из движка на canvas (никакого SVG-дубликата;
  бывший `qrLabel.ts` удалён);
- «Печать через PrintNum» → готовые TSPL-байты уходят в службу
  `POST /print-raw` (служба — только транспорт); GDI-служба без `/print-raw`
  отвечает 404 — панель подсказывает взять TSPL-сборку;
- «Печать из браузера» → `window.print()` с PNG из того же PBM;
- валидация текста: только ASCII 32–126 (`validateQrText`).

В `main` (2.6.2) панель пока печатает через `POST /print-barcode` (рендер в
C-службе) и использует SVG-превью `qrLabel.ts`; переход на WASM — в ветке
`research/wasm-browser-tspl` (см. `docs/research/wasm-browser-tspl.md`).

### 4.13. Native Messaging — удалён (только HTTP)

Раньше в расширении был клиент native messaging (`utils/nativeMessaging.ts`,
host `ru.printnum.host`, разрешение `nativeMessaging` в manifest). C-служба
команду `--native-host` и регистрацию host-манифеста **никогда не реализовывала**,
поэтому каждый вызов «Печать через PrintNum» сначала падал в native, а потом
уходил на HTTP. Модуль, разрешение и native-ветка в `BarcodeGenerator` удалены:
единственный транспорт — HTTP на `127.0.0.1:5000`.

Если native messaging понадобится (печать без открытого порта):

1. вернуть `nativeMessaging` в `permissions` (`wxt.config.ts`);
2. добавить в `wWinMain` режим `--native-host`: 4-байтовый little-endian
   префикс длины + JSON в stdin/stdout;
3. зарегистрировать host-манифест (реестр Windows или
   `~/.config/google-chrome/NativeMessagingHosts/ru.printnum.host.json`);
4. поддержать команды `ping`, `print-number`, `print-barcode`,
   `status-printer`, `list-printers`;
5. вернуть клиентский модуль и fallback на HTTP в `BarcodeGenerator`.

### 4.14. Удалённые функции (история)

Раньше в проекте были **QR-команды**, **автоскрипты** и **настройки
видимости** для Ozon. Их код существовал только на страницах и никогда не
отображался в UI (popup-панели не были подключены к `App.tsx`), поэтому
функционал удалён вместе со вспомогательными модулями. Восстановить можно
только из git-истории (коммиты до `f0ba5e9`).

Что именно было (для понимания, если тянуть обратно):

| Функция | Раздел Ozon | Поведение |
|---|---|---|
| Выдать заказ/всё (без пакета, M, L) | `/orders`, `/orders/session` | «Взять в работу» → выбор пакета → «Выдать» |
| Оплатить заказ | `/orders/session` | выбор пакета → «Провести оплату» |
| Отказ от товара | `/orders/session` | «Проверить» → «На проверке» → «К выдаче» → причина |
| «С рекомендацией» | `/receiving-v2/main` | переключить тумблер |
| Автоскрипты | `/outbound` | «Упаковки Ozon нет» / «Перенести тарники» |
| Скрытие UI | все страницы | меню, уведомления, возвраты, баннеры |

Триггером служило сканирование QR-кода в нужном разделе (ID и таблицы
действий были в `constants.ts`), настройки — массивы имён в
`chrome.storage.local` (`other`, `autoscripts`, `qrCodes`, `returns`).

Удалено вместе с ними: 12 content-скриптов (`hide*`, `qr*`, `autoscript*`),
popup-панели (`Help`, `qrCommands`, `autoscript`, `SettingSection`, `hide/*`),
`components/{accordion,opeTabURL}.tsx`, `hooks/useStorageState.ts`,
`utils/{find,listener,code128}.ts`, печатные листы `qrCodes.pdf/docx`,
а также сидирование этих списков в `background.ts`.

### 4.15. Dev-инструменты

- **Эмулятор сканера** (`utils/scannerSimulator.ts`, только `import.meta.env.DEV`).
  Важно: расширение **не слушает `keydown`** — `PrintNumScanner.simulate()`
  печатает через свой колбэк `onSimulatedScan`, а обычный `dispatchEvent`
  в консоли страницы только «печатает» клавиши в сфокусированное поле Ozon.
  Эмулятор принимает только номера ячеек (`163-1`, `-88`); `ii…` он
  намеренно пропускает («пропущено (текстовая ячейка)») — товарные ШК
  печатаются через `/print-barcode` или `/print-number` с полем `qr`.

  ```js
  // консоль страницы Ozon, контекст "PrintNum" (иначе is not defined)
  PrintNumScanner.simulate("123-47");
  PrintNumScanner.simulateSequence(["123-47", "500-47"], 1500);
  ```
  Генерирует реальные `keydown` на `window` + Enter; в prod-сборке кода нет.
- **`PrintNumScan`** (MAIN world, доступен в консоли страницы `top` —
  `pageHook` инжектится именно туда):

  ```js
  PrintNumScan.pick("78060603-0180-1");                       // один «скан»
  PrintNumScan.pickList(["ii20391124108", "57"], 1500);        // серия
  ```

  Что делает: посимвольно шлёт `keydown`/`keyup` (как HID-сканер), пишет
  символ в сфокусированный `input`/`textarea` через нативный сеттер + событие
  `input` (иначе React/Ozon не увидит текст), затем `Enter`. Дальше идёт
  обычный путь Ozon: его запрос → ответ резолвера → `pageHook` → печать.

  Требование: **сначала кликнуть в поле сканирования** на странице (если
  активен `body`, Ozon ввод проигнорирует).

- **`window.PrintNumHook`** (dev, MAIN world): `emit`, `parsePlacement`,
  `isInterestingUrl`, `findBarcode`.
- Логи: `[PrintNum:auto]` (service worker), `[PrintNum:hook]` (страница),
  `[PrintNum:label]`, `[PrintNum:scanner]`.
- Порт: `extension/.env` → `VITE_PRINTNUM_PORT`, затем **пересборка**.

### 4.16. Горячая клавиша Ctrl+O — вкл/выкл печати

`hotkeyToggle.content.ts` (Ozon, `document_start`, capture-фаза):

- `Ctrl+O` (и `Cmd+O` на macOS, `Ctrl+Shift+O` как альтернатива) —
  `GET /config` → `POST /config {"running": !running}`;
- в правом верхнем углу появляется плашка на 2.5 с:
  «Печать включена» (зелёная) / «Печать выключена» (красная);
  при недоступной службе — «PrintNum не запущен»;
- `preventDefault()` вызывается, но `Ctrl+O` — браузерный шорткат «открыть
  файл»: если Chrome всё равно показывает диалог, используйте
  `Ctrl+Shift+O` (обработчик не требует отсутствия Shift);
- состояние то же, что у чекбокса в popup (`running`), поэтому это взаимно
  обратимо; повторные нажатия защищены флагом `busy`, автоповтор клавиши
  игнорируется (`event.repeat`).

Проверка без Ozon (тот же собранный content script, инъекция в страницу):
`Ctrl+O` → `defaultPrevented: true`, `GET /config`, `POST {"running":false}`,
плашка «Печать выключена»; второе нажатие → `{"running":true}`, «Печать
включена». Подтверждено и на живой службе: `running` в `GET /config`
переключился.

### 4.17. Должники (локальная база + проверка и блокировка выдачи)

> С версии **2.2.0** проверка блокирует выдачу, а не только предупреждает.

**Задача:** при выдаче заказа предупредить, что клиент не оплатил.

**Данные.** `pageHook` разбирает ответы выдачи (`utils/ozonSessions.ts`):

- `/api2/giveout/Sessions` — сессии: `sessionId`, `clientId`,
  `clientShortName` («Алексей М.»), флаги (`allPrepaid` и т.п.);
- `/api2/giveout/Postings?sessionId=…` — отправления этой сессии
  (`postingNumber`, `barcode` и т.п.);
- связка: `sessionId` из URL `Postings` → `clientId` из `Sessions` → все коды
  отправлений этой сессии. Если `Postings` пришёл раньше `Sessions`, коды
  буферизуются (`pendingBySession`) и досылаются после;
- дополнительно пары «clientId ↔ номер отправления» ищутся в любом ответе,
  чей URL содержит `/giveout/`, `/inbound/` или `/Resolver/` (вдруг Ozon
  положит их рядом);
- `clientId` у Ozon — число до 18+ цифр, а `JSON.parse` округляет его
  (2^53). Если точность потеряна, пары берутся из **сырого текста ответа**
  (`extractSessionOrdersFromText`) — без потери разрядов.

**База.** `chrome.storage.local.debtors` — массив
`{id, clientId, name?, note?, at}`. Редактируется в popup, панель «Должники»:
добавить / изменить (клик по записи) / удалить, импорт и экспорт JSON
(`[{clientId, name?, note?}]` или просто `["123","456"]`).

**Проверка.** `debtorWatch.content.ts` держит пары в памяти (≤3000) и слушает
сообщение `ORDER` от `pageHook` (код отправления из ответа резолвера).
Совпадение с отправлением должника → красная плашка на 8 секунд:

```
Не оплачено!
Алексей М. (89018041)
Отправление: 78060603-0180-1
```

Имя берётся из записи должника, иначе из `clientShortName` сессии.

- сравнение терпимое: полный номер, без последнего сегмента
  (`78060603-0180`), `ii…` (`codeMatches`);
- база перечитывается по `storage.onChanged` — перезапуск не нужен;
- проверка работает независимо от режима автопечати (пока расширение активно
  на странице, `pageHook` внедрён).

**Блокировка выдачи.** Когда клиент сессии в базе должников, расширение
блокирует кнопку завершения выдачи (`utils/giveoutGuard.ts`). В интерфейсе ПВЗ
для неоплаченного заказа она называется **«Провести оплату»** (плюс «Выдать»,
«Завершить», «Подтвердить»): ставим `disabled` и `pointer-events: none`, гасим
клик в capture-фазе, показываем красный баннер «Выдача заблокирована:
<shortName> (должник)» и **незакрывающуюся плашку** с именем из ответа Ozon
(висит, пока оператор не нажмёт ×). Проверка включается тремя триггерами:

| Триггер | Источник | Когда срабатывает |
|---|---|---|
| Код выдачи `<clientId>*<NNNN>` (например `89367626*0328`) | поле сканера | сразу при вводе, ещё до ответа API |
| Ответ `order-condition/Session/search-v2` | `clientInfo.id` + `clientInfo.shortName` | после поиска по коду |
| Сессия + отправления | `Sessions` + `Postings` | при открытии сессии выдачи |

Блокировку можно выключить: popup → «Должники» → «Блокировать кнопку «Выдать»
у должника» (ключ `chrome.storage.local.debtorBlockGiveout`, по умолчанию `true`).
Галка запоминает последнего должника: выключили → блокировка снята, включили
обратно → блокировка возвращается на уже выбранные предметы (иначе кнопка
оставалась активной). Само снятие — только по явному вводу кода другого клиента
в поле сканера: фоновые ответы API блокировку не снимают (иначе должник мог
«разблокироваться» сам). Крестик закрывает только плашку, кнопка остаётся
заблокированной.

**Блокировка ШК, которого нет на выдаче.** `pageHook` перед отправкой запроса
сверяет штрихкод со списком товаров «на выдаче» текущей сессии:

- список берётся из `Postings` (`pvzState === "ReadyToGiveout"`); в набор
  попадают `label`, `name`, `orderNumber`, `displayBarcode1` и `barcodes[]`;
  товары `InRoute` и прочие в список не входят;
- проверка работает **только на экране выдачи**: путь `/orders/session(-new)/<id>`
  (или `/orders…` с `sessionId` в query). На **приёмке**, полках и в списке
  заказов она не вмешивается — там сканы уходят в Ozon как обычно;
- под перехват попадают запросы, чей URL похож на сканирование
  (`/Resolver/`, `/barcode`, `/scan`, `order-condition/Session/search`);
- если в теле/URL есть ШК и его нет в наборе — запрос **не уходит в Ozon**:
  `fetch` получает `404 {result:"NotFound"}`, XHR — `loadend` без отправки,
  оператор видит плашку «ШК не найден на выдаче» с кодом;
- пока список сессии не загружен, проверка не мешает (запросы проходят).

Настройка передаётся из isolated world в `pageHook` рукопожатием:
content script отвечает `SETTINGS { scanGuard }` на `SETTINGS_REQUEST` от
`pageHook` (иначе сообщение терялось: content script стартует раньше инъекции).

**По умолчанию выключено** (`chrome.storage.local.scanGuard = false`): резолвер —
это тот же путь, по которому печатаются этикетки, и блокировка ломала печать
товаров не «на выдаче» (`InRoute`, хранение). Включается в popup → «Должники» →
«Блокировать ШК, которых нет на выдаче (может мешать печати этикеток)».
Настройка уходит в `pageHook` сообщением `SETTINGS { scanGuard }`.

**Перехват засыла (`foreignGuard`, по умолчанию ВКЛ).** Галка — popup →
«Автопечать при размещении» → «Перехват засыла».
Перед отправкой запроса приёмки (по умолчанию
`/p-api/inbound/Receive/ReceiveByScanV2`, подстрока настраивается в popup)
расширение проверяет, для какого ПВЗ предназначено отправление:

1. `POST /p-api/article-tracking/Entity/Find`
   `{name: "<ШК>", entityType: "GRPC_ENTITY_TYPE_ARTICLE", isManualInput: false}`
   → `entity.id` (для отправлений поле `entityType` в ответе — `PROTON_ENTITY_TYPE_ARTICLE`);
2. `GET /api2/article-tracking/Entity/full-info?entityId=<id>&entitySubType=ArticlePosting&entityType=Article&imageSize=800`
   → `article.destinationPlaceName` (значение `entityType` — **`Article`**, не protobuf-имя);
3. сравнение с `store.name` из `/api2/stores/current` («МИНСК_89»).

Не совпало → `ReceiveByScan` **не отправляется**, показывается красная плашка
«Приёмка заблокирована · Отправление предназначено для: <destinationPlaceName> ·
Ваш ПВЗ: <свой>», этикетка не печатается. Совпало (или проверить не удалось) →
запрос уходит как обычно, старая плашка снимается.

Детали: Bearer-токен переиспользуется из исходящих запросов страницы
(`Authorization`), а при 401 обновляется через `POST /api2/stores/select-v2`
(в ответе поле `token`) и запрос повторяется; имя ПВЗ кешируется из
`stores/current`; проверка ограничена 1500 мс и при любой ошибке пропускает
запрос (fail-open) — приёмка не встаёт.

**Что печатается на приёмке.** В `ReceiveByScanV2` `label` (`ii…`) приходит
прямо в `article.articles[].article.label`; он используется как QR, а если его
нет — fallback на номер отправления из `Entity/Find`.

Если в ответе несколько объектов (`article.articles[]`), берутся **только
отправления**: `article.typeName === "Отправление"` или
`uiArticleType === "GRPC_UI_ARTICLE_TYPE_POSTING"`. Контейнеры («Картонная
коробка», без `position`) игнорируются, чтобы их `label` не попал в QR:

| Перехват засыла | Этикетка |
|---|---|
| ВКЛ | ячейка из ответа приёмки (по JSON-пути) + QR = `label` из ответа, иначе `entity.name` из `Entity/Find` |
| ВЫКЛ | только ячейка из ответа приёмки, **без QR** |

URL-подстрока и JSON-пути (`receiveUrl`, `receiveAddressPath`, `receiveQrPath`)
задаются в popup → «Автопечать при размещении» → «Приёмка по скану: URL и поля
ответа»; поддерживаются массивы `[*]`/`[0]`/`[]` и вложенные поля через точку.

Для QR на этикетке в службе должен быть включён `qrWithNumber` («QR рядом с
номером» в «Настройках печати»), иначе `/print-number` QR проигнорирует.

**Диагностика.** Попап показывает строку
`Из ответов Ozon: отправлений N, клиентов M` (ключ `debtorStats`, пишет
`debtorWatch`). Если `отправлений 0` — Ozon ещё не отдал ни одной пары
«клиент ↔ отправление», и проверка сработать не может: нужен ответ, где рядом
лежат `clientId` и номер отправления (обычно это запросы выдачи после скана).

**Ограничения.** Разбор ответов эвристический: имена полей у Ozon не
гарантированы. Если предупреждения не появляются — смотрите в консоли
`[PrintNum:debt] …` и структуру ответов (`/giveout/`, `/inbound/`,
`/Resolver/`).

---

### 4.18. Распространение: GitHub Releases (self-hosted)

Магазины расширений (Edge/Chrome) требуют объяснять проверяющему, что без
локальной службы расширение не работает, поэтому основной канал — свои релизы.

**Сборка файлов.** `./scripts/release.sh` (или `SKIP_BUILD=1`) кладёт в
`dist/release/`:

| Файл | Содержимое |
|---|---|
| `PrintNum-<ver>-windows.zip` | папка `PrintNum/`: `extension/`, `printnum-win7.exe`, `config.json`, `install.ps1`, `update-extension.ps1`, `README.txt` |
| `printnum-extension-<ver>.zip` | только `output/chrome-mv3`, `manifest.json` в корне архива |
| `printnum-win7.exe`, `config.json` | GDI-служба отдельно |
| `install.ps1`, `update-extension.ps1` | установщик и helper автообновления (Windows PowerShell) |
| `printnum-tspl-<ver>-windows.exe`, `printnum-tspl-<ver>-linux` | TSPL-служба для Windows и Linux (добавляет `release.yml`) |
| `printnum-tspl-<ver>-macos` | TSPL-служба для macOS — только если macOS-джоба успела до публикации (`continue-on-error`; в v2.6.0 ассета нет из-за гонки `publish`/`macos` — `docs/improvement-plan.md` P2-1) |
| `SHA256SUMS.txt` | `shasum -a 256` по архивам/exe/ps1 |

**Установка.** `install.ps1` берёт последний релиз через GitHub API, качает
`*-windows.zip`, распаковывает в `%LOCALAPPDATA%\PrintNum` (конфиг старой
установки сохраняется), запускает `printnum-win7.exe`, проверяет
`127.0.0.1:5000`, кладёт путь к папке расширения в буфер и открывает
`chrome://extensions`. Прав администратора не требует, реестр не трогает.

**Автоматизация.** `.github/workflows/release.yml` на тег `v*` (и вручную с
`dry_run`): mingw-w64 + zip + gcc + libusb, `npm ci`, `tsc --noEmit`,
`release.sh`, затем `build_linux.sh` и `build_win.sh` (TSPL-бинарники
раскладываются как `printnum-tspl-<ver>-*`), проверка «`manifest.json` в корне
архива», «нет `api-ms-win-crt` в exe» и наличие TSPL-файлов. Отдельная джоба
`macos` собирает `printnum-mac` с `continue-on-error: true`; `publish`
(`needs: [build]`) добавляет его и пересчитывает `SHA256SUMS.txt`, если он уже
есть на момент публикации. Гонка `publish`/`macos` — известная проблема
(`docs/improvement-plan.md` P2-1): в v2.6.0 macOS-бинарник в релиз не попал. Публикация —
`softprops/action-gh-release` с файлами и текстом установки.

**Обновление у пользователя.** Автоматически: баннер в popup → «Обновить
автоматически» → `POST /update/extension` (GDI-служба запускает
`update-extension.ps1`; macOS/Linux-TSPL — нативный `curl` + `unzip`;
Windows TSPL — `501`). Вручную: распаковать новый архив поверх папки
(сохранив `config.json`) → в `chrome://extensions` нажать «Обновить» →
**перезагрузить вкладку Ozon** (иначе работает старый `pageHook`). В Chrome
Web Store обновление ставит сам браузер.

**Страницы.** `docs/` (GitHub Pages, Source: `main` / `docs`) — `index.html`,
`install.html`, `privacy.html`; политика конфиденциальности для магазинов:
`https://sergeikabak.github.io/cPrintNum/privacy.html`.

## 5. Связь сервер ↔ клиент

Это самый важный раздел: «полноценная связь» = совпадают адрес, порт, контракт
и версия API.

### 5.1. Транспорт и адресация

| Параметр | Сервер | Клиент |
|---|---|---|
| Транспорт | HTTP/1.1, без keep-alive | `fetch` из popup и service worker |
| Адрес | `INADDR_LOOPBACK` (`127.0.0.1`) | `http://127.0.0.1:${PORT}` |
| Порт | `DEFAULT_PORT 5000` (константа в C) | `VITE_PRINTNUM_PORT` (build-time), дефолт `5000` |
| Разрешения браузера | — | `host_permissions`: `http://127.0.0.1/*`, `https://turbo-pvz.ozon.ru/*`, `https://sergeikabak.github.io/*` (`localhost` нет) |
| CORS | `Access-Control-Allow-Origin: *` + методы/заголовки | не требуется для host_permissions, но не мешает |
| Авторизация | отсутствует | отсутствует |

Следствия:

- `127.0.0.1` покрыт `host_permissions`; IPv6 (`[::1]`) — нет.
- Смена порта требует правки **двух** мест: `DEFAULT_PORT` в C + пересборка,
  `VITE_PRINTNUM_PORT` + `npm run build`. Порт расширения вшивается в бандл.
- На macOS порт 5000 часто занят AirPlay Receiver (`ControlCenter`) -
  он отвечает `403` на `/`. `wine-ctl.sh status` различает это по ответу
  `{"status": true}`; сервер всё равно может забиндиться на `127.0.0.1:5000`.
- **Никогда не менять `API_BASE` на `localhost`**: на macOS `localhost`
  резолвится в `::1`, где слушает AirPlay (ControlCenter) и отвечает `403`.
  Проверено на Chrome 158: `fetch("http://127.0.0.1:5000/")` из popup и
  service worker расширения работает (200), `fetch("http://localhost:5000/")`
  даёт `403` от ControlCenter. LNA/PNA в Chrome 158 запрос к `127.0.0.1` из
  расширения с `host_permissions` не блокируют.
- `./wine-ctl.sh stop` / `wineserver -k` гасят службу полностью: после этого
  popup честно показывает «Печать не активна». Перед проверкой связи —
  `./wine-ctl.sh start` (или запустить exe на Windows).

### 5.2. Полный список запросов клиента

| Кто | Когда | Запрос | Ожидание | Поведение при ошибке |
|---|---|---|---|---|
| `StatusPrinting` | открытие popup | `GET /` | `200` | «Печать не активна» |
| `PrintSettingsPanel` | открытие popup | `GET /config`, `/papers`, `/listPrinters`, `/service` | `200` | «Приложение PrintNum не запущено», поля заблокированы |
| `PrintSettingsPanel` | любое изменение | `POST /config` (частичный) | `200` + полный конфиг | текст ошибки, перечитывание `GET /config` |
| `PrintSettingsPanel` | кнопка автозагрузки | `POST /service/install` \| `/service/uninstall` | `200` | текст ошибки |
| `AutoPrintPanel` | открытие popup | `GET /config` | `200`, `features` | `shelfSupported = null` (без предупреждения) |
| `autoPrint.handleAutoPrint` | размещение товара | `GET /config` (кэш 30 с) | `features` | `null` — возможности неизвестны: полка всё равно печатается, ячейки печатаются без проверки |
| `autoPrint.handleAutoPrint` | размещение товара | `POST /print-number` (`text`, `qr?`) | `200 OK` | событие с `ok:false` + `lastAutoPrintEvent` |
| `BarcodeGenerator` | «Печать через PrintNum» | `POST /print-barcode` | `200 OK` | «PrintNum недоступен…» / «вернул ошибку N» |

Ответы `503` (служба выключена, принтер не выбран/offline) расширение
показывает как ошибку печати — это нормальный сценарий, а не «нет связи».

### 5.3. Матрица совместимости

| Сервер | Расширение | Что работает |
|---|---|---|
| новый (`features` c `shelf-dash`) | новый | всё: ячейки, полки, QR, настройки, автозагрузка, автообновление |
| старый (без `features`) | новый | ячейки и QR работают; полки блокируются с подсказкой «Обновите PrintNum»; в AutoPrintPanel — предупреждение |
| новый | старый | всё, что умел старый (ячейки, QR); новые поля конфига сервер принимает, но старое расширение их не показывает |
| нет сервера | любой | popup: «Печать не активна»; печать: сетевые ошибки в `lastAutoPrintEvent`; настройки не редактируются |
| сервер, порт ≠ порт расширения | любой | связи нет (fetch на закрытый порт) |

TSPL-служба дополнительно объявляет `tspl-raw` и `tspl-font` — расширение их
пока не использует (важно только `shelf-dash`).

Версионирование: сервер объявляет возможности через `features` в
`GET /config` и ответе `POST /config`; расширение проверяет их перед
использованием нового поведения. Это единственный механизм feature-flag.

### 5.4. Диагностика: симптом → причина → что делать

| Симптом | Вероятная причина | Проверка | Решение |
|---|---|---|---|
| popup «Печать не активна» | служба не запущена / другой порт / AirPlay на 5000 | `curl -s http://127.0.0.1:5000/` | запустить exe; `./wine-ctl.sh start` + `status`; не путать с `403` от ControlCenter |
| «не видит сервер» после `wine-ctl.sh stop` | `wineserver -k` убил службу (это не «перезапуск») | `lsof -nP -iTCP:5000 -sTCP:LISTEN` | снова `./wine-ctl.sh start` |
| пустой ответ / `403` при запросе | в конфиге клиента `localhost` вместо `127.0.0.1` | `curl -s http://localhost:5000/` → `403` | использовать `127.0.0.1` (как в `api.ts`) |
| `503 stopped` | `running:false` | `GET /config` → `running` | включить в popup/`POST /config {"running":true}` |
| `503 no printer` | `printer:""` | `GET /config`, `GET /listPrinters` | выбрать принтер в popup |
| `503 printer offline` | spooler: OFFLINE/ERROR/paper out/jam, или `WORK_OFFLINE` | `GET /status-printer` | включить принтер/убрать offline |
| `400 not a cell number` | в `/print-number` ушёл текст с кириллицей/ШК | лог `lastAutoPrintEvent`, консоль | печатать только ячейки/полки; QR — через `/print-barcode` |
| `400 non-ascii` | в QR-этикетку попала кириллица | текст в BarcodeGenerator | только ASCII 32..126 |
| полки не печатают, подсказка «Обновите PrintNum» | нет `features:["shelf-dash"]` | `GET /config` | обновить exe |
| автопечать молчит | `autoPrint.mode = off`, не та страница, выключены `shelf`/`packing`, дедуп | `chrome.storage.local.autoPrint`, `lastAutoPrintEvent` | выбрать режим `xhr`, открыть нужный раздел |
| после обновления расширения ничего не ловится | старые content scripts/pageHook в открытой вкладке | консоль: `Extension context invalidated` | перезагрузить вкладку Ozon (F5) |
| нет QR на этикетке (в превью тоже) | 1) режим автопечати `dom` (ответов нет) 2) `qrWithNumber` выключен 3) в ответе Ozon нет ШК (`ii…`) | лог: `Печать без QR: …` или `ПРЕВЬЮ без QR: …`; popup: «— QR нет: ШК не найден» | переключить режим на `xhr`/`both`, включить `qrWithNumber`; проверить `GET /config` |
| raw-печать: `500 print failed` | спулер не открыл принтер (`OpenPrinter`) или не соединился TCP | лог: `RAW ESC/POS: N байт — ошибка отправки` | проверить имя принтера в Windows (spooler) или `rawHost`/`rawPort` (tcp) |
| raw-печать: этикетка съезжает | неверный зазор или сдвиг | `labelGapMm`, `rawXOffsetMm` | подстроить в popup; при накоплении сдвига откалибровать принтер |
| нет шахматной заливки | `checker:false` в конфиге | `GET /config` → `checker` | включить «Шахматка» в popup (раньше этого не было в UI) |
| шахматка есть, но цифры пропали | `checker:true` + `outline:false` (старый баг: заливались все клетки) | демо `--demo-file` /`--demo-cell-qr` | обновить exe (исправлено в `checker_fill`); либо включить «Обводка по контуру» |
| ШК не подставляется в поле генератора | значение лежит в атрибуте `value`, а код читал только `.value`; либо старый content script | консоль вкладки: `[PrintNum:label] подхвачен штрихкод: ii…` | обновить сборку, перезагрузить расширение и вкладку; проверить `chrome.storage.local.lastCopiedLabel` |
| этикетка пустая/смещена | размер бумаги в драйвере ≠ `paper` | настройки принтера Windows | выставить тот же размер |
| popup показывает «не запущено», а `curl` работает | порт расширения ≠ порт сервера | `extension/.env`, `DEFAULT_PORT` | синхронизировать и пересобрать расширение |
| `POST /config` «ничего не меняет» | ключ/тип не поддержан mini-JSON | `GET /config` после патча | см. §3.5 (только известные ключи, числа без минуса) |

### 5.5. Чек-лист «связь полная»

```bash
# 1. Сервер поднят и отвечает контрактом
cd cPrintNum
./wine-ctl.sh start
curl -s http://127.0.0.1:5000/            # {"status": true}
curl -s http://127.0.0.1:5000/config      # ... "features":["shelf-dash"]

# 2. Контракт целиком (27 проверок, включая CORS/валидацию/полки)
./wine-ctl.sh test

# 3. Расширение собирается и типизируется
cd extension && npm run compile && npm run build
python3 -c "import json;m=json.load(open('output/chrome-mv3/manifest.json'));print(m['host_permissions']);print([c['js'] for c in m['content_scripts']])"

# 4. В браузере
#  - chrome://extensions → загрузить output/chrome-mv3 (или npm run dev)
#  - открыть popup: «Печать активна», принтер и размер подтянулись из /config
#  - Ozon → размещение товара → lastAutoPrintEvent = ok, принтер печатает
```

---

## 6. Инварианты и подводные камни

1. **Сервер не должен требовать CRT.** Любой новый вызов (`malloc`, `printf`,
   `qsort`, `snprintf`) сломает сборку/совместимость с Win7. Использовать
   `HeapAlloc`, `wsprintfW`, свои утилиты; проверять `objdump -p | grep crt`.
2. **`build.sh` не должен получить `-fdata-sections`** — PE раздувается.
3. **Порт 5000 зашит в C.** Меняя его, менять `VITE_PRINTNUM_PORT` и
   пересобирать расширение.
4. **`/print-number` принимает только цифры/дефис/пробел.** Любая новая
   семантика (полки, КГТ) должна проходить эту валидацию или менять её
   осознанно (и тогда обновлять `features`).
5. **Полка = ведущий дефис.** Не вводить отдельный эндпоинт, не сломав
   обратную совместимость; новый сервер обязан отдавать `shelf-dash`.
6. **Печать не ретраится.** Повтор HTTP-запроса = лишняя этикетка.
   Порядок обеспечивает `printChain` в background.
7. **Один запрос — одно соединение.** Не рассчитывать на keep-alive/сессии.
8. **Лимиты: GDI — тело ≤ 4096, JSON ≤ 8192, принтеров ≤ 8; TSPL —
   `JSON_CAP 32768`, `BODY_MAX 8192`; `papers` ≤ 16 везде.** Большие данные
   (например, список принтеров на терминальном сервере) усекаются.
9. **`features` не сохраняется в `config.json`** — только в API-ответах.
10. **`filterEntrypoints` — единственный переключатель сборки** content-скриптов.
    Файл в `src/entrypoints/` сам по себе в сборку не попадает.
11. **`pageHook` — MAIN world через `executeScript`**, потому что Chrome 109
    (Win7) не умеет `world` в manifest. Не «оптимизировать» до manifest-ключа.
12. **`sendPrintNum` работает с `document_start`**, поэтому любой код не должен
    трогать `document.body` без проверки (иначе TypeError до `main`).
13. **Все сетевые вызовы клиента «мягкие»**: отсутствие сервера — штатное
    состояние, а не исключение. Сохранять это поведение.
14. **Popup не должен зависеть от disabled-модулей**: `App.tsx` импортирует
    7 компонентов (`UpdateBanner`, `StatusPrinting`, `PrintSettingsPanel`,
    `AutoPrintPanel`, `RulesPanel`, `DebtorsPanel`, `BarcodeGenerator`);
    возврат функций = импорт + запись в `filterEntrypoints`.
15. **Кириллица нигде в печати не поддерживается** (ни Code128, ни QR, ни
    `/print-number`). Текстовые ячейки (`Возврат-1`) отбрасываются на клиенте
    (`CELL_CODE_RE`: 1–4 цифры в каждой части, макс. 9999) и на сервере.
16. **Селекторы Ozon хэшируются** (`_copyButton_o3a5g_142`) — использовать
    частичные (`*=`), все они собраны в `utils/constants.ts`.

---

## 7. Рецепты изменений

| Задача | Где менять | Не забыть |
|---|---|---|
| Новый эндпоинт | `handle_request()` в C (+ `read_request`, если нужны поля) | обновить §3.7 и `api.ts`; прогнать `wine-ctl.sh test` |
| Новая настройка печати | `Config` + `cfg_defaults` + `cfg_load`/`cfg_apply_json` + `cfg_to_json` | UI в `PrintSettingsPanel`, тип `PrintSettings`, дефолт в `config.json`/`dist` |
| Новая возможность API | `cfg_to_api_json()` → `features` | проверка в `autoPrint.ts`/панелях |
| Новый перехват Ozon | `ozonRules.ts` (`DEFAULT_RULES`; правило = URL + JSON-пути) | `isInterestingUrl` берёт URL из правил; тест через `PrintNumHook.emit` / `evaluateRules` |
| Новый DOM-селектор | `utils/constants.ts` (`SELECTORS`) | проверить на `example.html` (дамп Ozon) |
| Новая панель popup | `entrypoints/popup/*` + импорт в `App.tsx` | стили Tailwind, тёмная тема |
| Включить QR/автоскрипты/скрытие | `wxt.config.ts` `INCLUDED_ENTRYPOINTS` (+ панель в `App.tsx`) | перезагрузить вкладки Ozon |
| Поменять геометрию QR-этикетки | `draw_qr_label_core` / `label.c` (C; в research-ветке он же в WASM — превью не дублируется) | в `main` — синхронно с `qrLabel.ts` (0.5/0.125/4/6 мм, 88 px) |
| Поменять формат номера ячейки | `is_printable`-блок в `handle_request` (там же лимит 4 цифры) + `prepare_label_data` | клиент: `CELL_CODE_RE`, `normalizePlacement` |
| Вернуть native messaging | `wWinMain` (`--native-host`) + клиентский модуль + `permissions` (см. §4.13) | host-манифест, реестр/каталог хостов |

Обязательные проверки перед сдачей (уровни L0–L3, чек-лист PR, правила CI и матрица
«тип изменения → что проверить») — в
[`docs/development-rules.md`](./docs/development-rules.md).

### 7.1. Как поправить/добавить URL Ozon (эндпоинт)

Ozon меняет пути и структуры ответов. Ниже — где всё лежит и как
добавить/починить перехват за 10 минут.

**Где лежат правила и URL:**

| Файл | Что там |
|---|---|
| `extension/src/utils/ozonRules.ts` | **`DEFAULT_RULES`** — встроенные правила (URL + JSON-пути + transforms); `evaluateRules(url, data, rules)`; `normalizeRulesConfig()` — валидация `/rules.json`; helpers `shelfToCode`, `extractJsonPath`, `findBarcode`, `pickQrCode`, `cellOrShelf`; ключи `RULES_CONFIG_KEY`/`RULES_URL_KEY` |
| `extension/src/utils/rulesStore.ts` | загрузка `rules.json` (TTL 30 мин, ETag, таймаут 5 с), хранение последнего хорошего конфига в `chrome.storage.local.rulesConfig`, fallback на `DEFAULT_RULES` |
| `docs/rules.json` (в корне репозитория) | публикуемый конфиг для `DEFAULT_RULES_URL = https://sergeikabak.github.io/cPrintNum/rules.json` |
| `extension/src/utils/ozonPlacements.ts` | `parsePlacement()` (динамическое правило приёмки + `evaluateRules`), `normalizePlacement()`, `isInterestingUrl()`, `DEFAULT_RECEIVE_EXTRACTION`, справочник `OZON_ENDPOINTS` |
| `extension/src/entrypoints/pageHook.unlisted.ts` | `ENTITY_FIND`, `ENTITY_FULL_INFO`, `STORES_CURRENT`, `STORES_SELECT`; `shouldHandle()`; вызов `parsePlacement()` |
| `extension/src/utils/ozonSessions.ts` | `SESSIONS_ENDPOINT`, `POSTINGS_ENDPOINT`, `SEARCH_ENDPOINT` (должники/выдача) |
| `extension/src/utils/autoPrintSettings.ts` | `receiveUrl` / `receiveAddressPath` / `receiveQrPath` в настройках (меняются из popup без сборки) |

Текущие перехватываемые URL (в `DEFAULT_RULES`, для сверки):

| URL-подстрока | `id` правила | Что берём |
|---|---|---|
| `/MicroFFTransferApi/TransferByBarcodeArticle` | `transfer-by-barcode` | `transferSuccess.cell` → ячейка/полка, QR из `transferSuccess.barcode.*` |
| `/MicroFFTransferApi/TransferPackingArticle` | `transfer-packing` | `success.cell`, QR из `success.barcode.*` |
| `/p-api/inbound/Receive/ReceiveByScanV2` | динамическое `receive-by-scan` из `receiveUrl` (popup) | `article.articles[*].article.position.address` + `.label` |
| `/p-api/inbound/Resolver/GetResolveEntity` | `resolve` | `article.address` + `article.label`/`barcode` |
| `/api2/article-tracking/Entity/full-info` | `return-full-info` | возвраты: `article.address` (`Возврат-27` → `-27`), QR из `article.name` |
| `/p-api/article-tracking/Entity/Find` | `pageHook`: `ENTITY_FIND` | используется стражем `foreignGuard` (id → full-info), не печатает |
| `/api2/stores/current`, `/api2/stores/select-v2` | `pageHook`: `STORES_CURRENT/SELECT` | название ПВЗ и Bearer-токен для `foreignGuard` |

**Шаг 1. Найти URL и ответ.** В Chrome → DevTools → Network → Fetch/XHR,
повторить действие в Ozon (скан/открытие карточки). Скопировать:
- URL эндпоинта (путь без хоста и query — например `/api2/article-tracking/Entity/full-info`);
- тело запроса (метод, JSON) — важно для `POST`;
- фрагмент JSON-ответа, где лежат номер ячейки/полки и ШК/QR.

**Шаг 2. Добавить правило в `DEFAULT_RULES`** (`ozonRules.ts`):

```ts
{
  id: "my-endpoint",
  endpoint: "myEndpoint",
  match: { urlContains: "/api2/…/NewEndpoint" }, // или urlRegex
  cell: { paths: ["article.address"], mode: "auto" }, // auto | shelfOnly | cellOnly
  qr: { paths: ["article.label", "article.barcode"], deepSearch: true },
  dedupe: "none",
  // необязательно: filter: [{ path: "article.statusGroup", equals: "Return" }],
  // transform: [{ regex: "^Возврат-(\\d{1,4})$", replace: "-$1" }]
}
```

Больше **не нужно** править `isInterestingUrl()` / `parsePlacement()`:
URL попадает в префильтр и в разбор автоматически из `match`.
Подстрока должна быть уникальной и стабильной (без `entityId`, query и
хэшей сборки).

**Шаг 3. Если эндпоинт нужен для должников/выдачи** — добавить в
`shouldHandle()` (`pageHook.unlisted.ts`), это отдельный контур, не печать.

Правила разбора:
- `text` должен проходить валидацию сервера: **только цифры/дефис/пробел,
  1–4 цифры в части** (`163-1`, `-88`). Кириллицу и слова сервер не примет —
  поэтому `Возврат-27` → `shelfToCode` → `-27` (режим `shelfOnly`).
- Полка = ведущий дефис (`-27`), `kind: "shelf"`; ячейка — `163-1`,
  `kind: "cell"`.
- `mode: "auto"` — полка или ячейка; `"shelfOnly"` — только полка;
  `"cellOnly"` — только ячейка (как резолвер).
- QR проверяется `QR_PAYLOAD_RE` (печатный ASCII 32..126, ≤ 64);
  `deepSearch: true` добавляет fallback `findBarcode` (`ii…`).
- Если печать должна быть только для подмножества (как возвраты
  `Возврат-N`) — `mode: "shelfOnly"` или `filter`.
- Пути к значениям — как в `extractJsonPath` (`a.b`, `a.b[*].c`, `a.b[0].c`).

**Шаг 4. Проверить.**

```bash
cd extension
npm run compile && npm run build
```

В браузере: перезагрузить расширение (`chrome://extensions`) и **F5 на
вкладке Ozon** (иначе останется старый `pageHook`). Проверить консоль
вкладки: `[PrintNum:hook]`, `[PrintNum:auto]`, `[PrintNum:foreign]`.
Без сканера можно вызвать из консоли MAIN-world:
`PrintNumScan.pick("ii…")` (вкладка должна быть в фокусе поля скана) или в
dev-сборке `PrintNumHook.emit({text:"163-1",kind:"cell",…})`.
Быстрая проверка парсера без браузера — esbuild-бандл с вашим JSON:

```bash
npx esbuild /tmp/test.ts --bundle --platform=node --format=cjs \
  --alias:@=./src --outfile=/tmp/test.cjs && node /tmp/test.cjs
# внутри: parsePlacement(url, sampleJson, "xhr")
```

**Шаг 5. Обновить документацию** — таблицы в §4.8 «Перехватываемые
ответы», «Откуда берётся QR товара», и при необходимости рецепты в §7.

**Обновление правил без пересборки расширения (rules.json).**

- Источник по умолчанию: `https://sergeikabak.github.io/cPrintNum/rules.json`
  (файл `docs/rules.json`, публикуется workflow `Pages` при push в `main`).
- Свой URL можно задать в `chrome.storage.local.rulesUrl` (строка) — без
  пересборки, если домен есть в `host_permissions` (сейчас это только
  `sergeikabak.github.io`; для другого домена нужен релиз с правкой
  `wxt.config.ts`).
- Background (`rulesStore.ts`) раз в 30 мин (или при первом запуске)
  запрашивает JSON, валидирует `normalizeRulesConfig` и кладёт в
  `chrome.storage.local.rulesConfig`. Битый JSON/HTTP-ошибка → остаётся
  предыдущий конфиг (поле `error` в `rulesConfig`), а если его нет —
  встроенные `DEFAULT_RULES`.
- `debtorWatch` при старте/изменении storage пушит `rules` в `pageHook`
  сообщением `SETTINGS`; `pageHook` вызывает `isInterestingUrl` /
  `parsePlacement` с активными правилами.
- Чтобы обновить правило в Ozon: отредактировать `docs/rules.json` →
  закоммитить в `main` → Pages задеплоит → расширение подхватит при
  следующем запросе (TTL 30 мин или перезагрузка вкладки).

**Панель «Правила перехвата Ozon» в popup** (`RulesPanel.tsx`):

- статус активного конфига: источник (`встроенные` / `rules.json (сеть)` /
  `локальный импорт`), число правил, дата `updatedAt`, время обновления,
  ошибка загрузки, если была;
- поле «URL rules.json» (пишется в `chrome.storage.local.rulesUrl`, пусто —
  `DEFAULT_RULES_URL`) и кнопка «Проверить» (принудительный `rulesRefresh`);
- импорт JSON правил файлом/вставкой → валидируется `normalizeRulesConfig`
  и сохраняется как `source:"local"` (авто-обновление его не перетирает,
  пока не нажать «Проверить»); «Сбросить к встроенным» возвращает
  `DEFAULT_RULES`;
- песочница: URL ответа + JSON → показывает, подходит ли URL и что
  распознано (`parsePlacement`), без реальной печати;
- **захват нераспознанных ответов** (`rulesCapture`): при включённом
  чекбоксе `pageHook` складывает последние 20 ответов `/api2/` и `/p-api/`,
  которые не подошли ни под одно правило и не относятся к служебным
  контурам (сессии/выдачи/магазины/Entity/Find), в
  `chrome.storage.local.rulesCaptured` (`[{url, at, json}]`, JSON до 60 КБ,
  дедуп по url+json). В панели — счётчик, список URL и кнопки «Скачать
  JSON» / «Очистить». Присланный файл → добавляем правило в
  `docs/rules.json`.

**Если Ozon просто переименовал путь** — меняется одна строка
`match.urlContains` в `DEFAULT_RULES` (или `receiveUrl` в настройках).
Если поменялась структура JSON — правится `cell.paths` / `qr.paths` в
правиле; код движка трогать не нужно. Следующий этап — вынести
`DEFAULT_RULES` в загружаемый `rules.json` (GitHub Pages / файл в popup),
чтобы вообще не пересобирать расширение.

---

## 8. Проверка и тесты

### CI/CD (GitHub Actions)

| Workflow | Когда | Что делает |
|---|---|---|
| `.github/workflows/ci.yml` | push в любую ветку, PR, вручную | 5 job'ов (`windows-smoke` стартует после `server`, остальные — параллельно; см. ниже) |
| `.github/workflows/release.yml` | тег `v*`, `workflow_dispatch` (`dry_run`) | сборка релиза (GDI + TSPL Linux/Windows, macOS — `continue-on-error`) + публикация GitHub Release |
| `.github/workflows/pages.yml` | push в `main` с изменениями в `docs/` | деплой страниц на GitHub Pages |

Job'ы `ci.yml` (5):

- **server** — `SKIP_EXTENSION=1 ./build.sh` (MinGW), затем проверки:
  нет `api-ms-win-crt` в импортах (иначе Win7 не запустит), subsystem
  `Windows GUI` у `printnum-win7.exe`,
  компиляция с `-Wall -Wextra` без единого предупреждения; exe уходят
  артефактом;
- **windows-smoke** — на `windows-latest`, `needs: server`: берёт exe и `config.json`
  из артефакта, гоняет CLI-демо (`--demo-file`, `--demo-qr`, `--demo-cell-qr`,
  `--raw-dump`, `--raw-dump-barcode`), запускает реальный exe и проверяет HTTP API
  на `127.0.0.1:5000`, `previewDir` → BMP (344×200), сохранение `config.json`
  в `%APPDATA%\PrintNum`;
- **tspl-linux** — `tests/test_core.c` (`gcc -O2 -Wall -Wextra -Werror`),
  `sh cPrintNum/tests/smoke_tspl.sh`, кросс-сборка Windows
  (`CC=x86_64-w64-mingw32-gcc ./build_win.sh`), сборка `./build_linux.sh` и
  проверка `dist/printnum-linux --list-printers`;
- **tspl-macos** — `./build_mac.sh` + юнит-тест ядра (`clang`);
- **extension** — `npm ci` → `npm run format:check` → `npm run compile` →
  `npm run build` → проверка манифеста (MV3, semver, описание ≤132, иконка 128,
  только `storage`/`scripting`, никаких `localhost`/`<all_urls>` в
  `host_permissions`) → `npm run pack:store -- --no-build` (архив с `manifest.json`
  в корне); артефакты.

Smoke-тестов API под Wine в CI нет: `wine` с i386-архитектурой на раннере ставится
минутами и подвисает на `apt`, а окружение ПВЗ (принтер + драйвер Windows)
не воспроизвести. В CI его частично закрывают `windows-smoke` (реальный exe)
и `tests/smoke_tspl.sh` (Linux, транспортная заглушка). Полный 27-проверочный
набор — локально: `./wine-ctl.sh start && ./wine-ctl.sh test`.

Тег для релиза: `git tag vX.Y.Z && git push origin vX.Y.Z` (workflow `Release` соберёт Windows/Linux/macOS-бинарники, расширение и архивы; macOS-бинарник попадает в релиз, только если macOS-джоба с `continue-on-error` собралась — см. §4.18).

### Локальный минимум

Автотесты: `tests/test_core.c` (ядро TSPL) и `tests/smoke_tspl.sh` (CLI + HTTP
с транспортной заглушкой). Практический минимум:

| Что | Команда |
|---|---|
| Сборка GDI exe + расширения + архив | `./build.sh` (`SKIP_EXTENSION=1` — только exe); цель — Windows 7 x64 |
| Сборка TSPL (Windows / macOS / Linux) | `./build_win.sh` (нужен MinGW-w64), `./build_mac.sh` (Xcode CLT), `./build_linux.sh` (gcc + `libusb-1.0-0-dev`) |
| Где взять MinGW | macOS: `brew install mingw-w64`; Debian/Ubuntu: `apt install mingw-w64`; Fedora: `dnf install mingw64-gcc` |
| Юнит-тест ядра TSPL | `gcc -O2 -Wall -Wextra -Werror -Isrc src/qr.c src/canvas.c src/tspl.c tests/test_core.c -o /tmp/test_core && /tmp/test_core` |
| Smoke TSPL (CLI + HTTP) | `sh tests/smoke_tspl.sh` (Linux/macOS, нужен curl) |
| Живой сервер (GDI) | `./wine-ctl.sh start` / `stop` / `status` / `logs` / `reset` |
| Контракт API (27 проверок) | `./wine-ctl.sh test` (проверено: `27 passed, 0 failed`); адрес задаётся `PRINTNUM_URL` — можно проверить службу на Windows/другой машине: `PRINTNUM_URL=http://192.168.1.20:5000 ./wine-ctl.sh test` |
| Форматирование | `cd extension && npm run format` (prettier, стиль в `.prettierrc.json`); проверка — `npm run format:check` |
| Отступы/переносы во всех редакторах | `.editorconfig` в корне (C — 4 пробела, TS/JSON/YAML — 2) |
| Типы расширения | `cd extension && npm run compile` (сейчас 0 ошибок) |
| Сборка расширения | `npm run build` → `output/chrome-mv3` |
| Демо-этикетка без принтера | `wine printnum-win7.exe --demo-file "45" label.bmp` (служба собрана как GUI-подсистема: сообщения идут в лог, результат — файл) |
| Демо QR-этикетки | `wine printnum-win7.exe --demo-qr "ii19382868529" label.bmp` |
| Демо «номер + QR товара» | `wine printnum-win7.exe --demo-cell-qr "163-1" "ii19382868529" label.bmp` → `zbarimg` декодирует ШК |
| Разбор ответов Ozon + `findBarcode` | esbuild-бандл теста в node: 13 проверок (ячейка, полка, без ШК, глубокий ШК, мусор, бюджет обхода) |
| E2E через расширение без бумаги | `POST /config {"previewDir":"C:\\PrintNum\\preview"}` → печать из Ozon → в папке `label_<текст>_<тики>.bmp` (TSPL — `.pbm`) |
| TSPL-дамп и PBM без принтера | `./dist/printnum-mac --tspl-dump "163-1" "ii19382868529" out.tspl`; `./dist/printnum-mac --pbm "163-1" "ii19382868529" out.pbm` |
| RAW-поток ESC/POS | `--raw-dump "163-1" "ii…" label.bin` → разобрать байты: `ESC @`, `GS v 0` (344×200), `ESC J` (3 мм); растр декодируется `zbarimg` |
| Предупреждения C (`-Wextra`) | `x86_64-w64-mingw32-gcc … -Wall -Wextra …` → **0 предупреждений** |
| Корректность QR-энкодера | `sips -s format png label.bmp --out q.png && zbarimg -q --raw q.png` → `ii19382868529` |
| Типы без мёртвых locals | `npx tsc --noEmit --noUnusedLocals --noUnusedParameters` → 0 ошибок |
| Сквозной тест без сканера | dev-сборка + `PrintNumScanner.simulate("123-47")` |

Проверено на текущем состоянии: `./build.sh` — 0 ошибок/0 предупреждений
(`-Wall -Wextra`), `./wine-ctl.sh test` — `27 passed, 0 failed`,
`npm run compile` и `npm run build` — без ошибок, `manifest.icons` на месте,
QR-этикетка декодируется `zbarimg` в исходное значение.

Покрытие `wine-ctl.sh test`: `GET /`, `/config`, `/papers`, `/listPrinters`,
`/status-printer`, `/service`; `POST /config`; полка `-88` (доходит до `503`,
т.е. валидна); отказы `Возврат-1`, `Прямой поток - 5`, `ii…`, `---`, пусто,
`--`, `-`, `-8a` (все `400`); `OPTIONS` → `204`; `404`; наличие
`features:["shelf-dash"]`.

---

## 8.1. Производительность: что сделано

Все оптимизации проверены побайтовым сравнением вывода: демо-этикетки
(`1`, `12`, `1234`, `163`), QR-этикетка и ESC/POS-поток **идентичны**
версии до оптимизаций; smoke 27/27.

Сервер (`printnum-win7.c`):

| Было | Стало |
|---|---|
| `measure_ink`: новый DC+bitmap 768×384 (~880 КБ) и буфер на каждый вызов | переиспользуемый `g_ink` (DC/bitmap/буфер), bitmap по размеру текста |
| `apply_checker_with_outline`: bitmap со всей этикетки + 2 карты (`black`, `edge`) | `g_chk` + область только bbox текста (+радиус контура); `edge` считается на месте |
| каждый `Print`-путь создавал свой DC/bitmap; QR-режим — ещё один | единая `LabelSurface` (`surf_begin`/`surf_read`/`surf_blit`) для GDI, ESC/POS и демо |
| печать рисовала прямо на printer DC (сотни `TextOut`/`PatBlt` в драйвер) | рендер в память + один `BitBlt` на этикетку |
| `draw_qr`: `PatBlt` на каждый модуль | горизонтальные серии: один `PatBlt` на серию |
| QR пересчитывался на каждую печать | LRU-кэш 8 матриц (`qr_image`) — печать разных ШК по очереди не пересчитывает QR |
| `GetDIBits` по нескольку раз на этикетку | один `surf_read` на этикетку |
| stride при чтении пикселей брался из scratch-буфера | считается по `biWidth` (`read_stride`): иначе после широкой этикетки узкая читалась со сдвигом |
| `status_printer` открывал принтер на каждый `GET /status-printer` | кэш 1 с (`printer_online_cached`), перед печатью — прямая проверка |
| `ByteBuf` рос удвоениями | одна резервация под расчётный размер потока |

Расширение:

| Было | Стало |
|---|---|
| `findBarcode`: `Object.values(...).slice()` на каждом уровне JSON | обход без временных массивов, счётчик узлов вместо объекта |
| `findBarcode` вызывался до проверки размещения | сначала дешёвая проверка ячейки/полки, потом поиск ШК |
| две записи в `chrome.storage.local` на печать | один `set()` с обоими ключами |
| `MutationObserver` создавался всегда и срабатывал на каждую мутацию | создаётся только в режимах `dom`/`both`, вызовы схлопываются через microtask |
| смена режима не пересоздавала observer | переключение `autoPrint.mode` пересобирает состояние |

Что осталось неоптимизированным осознанно: однопоточный HTTP-сервер
(последовательность печати важнее), mini-JSON (конфиг мал), `scpy/scat`
(не горячий путь), сетевой обмен (доминирует спул/принтер).

## 9. История, устаревшее, мёртвый код

Что изменилось и почему в README больше нет старых обещаний:

- **Rust/Slint/tiny_http версия** (`src-printnum/`) и **Python/Flask**
  (`amvera/`) удалены из рабочей папки. Графический интерфейс (окно Slint)
  больше не поддерживается: приложение — только служба, окно не создаётся. Этот README описывает **обе**
  C-службы (GDI и TSPL, см. §3.16–3.17) и расширение. Упоминания `printnum.exe` относятся к прежнему
  Rust-бинарнику — сейчас артефакты называются `printnum-win7.exe`,
  `printnum-tspl-<ver>-windows.exe`, `printnum-tspl-<ver>-linux`, `printnum-tspl-<ver>-macos`.
- **`PRINTNUM_PORT`, `.env`, `--dry-run`, `--tui`, `--service-status`,
  `--install-autostart`** — возможности Rust-версии. В C-сборке их **нет**:
  порт фиксирован, dry-run только через `PRINTNUM_DRY_RUN` для CLI,
  автозагрузка — служба Windows `PrintNum` (`--install-service` /
  `POST /service/install` / `install.ps1 -Service`).
- **Code128 удалён**: `/print-barcode` печатает комбинированную QR-этикетку.
  Поля `moduleMm`/`heightMm` игнорируются.
- **`docs/*`** (`first-run.md`, `emulation-testing.md`, `native-messaging.md`,
  `frontend-reference.md`, `preact-vs-vanilla.md`) удалены; их актуальные
  части перенесены сюда.
- **Native Messaging** описано в старом README как рабочее — в C-службе оно
  **не реализовано**, поэтому клиент и разрешение `nativeMessaging` удалены:
  работаем только через HTTP (см. §4.13).
- **КГТ-логика** (`is_kgt`) в C присутствует, но недостижима из-за валидации
  `/print-number`.
- **Шахматка без обводки** (`checker:true, outline:false`) раньше заливала
  белым все клетки прямоугольника — этикетка выходила без цифр. Исправлено:
  `checker_fill()` гасит только каждую вторую клетку.
- **Удалённый код расширения** (недостижим из семи собираемых entrypoint'ов):
  12 content-скриптов (`hide*`, `qr*`, `autoscript*`), popup-панели
  (`Help`, `qrCommands`, `autoscript`, `SettingSection`, `hide/*`),
  `components/{accordion,opeTabURL}.tsx`, `hooks/useStorageState.ts`,
  `utils/{find,listener,code128}.ts`, `src/main.css`, `components.json`,
  `eslint.config.js` (без зависимостей не запускался), `pnpm-lock.yaml`,
  `src/public/*` (иконки, скриншоты, `qrCodes.pdf/docx`) и сидирование
  legacy-списков в `background.ts`.
- **Иконки**: WXT ищет `publicDir` в корне проекта, поэтому прежняя
  `src/public/` не попадала в сборку — `manifest.icons` отсутствовал.
  Иконки перенесены в `public/icon/` и теперь попадают в manifest.
- **`example.html` / `example_files/`** — дамп реальной страницы Ozon
  (600+ КБ, 120+ CSS), нужен только для изучения разметки; в `.gitignore`.
  Оставлен намеренно (не восстанавливается из git).
- **`printnum-diag.exe`** — вторая, консольная сборка (`-mconsole`), удалена:
  тот же код, а консоль нужна была только для отладки. Диагностика теперь:
  `%APPDATA%\PrintNum\log.txt`, режимы `--demo-*`/`--raw-dump` (результат —
  файл) и `./wine-ctl.sh test`.
- **`compile_commands.json`** — в `.gitignore` (внутри абсолютные пути и
  sysroot MinGW). Для clangd генерируется локально: `compiledb make -n` или
  `bear`; поддерживать свой генератор флагов не стали — он копировал
  `build.sh` и уже разошёлся с ним один раз.
- **Один лок-файл** (`package-lock.json`, npm); `pnpm-lock.yaml` удалён.
  `esbuild` остаётся в devDependencies: без него `tsc --noEmit` падает на
  типах `vite.esbuild` в `wxt.config.ts` (проверено).
- **Исправленные устаревшие утверждения (2.6.0):** «2 job'а в CI» → 5 джоб;
  `http://localhost/*` в `host_permissions` (в манифесте его нет, CI валит
  сборку за `localhost`); «`checker` — дефолт кода `false`» → `true` в обеих
  службах; TSPL-движок «в ветке `feat/tspl-crossplatform`» → в `main` с 2.5.0;
  «`App.tsx` рендерит 4 панели» → 7 компонентов; `build.sh` «собирает два exe»
  → один; `-Os` → `-O2`.

---

## 10. Глоссарий

| Термин | Значение |
|---|---|
| **Ячейка** | место хранения Ozon, печатается как `163-1`; на этикетке крупно `163.` (+ `-1` при `idNum`) |
| **Полка** | `Ozon Полка-88` → `-88`; ведущий дефис = маркер полки, отдельного эндпоинта нет |
| **КГТ** | крупногабаритный товар, `КГТ-123`; в C-сборке недостижимо (валидация) |
| **`hybrid`** | гибридный формат: при номере ≥ `expand` печатается крупно вторая часть (`600-1` → крупно `1.`) |
| **`expand`** | порог `hybrid` (по умолчанию 500) |
| **`endLine`** | `false` — точка в конце, `true` — подчёркивание |
| **`idNum`** | показывать часть после дефиса мелким шрифтом |
| **`checker` / `checkerMm`** | шахматная заливка цифры и размер клетки (экономия термоголовки) |
| **`outline` / `outlineMm`** | сплошной контур по краю глифа и его толщина |
| **`tsplFont`** | шрифт номера в TSPL-службе: `"raster"` (по умолчанию) или встроенный `"1"`…`"8"` |
| **`features`** | список возможностей сервера в API (GDI: `["shelf-dash","qr-number","qr-module-px"]`; TSPL — плюс `"tspl-raw"`, `"tspl-font"`), в файл не пишется |
| **`Placement`** | нормализованное событие печати: `{text, kind: cell\|shelf, endpoint, origin, dedupe, raw}` |
| **`origin`** | источник события: `xhr` (pageHook), `dom` (наблюдатель), `scanner` (эмулятор/dev) |
| **`runAt: document_start`** | content script запускается до разбора DOM страницы |
| **MAIN / ISOLATED world** | мир страницы (перехват XHR) / изолированный мир расширения |
| **`filterEntrypoints`** | белый список WXT: какие файлы `src/entrypoints` попадут в сборку |

---

## Лицензия и авторы

- Проект: **MIT**.
- QR-энкодер: [Project Nayuki qrcodegen](https://www.nayuki.io/page/qr-code-generator-library) — MIT,
  © Project Nayuki.
- Расширение: автор **Кирилл** (Telegram: `@aim_stars`).
- Chrome Web Store: «PrintNum — Печать Ячеек (Ozon)».
