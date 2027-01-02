# PrintNum — матрица платформ и возможностей

Одна таблица, отвечающая на вопрос «что где работает и чем это подтверждено».
Нормативные правила поддержки платформ — в
[`development-rules.md`](./development-rules.md) §1–2.

## 1. Две реализации сервера

| | Служба GDI / ESC-POS | Служба TSPL (кроссплатформенная) |
|---|---|---|
| Исходник | `cPrintNum/printnum-win7.c` (single-file) | `cPrintNum/src/main.c` + `qr.c`, `canvas.c`, `tspl.c`, `transport_*.c` |
| Сборка | `build.sh` (MinGW, `-nostdlib`, без CRT, `-municode`, GUI) | `build_win.sh` / `build_linux.sh` / `build_mac.sh` |
| Артефакт | `printnum-win7.exe` (в релизе — основной) | `dist/printnum-win7.exe`, `dist/printnum-linux`, `dist/printnum-mac` (в релизе — `printnum-tspl-<ver>-*`) |
| ОС | Windows 7 SP1 x64 … 11 | Windows 7 SP1 x64 … 11, macOS 12+, Linux x86_64 |
| Движок печати | GDI-драйвер + RAW ESC/POS (`printerMode: "gdi"`/`"escpos"`) | TSPL: `BITMAP`/`PRINT`, нативный `TEXT` (шрифт `tsplFont`, по умолчанию `"raster"`) |
| Превью без принтера | `previewDir` → **BMP** | `previewDir` → **PBM**; CLI `--tspl-dump`, `--pbm` |
| `features` в `/config` | `shelf-dash`, `qr-number`, `qr-module-px` | `shelf-dash`, `qr-number`, `qr-module-px`, `tspl-raw`, `tspl-font` (⚠️ `tspl-raw` объявлена, но `rawTransport`/`rawHost`/`rawPort` в `src/` не используются — `improvement-plan.md` P1-17) |
| Лимиты JSON/тела | `JSON_MAX 8192`, `BODY_MAX 4096` | `JSON_CAP 32768`, `BODY_MAX 8192` |
| Каталог конфига | `%APPDATA%\PrintNum` | Windows: `%APPDATA%\PrintNum`; macOS: `~/Library/Application Support/PrintNum`; Linux: `~/.config/PrintNum`; переопределение — `PRINTNUM_CONFIG_DIR` |

Оба сервера слушают `127.0.0.1:5000` и отдают один и тот же контракт
(подробно — [`../README.md`](../README.md) §3.7), различия — только в `features`
и перечисленных ниже пунктах. Валидация входа и лимиты текста (ячейка 1–4 цифры,
кириллица не печатается) одинаковые.

## 2. Возможности по платформам

| Возможность | Windows GDI (`printnum-win7.c`) | Windows TSPL (`src/`) | macOS (`src/`, `transport_mac.c`) | Linux (`src/`, `transport_linux.c`) |
|---|---|---|---|---|
| HTTP API 127.0.0.1:5000 | ✅ | ✅ | ✅ | ✅ |
| Печать этикетки ячейки + QR (`/print-number`, `/print-barcode`) | ✅ GDI или RAW ESC/POS | ✅ TSPL | ✅ TSPL | ✅ TSPL |
| Алиас `POST /print` | ❌ нет | ✅ (`src/main.c:2281`) | ✅ | ✅ |
| Транспорт до принтера | Драйвер Windows (GDI) / спулер RAW | Спулер RAW (`OpenPrinterA`/`StartDocPrinterA`) или USB-класс Printer через `CreateFileA("\\?\usb#…")` | IOKit USB (класс Printer) + CUPS RAW | libusb-1.0 (класс Printer 7); для доступа без root — udev-правила (`TAG+="uaccess"`) |
| Список принтеров (`/listPrinters`, `--list-printers`) | ✅ | ✅ | ✅ | ✅ (только класс Printer 7; vendor-specific 0xFF не перечисляются) |
| Автозагрузка службы (`POST /service/install\|uninstall`) | ✅ служба Windows (SCM) `PrintNum`, автозапуск при загрузке (`install.ps1 -Service`, `printnum-win7.exe --install-service`); старые задача Планировщика и `Startup\PrintNum.cmd` удаляются | ✅ служба Windows (SCM) `PrintNum` (автозапуск при загрузке) | ✅ LaunchAgent `~/Library/LaunchAgents/com.printnum.service.plist` (`RunAtLoad`, после входа пользователя; LaunchDaemon не реализован) | ⚠️ **заглушка**: `{"ok": true}`, ничего не устанавливает (`src/main.c:2498-2500`), `GET /service` → `{"installed": false}` |
| Автообновление расширения (`POST /update/extension`) | ✅ запускает `scripts/update-extension.ps1` | ❌ `501 not implemented` (`src/main.c:2469`) | ✅ нативно `curl` + `unzip` в папку текущего расширения | ✅ тот же POSIX-путь, что и на macOS |
| Проверка обновлений расширения (`latest.json`) | ✅ (`updateCheck.ts`, баннер в popup) | ✅ | ✅ | ✅ |
| CLI-демо без принтера | `--demo-file`, `--demo-qr`, `--demo-cell-qr`, `--raw-dump`, `--raw-dump-barcode` | `--tspl-dump`, `--pbm`, `--list-printers` | как Windows TSPL | как Windows TSPL |
| Живой smoke службы | ✅ `./wine-ctl.sh test` (локально, Wine, 27 проверок) | ❌ нет | ⚠️ в CI smoke на macOS не запускается (только юнит-тест ядра; локально `smoke_tspl.sh` работает и на macOS — POSIX sh, stub-транспорт) | ✅ `smoke_tspl.sh` в CI (транспортная заглушка) |
| Статус проверки в CI | ✅ `windows-smoke` (реальный exe) | ✅ кросс-сборка (`tspl-linux`); юнит-тест ядра — на Linux/macOS, не на Windows; Win7-проверки CRT/GUI нет | ⚠️ сборка `build_mac.sh` + юнит-тест ядра; smoke/launchd/автообновление нет | ✅ `tspl-linux`: юнит-тест (`-Werror`), `smoke_tspl.sh`, сборка |
| Наличие в релизе (`v2.6.0`) | ✅ `printnum-win7.exe` | ✅ `printnum-tspl-<ver>-windows.exe` | ❌ `printnum-tspl-<ver>-macos` в v2.6.0 **отсутствует** (гонка `publish`/`macos`, `improvement-plan.md` P2-1); в следующих релизах — только если macOS-джоба успела (`continue-on-error`) | ✅ `printnum-tspl-<ver>-linux` |
| Права/зависимости | нет (системные DLL Win7 SP1) | MinGW-w64 | Xcode CLT (clang), IOKit/CoreFoundation, CUPS (`-lcups`) | `libusb-1.0-0-dev` |

## 3. Матрица «симптом → платформа»

| Симптом | Где вероятно | Что смотреть |
|---|---|---|
| `501 not implemented` на `/update/extension` | Windows TSPL-сборка | это ожидаемо: путь реализован только для POSIX (`__APPLE__`/Linux) и для GDI-службы |
| `/service/install` вернул `{"ok": true}`, но автозагрузки нет | Linux | заглушка; ставить вручную (`systemd --user`, `.desktop`, `crontab @reboot`) |
| `/listPrinters` пуст на Linux | нет прав на USB | udev-правила (`SUBSYSTEM=="usb"`, `ATTRS{bInterfaceClass}=="07"`, `TAG+="uaccess"`), перезайти в сессию |
| Принтер не виден на macOS | не класс Printer / нет CUPS-очереди | `dist/printnum-mac --list-printers`, `lpstat -p`; для CUPS-очереди — имя очереди как `printer` |
| Этикетка не печатается на Win7 | GDI-сборка тянет CRT | `objdump -p` не должен содержать `api-ms-win-crt` (проверяется в CI) |
| Конфиг не найден | разные каталоги | см. §1 «Каталог конфига»; для тестов — `PRINTNUM_CONFIG_DIR` |

## 4. Как это проверяется (сводка)

| Проверка | Где | Команда / джоба |
|---|---|---|
| Ядро без транспорта | локально + CI (Linux, macOS) | `gcc -O2 -Wall -Wextra -Werror -Isrc src/qr.c src/canvas.c src/tspl.c tests/test_core.c -o /tmp/test_core && /tmp/test_core` |
| CLI + HTTP API TSPL | локально + CI (Linux) | `sh cPrintNum/tests/smoke_tspl.sh` |
| Windows GDI exe | CI | джоба `windows-smoke` (`ci.yml`) |
| Сборка Win/Linux/macOS | CI | джобы `server`, `tspl-linux`, `tspl-macos` (`ci.yml`) |
| Расширение | локально + CI | `npm run format:check && npm run compile && npm run build` + проверка манифеста |

Полный регламент проверок и добавления функционала —
[`development-rules.md`](./development-rules.md).
