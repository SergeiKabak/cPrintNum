# PrintNum

[![CI](https://github.com/SergeiKabak/cPrintNum/actions/workflows/ci.yml/badge.svg)](https://github.com/SergeiKabak/cPrintNum/actions/workflows/ci.yml)
[![Release](https://github.com/SergeiKabak/cPrintNum/actions/workflows/release.yml/badge.svg)](https://github.com/SergeiKabak/cPrintNum/releases/latest)
[![Pages](https://github.com/SergeiKabak/cPrintNum/actions/workflows/pages.yml/badge.svg)](https://sergeikabak.github.io/cPrintNum/)

Печать номеров ячеек и складских этикеток Ozon: служба печати (Windows GDI/ESC-POS;
TSPL — Windows, macOS, Linux) + браузерное расширение для `turbo-pvz.ozon.ru`.

> 📋 **Статус и план работ:** [`cPrintNum/docs/status-and-roadmap.md`](./cPrintNum/docs/status-and-roadmap.md)
> — что сделано в 2.6.2, что дальше, бэклог и известные проблемы.
>
> 📘 **Вся документация проекта — в [`cPrintNum/README.md`](./cPrintNum/README.md).**
> Это единая база знаний (для людей и ИИ-агентов): карта файлов, контракт API,
> логика этикеток и QR, автопечать, диагностика связи сервер ↔ клиент,
> инварианты и рецепты изменений.
>
> 🧭 **Матрица платформ и возможностей:** [`cPrintNum/docs/platform-matrix.md`](./cPrintNum/docs/platform-matrix.md)
> · **Правила разработки и обязательные проверки:** [`cPrintNum/docs/development-rules.md`](./cPrintNum/docs/development-rules.md)
> · **Инструкция для ИИ-агентов:** [`AGENTS.md`](./AGENTS.md)

## Структура репозитория

```
./                          # корень репозитория (SergeiKabak/cPrintNum)
├── cPrintNum/                # весь проект
│   ├── printnum-win7.c       # GDI/ESC-POS служба (Windows, single-file, без CRT)
│   ├── src/                  # кроссплатформенный TSPL-движок: main.c, qr.c,
│   │                         #   canvas.c, tspl.c, transport_{win,mac,linux}.c
│   ├── build.sh              # Windows GDI exe (MinGW-w64, -nostdlib, без CRT)
│   ├── build_win.sh          # Windows TSPL exe → dist/printnum-win7.exe
│   ├── build_mac.sh          # macOS TSPL → dist/printnum-mac (clang, IOKit/CUPS)
│   ├── build_linux.sh        # Linux TSPL → dist/printnum-linux (gcc + libusb-1.0)
│   ├── wine-ctl.sh           # запуск/тест GDI-службы под Wine на macOS
│   ├── tests/                # test_core.c, smoke_tspl.sh, test_transport_stub.c
│   ├── scripts/              # install.ps1, update-extension.ps1, release.sh
│   ├── config.json           # рабочий конфиг сборки
│   ├── dist/                 # готовые exe + config.json + zip (+ release/)
│   ├── docs/                 # features.md, status-and-roadmap.md, platform-matrix.md,
│   │                         #   development-rules.md, privacy.md, edge-store-listing.md
│   └── extension/            # клиент: WXT + Preact + TypeScript
├── AGENTS.md                 # краткая инструкция для ИИ-агентов
└── README.md                 # этот файл (точка входа)
```

## Быстрый старт

```bash
# GDI/ESC-POS служба (Windows 7 x64, кросс-компиляция на macOS/Linux)
cd cPrintNum
brew install mingw-w64
./build.sh
./wine-ctl.sh start        # живой прогон под Wine
./wine-ctl.sh test         # smoke-тест API (27 проверок)

# TSPL-служба (нативная сборка под текущую ОС)
./build_mac.sh                                 # macOS → dist/printnum-mac
./build_linux.sh                               # Linux → dist/printnum-linux (нужен libusb-1.0-0-dev)
CC=x86_64-w64-mingw32-gcc ./build_win.sh       # Windows → dist/printnum-win7.exe

# тесты TSPL-ядра и smoke (Linux/macOS)
gcc -O2 -Wall -Wextra -Werror -Isrc src/qr.c src/canvas.c src/tspl.c tests/test_core.c -o /tmp/test_core && /tmp/test_core
sh tests/smoke_tspl.sh

# клиент
cd extension
npm install
npm run dev                # → output/chrome-mv3
```

На Windows: взять готовый архив из
[Releases](https://github.com/SergeiKabak/cPrintNum/releases/latest)
(`PrintNum-<версия>-windows.zip`) или собрать `./build.sh` — он кладёт `cPrintNum/dist/PrintNum-<версия>-windows.zip`
(папка `PrintNum/`: `extension/`, exe, `config.json`, `install.ps1`, `update-extension.ps1`, `README.txt`).
Запустить `printnum-win7.exe`, загрузить расширение, выбрать принтер и размер
этикетки в popup. Служба слушает `http://127.0.0.1:5000`.

На macOS/Linux: взять `printnum-tspl-<версия>-macos` / `printnum-tspl-<версия>-linux`
из Releases или собрать `./build_mac.sh` / `./build_linux.sh`; запустить бинарник,
выбрать принтер (`./dist/printnum-mac --list-printers`) и загрузить то же
расширение. Проверка без принтера: `--tspl-dump`, `--pbm`, `previewDir` → PBM.

## Установка (для оператора ПВЗ)

Готовые сборки — в [Releases](https://github.com/SergeiKabak/cPrintNum/releases/latest):

| Файл | Что это |
|---|---|
| `install.ps1` | установка одной командой (Windows): скачивает, распаковывает в `%LOCALAPPDATA%\PrintNum`, запускает службу, открывает `chrome://extensions`. С ключом `-Service` — ставит службу Windows `PrintNum` (автозапуск при загрузке, работает без входа в систему) |
| `update-extension.ps1` | helper автообновления расширения (вызывается службой по `POST /update/extension`) |
| `PrintNum-<ver>-windows.zip` | всё в одной папке (Windows GDI): `extension/` + exe + `config.json` + `install.ps1` + `update-extension.ps1` + `README.txt` |
| `printnum-extension-<ver>.zip` | только расширение, `manifest.json` в корне (Chrome / Edge / Opera) |
| `printnum-win7.exe`, `config.json` | только GDI-служба печати |
| `printnum-tspl-<ver>-windows.exe` | TSPL-служба для Windows (альтернатива GDI) |
| `printnum-tspl-<ver>-linux` | TSPL-служба для Linux (x86_64, libusb) |
| `printnum-tspl-<ver>-macos` | TSPL-служба для macOS (если macOS-джоба релиза собралась — `continue-on-error`) |
| `SHA256SUMS.txt` | контрольные суммы |

Пошаговая инструкция с картинками:
**<https://sergeikabak.github.io/cPrintNum/install.html>** ·
[политика конфиденциальности](https://sergeikabak.github.io/cPrintNum/privacy.html)

Требования по платформам:

- **Windows 7 SP1 x64 и новее** — GDI/ESC-POS служба (`printnum-win7.exe`) или TSPL
  (`printnum-tspl-<ver>-windows.exe`), Chrome/Edge/Opera 109+, принтер этикеток
  в системе. Для обычного запуска права администратора не нужны. Для установки
  службы Windows (`install.ps1 -Service` или `printnum-win7.exe --install-service`)
  нужны права администратора; служба `PrintNum` стартует при загрузке
  компьютера и работает в фоне без входа пользователя.
- **macOS 12+** — TSPL-служба (`printnum-tspl-<ver>-macos`; сборка — Xcode CLT,
  clang, IOKit/CoreFoundation/CUPS), то же расширение.
- **Linux x86_64** — TSPL-служба (`printnum-tspl-<ver>-linux`; сборка — gcc +
  `libusb-1.0-0-dev`, для доступа к USB без root — udev-правила), то же расширение.

Матрица платформ (транспорты, автозагрузка, автообновление, превью) — в
[`cPrintNum/docs/platform-matrix.md`](./cPrintNum/docs/platform-matrix.md).

Автозагрузка службы: `POST /service/install` (Windows — служба Windows (SCM)
`PrintNum` с автозапуском при загрузке, macOS — LaunchAgent
`com.printnum.service.plist`, Linux — заглушка). Автообновление распакованного
расширения: кнопка «Обновить автоматически» в popup → `POST /update/extension`
(Windows GDI — `update-extension.ps1`, macOS/Linux TSPL — нативно, Windows TSPL —
`501`).

### Как выпустить релиз

```bash
cd cPrintNum
./scripts/release.sh          # → dist/release/ (архивы + SHA256SUMS)
git tag vX.Y.Z && git push origin vX.Y.Z   # CI соберёт и опубликует сам
```

Две сборки службы:

- **GDI/ESC-POS** — `printnum-win7.c` → `printnum-win7.exe` (`./build.sh`,
  кросс-компиляция MinGW-w64 на macOS/Linux, `-nostdlib` без CRT, подсистема
  Windows GUI): только Windows 7 SP1 x64+, драйвер GDI или RAW ESC/POS.
- **TSPL** — `src/` → `dist/printnum-win7.exe` (`./build_win.sh`),
  `dist/printnum-mac` (`./build_mac.sh`), `dist/printnum-linux` (`./build_linux.sh`):
  Windows / macOS / Linux, печать через спулер, CUPS или USB (IOKit/libusb).

`.github/workflows/release.yml` на тег `v*` собирает GDI exe (MinGW), расширение
(WXT), прогоняет `tsc`, TSPL-сборки Linux/Windows (`build_linux.sh`, `build_win.sh`),
проверяет архивы (manifest в корне, нет CRT-зависимостей) и публикует GitHub
Release. Отдельная джоба `macos` собирает `printnum-mac` с
`continue-on-error: true` — при недоступном macOS-раннере бинарник в релиз не
попадёт (см. release-body). Есть ручной запуск `workflow_dispatch` с `dry_run`
(сборка и проверка без публикации).

## CI/CD

| Workflow | Триггер | Что делает |
|---|---|---|
| [`ci.yml`](./.github/workflows/ci.yml) | push в любую ветку, PR, вручную | 5 джоб: `server`, `windows-smoke`, `tspl-linux`, `tspl-macos`, `extension` (см. ниже) |
| [`release.yml`](./.github/workflows/release.yml) | тег `v*`, `workflow_dispatch` | сборка GDI + TSPL (Linux/Windows, macOS — `continue-on-error`) + расширение; GitHub Release с архивами, exe, `install.ps1`, `SHA256SUMS.txt` |
| [`pages.yml`](./.github/workflows/pages.yml) | изменения в `docs/` | деплой `docs/` на GitHub Pages (`install.html`, `privacy.html`) |

| Джоба `ci.yml` | Что проверяет |
|---|---|
| `server` | `SKIP_EXTENSION=1 ./build.sh`: exe (MinGW) без `api-ms-win-crt`, подсистема `Windows GUI`, `-Wall -Wextra` без предупреждений |
| `windows-smoke` | на Windows-раннере: CLI-демо (`--demo-*`, `--raw-dump*`), HTTP API на реальном exe, `previewDir` → BMP, сохранение `config.json` |
| `tspl-linux` | юнит-тест ядра `tests/test_core.c`, `sh tests/smoke_tspl.sh`, кросс-сборка Windows (`build_win.sh`), сборка Linux (`build_linux.sh`) |
| `tspl-macos` | `./build_mac.sh`, юнит-тест ядра (`clang`) |
| `extension` | `npm ci` → `npm run format:check` → `tsc` → `npm run build` → валидация манифеста → `npm run pack:store` |

Проверки в CI не «на глаз»: предупреждение компилятора валит job `server`,
сломанный манифест или типы — job `extension`, падение smoke или сборки TSPL —
`windows-smoke` / `tspl-linux` / `tspl-macos`.

Полный 27-проверочный набор API (`./wine-ctl.sh test`) в CI **не запускается**:
wine ставится на раннер минутами и часто висит на `apt`, а окружение ПВЗ
(принтер этикеток, драйвер Windows) всё равно не воспроизвести. Вместо него в CI
есть дымовые проверки: `windows-smoke` (реальный `printnum-win7.exe`) и
`tspl-linux` (`tests/smoke_tspl.sh` с транспортной заглушкой). Полный набор —
на локальной машине разработчика.

## Связь компонентов

```
расширение (Ozon) ── HTTP ──► служба печати (127.0.0.1:5000)
                                 ├─ GDI/ESC-POS (Windows): драйвер / спулер RAW ──► принтер
                                 └─ TSPL (Windows/macOS/Linux): спулер / CUPS / USB ──► принтер
```

- Порт по умолчанию — `5000` (в C-службе зашит; в расширении задаётся
  `VITE_PRINTNUM_PORT` при сборке).
- Возможности сервера объявляются через `features` в `GET /config`
  (`shelf-dash` — поддержка полок `-88`; у TSPL-службы также `tspl-raw`,
  `tspl-font`).
- Подробный контракт, коды ответов и диагностика — в
  [`cPrintNum/README.md` §5](./cPrintNum/README.md#5-связь-сервер--клиент).

## Лицензия

MIT. QR-энкодер — порт [ricmoo/QRCode](https://github.com/ricmoo/QRCode)
(MIT, Richard Moore / Project Nayuki). Правила разработки и обязательные
проверки — в [`cPrintNum/docs/development-rules.md`](./cPrintNum/docs/development-rules.md).
