# PrintNum — план улучшений (по итогам аудита 2.6.0)

Составлен по результатам четырёх аудитов ветки `main` @ `d2464c4` (v2.6.0):

| Аудит | Что покрыл | Ключевые цифры |
|---|---|---|
| Документация | `README.md`, `cPrintNum/README.md`, `docs/**`, шапки workflow | 58 находок (14 критичных) — **закрыты в этом же коммите** |
| Сервер (C) | `src/*`, `printnum-win7.c`, `build*.sh`, `tests/*` | 2 крит, 7 high, ~20 med/low |
| Расширение (TS) | `extension/src/**`, `wxt.config.ts` | 5 high, ~15 med |
| CI/CD | `.github/workflows/*`, `scripts/*`, история прогонов | 4 high, 6 med, 3 low, 12 «быстрых побед» |

Нормативные правила, чтобы находки не повторялись —
[`development-rules.md`](./development-rules.md); матрица платформ —
[`platform-matrix.md`](./platform-matrix.md).

Приоритеты: **P0** — безопасность и потеря данных (делать сразу);
**P1** — паритет платформ и надёжность (2.6.x); **P2** — CI/CD и релизы (2.6.x);
**P3** — качество, тесты, рефакторинг (2.7.0+).

---

## P0 — безопасность (делать первыми)

| ID | Проблема | Где | Что сделать | Оценка |
|---|---|---|---|---|
| P0-1 | **CORS `*` + нет аутентификации/проверки Origin**: любой сайт в браузере оператора может печатать, менять `/config`, ставить автозагрузку, запускать `/update/extension` | `src/main.c:1723`, `printnum-win7.c:2120`, `handle_request` (`src/main.c:2361`, `printnum-win7.c:2268`) | (1) убрать `Access-Control-Allow-Origin: *`; (2) проверять `Host: 127.0.0.1:5000` (анти-DNS-rebinding) и `Origin` — только `chrome-extension://…` / пустой; (3) ввести случайный токен сессии (файл в каталоге конфига или заголовок, который знает только расширение) и требовать его для мутирующих запросов; (4) OPTIONS отвечать только разрешённым origin | 1–2 дня |
| P0-2 | **`POST /service/install\|uninstall` без авторизации** — неаутентифицированная персистентность (задача `PrintNum` / LaunchAgent) | `src/main.c:2639-2688`, `printnum-win7.c:2547-2566` | закрывается P0-1; дополнительно: не создавать `ONSTART` без явного действия пользователя, возвращать в ответе реальный путь/статус | входит в P0-1 |
| P0-3 | **Автообновление расширения без подтверждения и без проверки целостности**: `onStartup/onInstalled` → `POST /update/extension` → zip скачивается по URL из storage/`latest.json` и заменяет файлы расширения → `chrome.runtime.reload()` | `extension/src/entrypoints/background.ts:50-77,122,129`, `src/utils/updateCheck.ts:39-42,149-171`, `src/main.c:2153-2270`, `printnum-win7.c:1003-1110` | (1) по умолчанию `autoApply=false` (только баннер/бейдж, применение — по кнопке); (2) allowlist доменов (`sergeikabak.github.io`, `github.com/SergeiKabak/cPrintNum`), только https; (3) SHA-256 архива в `latest.json` + проверка в службе (и/или подпись); (4) в `src/main.c` — `mkdtemp` вместо `/tmp/printnum-update-<pid>`, проверка путей при распаковке (zip-slip), без `system()` (fork/execve); (5) не разрешать `url` из HTTP, если он не канонический | 2–3 дня |
| P0-4 | **Произвольная запись файлов и порт принтера через `/config`**: `previewDir` (любой путь, `mkdir_p`), `printer` в TSPL-Windows трактуется как путь устройства `\\?\…` для `CreateFileA` | `src/main.c:2439-2453`, `1554-1610`, `src/transport_win.c:103-110,414-452` | (1) валидировать `previewDir` (запрет `..`, системных и autostart-каталогов); (2) `printer` принимать только из `transport_list_printers()` (белый список), а не как произвольный путь; (3) лимит/ротация файлов preview | 0.5–1 день |
| P0-5 | **Ложный «успех» в GDI**: `preview_label` возвращает `TRUE` при ошибке `calc_sizes_dpi`/`surf_begin` → клиент получает `200 OK`, файла нет | `printnum-win7.c:1944-1957` | возвращать `-1` → `500 preview failed` (как в `src/main.c:1554-1596`); тест на ошибку preview | 0.25 дня |

---

## P1 — паритет платформ и надёжность

| ID | Проблема | Где | Что сделать | Оценка |
|---|---|---|---|---|
| P1-1 | **Два сервера вместо одного**: `printnum-win7.c` (5153 строки, GDI/ESC-POS) и `src/*` (TSPL) с разными лимитами (`JSON_MAX 8192`/`BODY_MAX 4096` против `32768`/`8192`), одинаковым именем задачи `PrintNum`, общим `config.json`/`log.txt` | `printnum-win7.c` целиком, `src/main.c:69-70` | этап 1 (0.5 дн): единые лимиты, разные имена задач (`PrintNum-GDI`/`PrintNum-TSPL`), обнаружение усечения при чтении конфига; этап 2 (2–3 дн): единый каталог/задача/лог; этап 3 (3–4 нед): слияние в один бинарник с выбором движка (`printerMode`/`engine`) | 3–4 недели (этап 3) |
| P1-2 | **Linux: `/service/install` и `/service/uninstall` — заглушки** (UI думает, что автозагрузка есть); **Windows TSPL: `/update/extension` → 501** | `src/main.c:2639-2673` (заглушка `2669-2671`), `2674-2688` (uninstall), `2601-2636` (501 — строка 2635) | Linux — реализовать (`systemd --user` unit или `~/.config/autostart/*.desktop`), либо честно возвращать `501`/ошибку и убрать из UI; Windows TSPL — реализовать через тот же `update-extension.ps1` (или не обещать в доках) | 1–2 дня |
| P1-3 | **Однопоточный блокирующий сервер**: медленный клиент держит `accept`-цикл; `SO_RCVTIMEO` на каждый `recv` (продлевается бесконечно); нет `SO_SNDTIMEO` в `src`; синхронные `system()`/`CreateProcess` (curl до 120 с, powershell до 90 с) блокируют весь HTTP | `src/main.c:1668-1678,1787-1799,2839-2856`, `printnum-win7.c:2164-2266,2628-2639` | дедлайн на соединение + `select/poll`, `SO_SNDTIMEO`, обновление/автозагрузку вынести в отдельный поток/процесс с асинхронным статусом | 2–3 дня |
| P1-4 | **Windows: ANSI-API в транспорте** (`OpenPrinterA`/`EnumPrintersA`/`CreateFileA`) и `GetModuleFileNameA` в `pn_task_create` — ломаются на кириллице в имени принтера/пути; в остальном коде — UTF-16 | `src/transport_win.c:103-110,414-452`, `src/main.c:2734` | перейти на W-API с конверсией UTF-8↔UTF-16 | 0.5–1 день |
| P1-5 | **Сборка TSPL-Windows не контролирует Win7**: нет `-Werror`, `-static`/`-municode`/`-mwindows`, не проверяется `api-ms-win-crt` (в отличие от `build.sh`) | `build_win.sh:25-27`, `build_linux.sh`, `build_mac.sh` | единые флаги: `-Werror`, в `build_win.sh` — `-static`, проверка `objdump` на CRT и подсистему; в CI — для обоих Windows exe | 0.5 дня |
| P1-6 | **macOS-сборка не готова к раздаче**: только arm64 (`macos-latest`), нет `-mmacosx-version-min`, нет universal-бинаря и подписи → Gatekeeper блокирует скачанный из релиза бинарник | `build_mac.sh`, `release.yml` (macos) | `-mmacosx-version-min=12.0`, `-arch arm64 -arch x86_64` (или два файла), ad-hoc `codesign` + инструкция `xattr -d`, нотаризация — по возможности | 1 день |
| P1-7 | **Linux-транспорт узкий**: только USB-класс Printer 7 (нет CUPS-очередей и raw-TCP 9100, vendor-specific 0xFF игнорируется), udev-правила не поставляются | `src/transport_linux.c:56-80,240-317` | добавить CUPS/raw-TCP, положить `99-printnum.rules` в `scripts/` и в релиз, диагностика прав в `/status-printer` | 2 дня |
| P1-8 | **Окружение/пути**: без `HOME`/`APPDATA` конфиг уходит в `./PrintNum` (CWD службы непредсказуем), `pn_mac_plist_path` без `HOME` даёт `/Library/LaunchAgents/…`; `schtasks`-команда молча обрезается при длинном пути; логи `/tmp/printnum-mac.*.log` | `src/main.c:658-698,2286-2290,2735-2741`, `printnum-win7.c:268-282,922-950` | fallback-каталоги, проверка длины, логи в `~/Library/Logs`, `mkstemp`-подобные имена | 0.5–1 день |
| P1-9 | **Расширение: зависание автопечати** — ни один `fetch` к службе (5000) не имеет таймаута; зависший сокет → `printChain` не двигается никогда, popup вечно «Загрузка…» | `extension/src/utils/api.ts:19-27`, `src/utils/autoPrint.ts:185-190`, `background.ts:139,242-249` | общий `withTimeout(3000)` + `AbortController`, `Promise.race` вокруг `handleAutoPrint`, «разрыв» очереди по таймауту | 0.5 дня |
| P1-10 | **Расширение: бесконечная рекурсия при 401** в `pageHook` (`work()` вызывает себя после `refreshAuth()` без лимита) — шквал запросов к Ozon | `extension/src/entrypoints/pageHook.unlisted.ts:339-355,369,388` | счётчик попыток: `if (status===401 && tries<1 && await refreshAuth()) return work(1)` | 2 часа |
| P1-11 | **Расширение: MAIN↔isolated без nonce** — любой скрипт страницы может подделать `PLACEMENT` (печать), `SETTINGS` (отключить guard'ы), `GIVEOUT` (снять блокировку должника); `window.PrintNumScan` доступен в проде | `pageHook.unlisted.ts:676-711,868`, `sendPrintNum.content.ts:97-111`, `debtorWatch.content.ts:272-365` | одноразовый nonce на вкладку (через isolated-мир), проверка в обе стороны; `PrintNumScan` — только под `import.meta.env.DEV` | 1 день |
| P1-12 | **Расширение: потеря сессий должников** — `sessionOrders = pairs.slice(-MAX)` перезаписывает список при каждом `SESSIONS`, проверка по скану перестаёт работать; `clientId` из `JSON.parse` теряет точность (18+ цифр) на пути `search-v2` | `debtorWatch.content.ts:157`, `pageHook.unlisted.ts:560-590` (и `:204` — `losesPrecision` есть только в `postSessions`) | merge по `(clientId, code)` с вытеснением; raw-text экстракт `clientId`/`sessionId` как в `extractSessionOrdersFromText` | 0.5 дня |
| P1-13 | **Расширение: sticky-плашка должника исчезает** — общий `id="__printnum_toast"` и старые `setTimeout` удаляют новый элемент | `extension/src/utils/toast.ts:11,81,89-91` | токен/версия элемента, `el.isConnected`, не удалять sticky чужим таймером | 2–3 часа |
| P1-14 | **Расширение: блокировка кнопок выдачи слетает** при ре-рендере React (`touched.has(el)` → ранний выход), `rAF` не работает в фоновой вкладке | `extension/src/utils/giveoutGuard.ts:90,197-212` | проверять фактическое состояние элемента (`disabled`, `pointerEvents`) перед выходом | 3 часа |
| P1-15 | **Расширение: «залипший» старый `pageHook`** после обновления (ключ `__printNumHookV1` без версии) и fetch-обёртка читает `clone().json()` на **каждый** ответ страницы | `pageHook.unlisted.ts:48,809-866` | версионировать ключ по `manifest.version` (+ `dispose()` старого), проверять `shouldHandle(url)` до чтения тела | 0.5 дня |
| P1-16 | **Риск заменить папку чужого расширения**: `pn_find_extension_dir` ищет папку расширения по подстроке `PrintNum` в `manifest.json` и заменяет её целиком (`rename`), а `update-extension.ps1` — по `$m.name -like "*PrintNum*"` | `src/main.c:1881-1888,1953-2037`, `scripts/update-extension.ps1:67` | маркерный файл/`PRINTNUM_EXTENSION_DIR`, проверка id расширения; не удалять backup до подтверждения загрузки | 0.5 дня |
| P1-17 | **`rawTransport/rawHost/rawPort/rawInitHex` в TSPL сохраняются, но не используются** (печать всегда через `transport_send_raw(c->printer, …)`, `src/main.c:1619`), а `features` рекламирует `tspl-raw` (`src/main.c:629`) | `src/main.c:458-461,565-570,613-620,1619` | либо реализовать raw-TCP в `src`, либо не сохранять/не отдавать неработающие поля и убрать `tspl-raw` из `features` (см. `development-rules.md` §2 п.2) | 0.5 дня |

---

## P2 — CI/CD и релизный процесс

| ID | Проблема | Где | Что сделать | Оценка |
|---|---|---|---|---|
| P2-1 | **Релиз публикуется без тестов и может выйти без macOS-бинарника**: `publish` зависит только от `build`; `macos` — `continue-on-error` и не в `needs`; в v2.6.0 macOS-ассета в релизе **нет** (гонка: publish 20:16, артефакт 20:25) | `release.yml:91-150` | `needs: [verify, build, macos]` (macos с `timeout-minutes: 15`), либо draft-релиз + финальный job; в теле релиза не обещать macOS, если ассета нет | 1–2 часа |
| P2-2 | **В `build` релиза нет проверок** (`test_core`, `smoke_tspl.sh`, `windows-smoke`, `format:check`, манифест/pack) | `release.yml:24-89` | добавить job `verify` (или `needs` на CI) до `build`/`publish` | 2–3 часа |
| P2-3 | **Нет `timeout-minutes`** ни в одном workflow → зависший macOS-раннер держит прогон до 6 ч; macOS-джоба падает через 15 мин (`not acquired`) и валит весь CI | `ci.yml`, `release.yml` | `timeout-minutes: 15` (macOS), 10 (остальные); macOS в PR — `continue-on-error: true` (или неблокирующий required-check) | 0.5 часа |
| P2-4 | **`release.yml` без `concurrency`, ручной запуск с ветки может опубликовать «релиз» с именем ветки**; `contents: write` у всего workflow | `release.yml:9-18,121` | `concurrency: release-${ref}`, `publish` только при `startsWith(github.ref, 'refs/tags/v')`; `permissions` — `contents: write` только у `publish` | 1 час |
| P2-5 | **`scripts/release.sh` ≠ `release.yml`**: нет TSPL-бинарников, `SHA256SUMS` не покрывает `config.json` | `scripts/release.sh:50-79` | один упаковщик: `release.sh` собирает/копирует все артефакты и считает суммы по `*`; `sha256sum -c` в проверке | 0.5–1 час |
| P2-6 | **Pages не валидирует `latest.json`/`rules.json`** и не сверяет версию с `package.json`/manifest; `latest.json` может опережать релиз | `pages.yml:40-50` | добавить шаг валидации JSON + схема + сверка версий; `latest.json` обновлять после публикации релиза (или проверять доступность ассета) | 1 час |
| P2-7 | **Проверки Win7 только статически и только для GDI exe**; TSPL-Windows exe не проверяется на CRT/подсистему; нет матрицы Windows | `ci.yml:48-62`, `build_win.sh` | `objdump`-проверки для **обоих** exe (CRT, subsystem, `MajorSubsystemVersion ≤ 6.1`); матрица `windows-2022` + `windows-latest` для `windows-smoke`; Wine-прогон `wine-ctl.sh test` — отдельной необязательной джобой/локально | 1–2 часа |
| P2-8 | **macOS-джоба без smoke**: нет `smoke_tspl.sh`, `-Werror`, проверок launchd/`/update/extension` | `ci.yml:256-276` | добавить `smoke_tspl.sh` (stub-транспорт, ~10 с), `-Werror`; проверку `GET /service`, `POST /update/extension` с невалидными параметрами (400) | 0.5 часа |
| P2-9 | **Windows smoke не покрывает** `/papers`, `/listPrinters`, `/status-printer`, `/service*`, `/update/extension` (валидация), OPTIONS, TSPL exe | `ci.yml:148-211` | расширить шаги; добавить прогон TSPL-сборки `dist/printnum-win7.exe` (CLI + API + previewDir) | 1–2 часа |
| P2-10 | **`\|\| true` при проверке предупреждений GDI** — код возврата компилятора игнорируется; флаги отличаются от `build.sh` | `ci.yml:64-75` | честный `-Werror` (или `set -o pipefail` + проверка кода) и те же флаги, что в `build.sh` | 0.5 часа |
| P2-11 | **Нет проверки синтаксиса `.ps1`** и `install.ps1` не сверяет `SHA256SUMS` | `scripts/install.ps1:204-208`, `ci.yml` | парсинг `.ps1` через PowerShell Parser в CI; сверка хэшей при установке; явное требование PS 5.1/WMF для Win7 | 1 час |
| P2-12 | **Нет тестов JS-логики** (`ozonRules`, `updateCheck.compareVersions`, `debtors`, `qrLabel`, `normalizeAutoPrint`) | `extension/package.json`, `ci.yml:279-339` | добавить vitest/node:test + скрипт `npm test`, прогнать в CI | 0.5–1 день |
| P2-13 | **Нет `concurrency`/кэша apt**, `actions/download-artifact@v4` даёт deprecation-предупреждение Node 20 | `ci.yml`, `release.yml` | кэш apt, обновить версии actions | 0.5 часа |

---

## P3 — качество, тесты, рефакторинг

| ID | Проблема | Где | Что сделать | Оценка |
|---|---|---|---|---|
| P3-1 | HTTP-слой не покрыт юнит-тестами (парсер запроса, лимиты, CORS/Origin, path traversal, `/config`-валидация), транспорт — тоже | `tests/test_core.c`, `tests/test_transport_stub.c` | выделить парсер/роутер в тестируемые функции; тесты на `test_transport_stub.c`; smoke на все эндпоинты | 2 дня |
| P3-2 | Мини-JSON ищет `"key"` по всему телу (включая вложенные объекты/строки), игнорирует переполнение строк, не поддерживает chunked, дубликаты `Content-Length` | `src/main.c:294-382,1743-1785`, `printnum-win7.c:371-456` | строгий разбор (или полноценный парсер), отказ от chunked с 411/400, ошибки вместо молчаливого игнора | 1–2 дня |
| P3-3 | Конфиг пишется напрямую (не атомарно), `log.txt` без ротации и открывается на каждую строку; `next_tick()` не потокобезопасен | `src/main.c:793-822,861-909,1546-1552`, `printnum-win7.c:297-360` | atomic write (`tmp`+`rename`), ротация логов, монотонный `GetTickCount64` | 0.5 дня |
| P3-5 | Нет обработчиков SIGINT/SIGTERM и graceful shutdown (`listener` не закрывается) | `src/main.c:2793`, `run_server` `2776-2860` | аккуратное закрытие сокета/принтера по сигналу | 1 час |
| P3-6 | `snprintf`-усечение имён принтеров (256 байт), `sscanf %255s` на Linux — серийник с пробелами | `src/transport_*.c:110-133` | проверять усечение/увеличить буферы | 2 часа |
| P3-7 | Расширение: `updateCheck`-URL из storage без allowlist, `rulesUrl` допускает `http://`, `-ExecutionPolicy Bypass` в обновлении | `extension/src/utils/updateCheck.ts:39-42`, `rulesStore.ts:48-55`, `printnum-win7.c:1058-1110` | allowlist + https, без `Bypass` при возможности | 2 часа |
| P3-8 | Расширение: `sendPrintNum` перестаёт пытаться поднять `pageHook` после 5 попыток; `observer` без отписки; `document.body` без проверки; `saveSettings` без валидации ответа | `sendPrintNum.content.ts:120-137,252`, `utils/observer.ts`, `api.ts:90-115` | повторы по событиям/таймеру, отписка, валидация формы ответа | 0.5 дня |
| P3-9 | `build.sh` без `-Wextra`/`-Werror`, нет версии/ресурсов в PE | `build.sh:47-79` | `-Wextra -Werror`, версия в PE (`-Wl,--version-script`/`.rc`) | 0.5 дня |
| P3-10 | Нет `minimum_chrome_version` в манифесте (на Chromium < 95 `world: "MAIN"` не работает) | `extension/wxt.config.ts:19-38` | `minimum_chrome_version: "109"` | 15 минут |
| P3-11 | `README`/доки отставали от кода (закрыто в этом коммите) | — | держать KB в актуальном состоянии по `development-rules.md` §8 | — |
| P3-12 | Открытый вопрос: пункт бэклога «сменить Tauri-ключ» — в текущем коде Tauri нет | `status-and-roadmap.md` §3.1 | проверить актуальность пункта и убрать/переформулировать | 15 минут |
| P3-13 | Medium-находки аудитов, не вынесенные в отдельные пункты (охват — проверить при работе над темой) | `extension`: гонка `applyUpdate`/`runUpdateCheck` (`background.ts:204,234`), `reload()` через 800 мс рвёт `printChain` (`background.ts:226-236`, `UpdateBanner.tsx:95-111`), `foreignDestination` +1500 мс на приёмке (`pageHook.unlisted.ts:790-800`), fetch из content script → LNA (`hotkeyToggle.content.ts:20-38,52-68`), `pack-store.mjs:38-40,71-75` (npm/zip/sips); `сервер`: частичное применение `json_papers` (`src/main.c:503-528`), `'` не экранируется в XML (`2299-2307`), `PRINTNUM_CONFIG_DIR` без валидации (`658-698`), `FILE_SHARE_READ` без WRITE (`printnum-win7.c:344-360`), CUPS без таймаута (`transport_mac.c`) | закрывать по мере работ | ~0.5 дня на пункт |

---

## Дорожная карта

| Релиз | Содержимое | Критерий готовности |
|---|---|---|
| **2.6.1** (≤ 1 неделя) | P0-1…P0-5, P2-1, P2-3, P2-4; документация — сделана в этом коммите | любой сайт не может управлять службой; релиз не теряет macOS-ассет молча; CI не висит 15 минут |
| **2.6.2** (1 неделя) | P1-9…P1-17 (расширение и мелкие серверные фиксы), P2-2, P2-5…P2-11, P2-12, P2-13, P3-7, P3-10 | автопечать не залипает, должники/guard'ы устойчивы, CI проверяет обе Windows-сборки + macOS smoke, есть тесты JS-логики |
| **2.7.0** (6–8 недель) | P1-1 (этап 1–2, 3 — по готовности), P1-2…P1-8, P3-1…P3-6, P3-8, P3-9, P3-13 (выборочно) | один контракт на всех ОС, одинаковые лимиты/`features`, юнит-тесты HTTP/транспорта |
| **3.0.0** (по готовности) | установщик Linux (udev + автозагрузка), публикация в Chrome Web Store / Edge Add-ons, слияние движков (P1-1 этап 3), если не вошло в 2.7.0 | установка «в один клик» на всех трёх ОС |

---

## Что осознанно НЕ делаем

- **COM-сканер штрихкодов** — экспериментальная ветка остановлена и удалена (`features.md` §2–3); код в `main` не переносится.
- **Firefox-порт** — нужен прокси вместо `world: "MAIN"`, аудитория ПВЗ нулевая.
- **Поддержка Windows x86/ARM, Linux ARM, macOS < 12** — вне матрицы платформ (`platform-matrix.md`).
- **Мультипринтер** (разные принтеры на ячейки/QR) — запросов не было, усложняет C-службу.
