# PrintNum — статус проекта и план работ

Документ отвечает на три вопроса: **что уже работает**, **что делаем дальше**,
**что лежит в бэклоге и почему пока не сделано**.

- Текущая версия: **v2.6.2** (тег `v2.6.2`)
- В работе: следующий цикл (кандидаты — §2.13)
- Репозиторий и CI/CD: <https://github.com/SergeiKabak/cPrintNum>
- Страницы для операторов: <https://sergeikabak.github.io/cPrintNum/>
- Техническая база знаний: [`README.md`](../README.md) (единый KB, ~2000 строк)
- Витрина возможностей: [`features.md`](./features.md); матрица платформ: [`platform-matrix.md`](./platform-matrix.md); нормативные правила: [`development-rules.md`](./development-rules.md)

---

## 1. Что сделано

### 1.1. Печать и сервер (C)

Windows GDI/ESC-POS служба (`printnum-win7.c`):

| Готово | Детали |
|---|---|
| ✅ Служба без CRT | `-nostdlib`, только системные DLL Win7; CI проверяет отсутствие `api-ms-win-crt` |
| ✅ HTTP API на 5000 | `GET /`, `/config`, `/papers`, `/listPrinters`, `/status-printer`, `/service`; `POST /config`, `/print-number`, `/print-barcode`, `/service/install\|uninstall` |
| ✅ Два режима печати | GDI (через драйвер) и RAW ESC/POS (`ESC @`, `GS v 0`, `ESC J`) |
| ✅ Этикетка ячейки | номер 1–4 цифры (`163-1`, `12`, `5-3`), контрольная клетка с контуром, полка `-88` |
| ✅ QR на этикетке | Nayuki qrcodegen (MIT, без CRT/malloc), быстрый bitset-скоринг масок (u32 v1–v3, u64 v4–v10), GF(256)-таблицы, выбор версии по режиму, `qrModulePx=3` (0.375 мм, −44% точек QR) |
| ✅ «Номер + QR товара» | режим `qrWithNumber`, QR справа от номера |
| ✅ Предпросмотр вместо печати | `previewDir` → BMP-файлы, принтер не нужен |
| ✅ Производительность | общие scratch-буферы, bbox, единый `LabelSurface`, печать одним `BitBlt`, LRU-кэш QR (8 слотов), таймаут `recv` 5 с |
| ✅ Диагностика | `--demo-cell-qr`, `--raw-dump`, лог службы `%APPDATA%\PrintNum\log.txt` (обычный запуск; служба Windows — `%ProgramData%\PrintNum\log.txt`) |

Кроссплатформенный TSPL-движок (`cPrintNum/src/`) и платформы — подробная матрица в [`platform-matrix.md`](./platform-matrix.md):

| Готово | Детали |
|---|---|
| ✅ TSPL-служба | `main.c` + `qr.c`, `canvas.c`, `tspl.c`, `transport_{win,mac,linux}.c`; `BITMAP`/`PRINT` + нативный `TEXT`, шрифт `tsplFont` (`"raster"` по умолчанию или `"1"`..`"8"`); каталоги конфига: `%APPDATA%\PrintNum`, `~/Library/Application Support/PrintNum`, `~/.config/PrintNum`, `PRINTNUM_CONFIG_DIR` |
| ✅ Платформы | Windows 7 SP1 x64…11 (GDI/ESC-POS и TSPL), macOS 12+ (TSPL: IOKit + CUPS), Linux x86_64 (TSPL: libusb-1.0; для USB без root — udev-правила) |
| ✅ Сборки | `build_win.sh` → `dist/printnum-win7.exe`, `build_mac.sh` → `dist/printnum-mac`, `build_linux.sh` → `dist/printnum-linux`; в релизе — `printnum-tspl-<ver>-windows.exe`, `-linux`, `-macos` (macOS-джоба `continue-on-error`) |
| ✅ CLI и превью | `--tspl-dump`, `--pbm`, `--list-printers`; `previewDir` для TSPL → PBM (для GDI → BMP) |
| ✅ `features` TSPL | `["shelf-dash","qr-number","qr-module-px","tspl-raw","tspl-font"]` |
| ✅ Автозагрузка и автообновление | Windows: служба Windows (SCM) `PrintNum` (`SERVICE_AUTO_START`, автозапуск при загрузке; `install.ps1 -Service`, `printnum-win7.exe --install-service`, `POST /service/install`; старые задача Планировщика и `Startup\PrintNum.cmd` удаляются), GDI `/update/extension` → `update-extension.ps1`; macOS: LaunchAgent `com.printnum.service.plist` (`RunAtLoad`), `/update/extension` нативно (`curl` + `unzip`); Linux: `/service/install` — заглушка, `/update/extension` — POSIX-путь; Windows TSPL: `/update/extension` → `501` |

### 1.2. Расширение (WXT + Preact + TS)

| Готово | Детали |
|---|---|
| ✅ Печать ячейки в один клик | popup → `/print-number`, валидация на клиенте и сервере |
| ✅ Автопечать на скане | перехват ответов Ozon (`pageHook` в MAIN world), фильтры `packing`/`shelf`, антидубли, guard перекрытия |
| ✅ QR только из ответа Ozon | **`article.label` → `article.barcode`** (КИЗ/DataMatrix не печатается: непечатаемые разделители и base64 не влезают в QR 43×25); fallback с кнопки «копировать» убран осознанно |
| ✅ Источник ячеек — только `Resolver/GetResolveEntity` | `Movement/put/v2` удалён как ненадёжный |
| ✅ Ctrl+O | вкл/выкл печати, тост в правом верхнем углу |
| ✅ Popup-настройки | принтер, бумага, гап, контрольная клетка, контур, QR рядом с номером, режим предпросмотра |
| ✅ Чистка | удалены QR-команды, автоскрипты, native messaging, мёртвый код |
| ✅ Эмулятор сканера | `PrintNumScan.pick()` в консоли страницы для тестов без железа |

### 1.3. Должники (неоплаченные заказы)

| Готово | Детали |
|---|---|
| ✅ Локальная база | popup → «Должники»: `clientId` + имя + заметка, CRUD, импорт/экспорт JSON |
| ✅ Связка «клиент ↔ отправление» | `/giveout/Sessions` (`sessionId → clientId`, `clientShortName`) + `/giveout/Postings?sessionId=…` → коды отправлений; буфер на случай обратного порядка |
| ✅ Проверка на выдаче | три триггера: код выдачи `clientId*NNNN` в поле сканера (мгновенно), ответ `search-v2`, `Sessions`+`Postings` |
| ✅ Плашка | Предупреждение при скане отправления «Не оплачено! <who> / Отправление: <code>» показывается 8 с; плашка/баннер блокировки выдачи на сессии «Не оплачено! Клиент: <shortName> (clientId)» **не исчезает сама**, закрывается крестиком × (блокировка при этом остаётся) |
| ✅ Блокировка выдачи | кнопка «Провести оплату» / «Выдать» → `disabled` + `pointer-events: none` + перехват клика; баннер «Выдача заблокирована: <имя> (должник)» |
| ✅ Возврат блокировки | выключили и включили галку → блокировка возвращается на уже выбранные предметы |
| ✅ ШК не с выдачей (опционально) | сверка со списком `ReadyToGiveout` **до отправки** и **только на экране выдачи** (`/orders/session(-new)/<id>`); приёмка/полки не затрагиваются. По умолчанию выключено (может мешать печати этикеток), включается галкой в popup |
| ✅ Имя клиента | из записи должника, иначе `clientShortName` из сессии |
| ✅ Диагностика | в popup строка «Из ответов Ozon: отправлений N, клиентов M» (`debtorStats`) |
| ✅ Устойчивость | `clientId` 18+ цифр парсится из сырого текста (иначе теряется точность `JSON.parse`) |

### 1.4. Инфраструктура, CI/CD, распространение

| Готово | Детали |
|---|---|
| ✅ Единая база знаний | `cPrintNum/README.md` — карта файлов, контракт API, инварианты, рецепты |
| ✅ CI (`.github/workflows/ci.yml`) | 5 джоб: `server` (GDI exe без CRT и без предупреждений `-Wall -Wextra`), `windows-smoke` (реальный exe: CLI, `/config`, `/print-*`, `previewDir`, сохранение `config.json`), `tspl-linux` (`test_core`, `smoke_tspl.sh`, кросс-сборка `build_win.sh`, `build_linux.sh`), `tspl-macos` (`build_mac.sh`, тест ядра), `extension` (`prettier --check`, `tsc`, сборка WXT, валидация манифеста, `pack:store`) |
| ⚠️ Smoke-тесты API | Полный набор (27 проверок) — только локально через `./wine-ctl.sh test` (wine+i386 на раннере ставится минутами, окружение ПВЗ не воспроизвести; сам `test` — обычный curl, адрес задаётся `PRINTNUM_URL`). В CI есть дымовые: `windows-smoke` (реальный exe) и `smoke_tspl.sh` (Linux, TSPL с транспортной заглушкой) |
| ✅ Release (`.github/workflows/release.yml`) | тег `v*` → сборка GDI + TSPL (Linux/Windows), отдельная macOS-джоба (`continue-on-error`), публикация GitHub Release (архивы, exe, `printnum-tspl-<ver>-*`, `install.ps1`, `update-extension.ps1`, `SHA256SUMS.txt`); `workflow_dispatch` с `dry_run` |
| ✅ Pages (`.github/workflows/pages.yml`) | изменения в `docs/` → деплой всей папки: `index.html`, `install.html`, `privacy.html`, `latest.json`, `rules.json` |
| ✅ Self-hosted распространение | `scripts/release.sh`, `install.ps1` (скачивает последний релиз в `%LOCALAPPDATA%\PrintNum`, запускает службу, открывает `chrome://extensions`) |
| ✅ Материалы для магазинов | `pack:store` (zip с `manifest.json` в корне), `store-logo-300.png`, тексты карточки и «Notes for certification» |
| ✅ Политика конфиденциальности | `docs/privacy.html` — готова для полей Privacy policy URL |
| ✅ Отдельный репозиторий | `SergeiKabak/cPrintNum` — самостоятельный (не форк), одна ветка `main`, теги до `v2.6.2` включительно; remote `origin` только туда |

---

## 2. История версий 2.2.x–2.6.2 и текущий цикл

Ниже — история выпусков (2.2.0 → 2.6.2) и кандидаты следующего цикла (§2.13).
Историческая справка: 2.2.0 — блокировка выдачи должнику; 2.2.1 — QR товара из `label`.

### 2.1. `giveoutGuard` — не дать выдать заказ должнику

Фича реализована в 2.2.0: модуль `extension/src/utils/giveoutGuard.ts`
(ищет кнопки по тексту, ставит `disabled`/`pointer-events`, гасит клик в
capture-фазе, держит баннер, перепроверяет DOM на мутациях и раз в 700 мс)
подключён к потоку данных `debtorWatch`. Сделано:

- [x] `pageHook`: сообщение `GIVEOUT { sessionId, clientId, clientName, codes }`
      из `Postings`/`Sessions` **и** из `order-condition/Session/search-v2`
      (`clientInfo.id` + `shortName`, `giveoutInfo.sessionId`);
- [x] `debtorWatch`: `evaluateGiveout()` → должник по `clientId` →
      `applyGiveoutGuard({ clientId, name })`; не должник — снятие блокировки;
- [x] третий триггер: код выдачи `<clientId>*<NNNN>` в поле сканера —
      блокировка сразу при вводе, до ответа API;
- [x] настройка `debtorBlockGiveout` (по умолчанию `true`) + чекбокс
      «Блокировать кнопку «Выдать» у должника» в панели «Должники»;
- [x] плашка и баннер показывают `shortName` из ответа Ozon;
- [x] блокируется и «Провести оплату» — реальное название кнопки завершения
      для неоплаченного заказа;
- [x] плашка не исчезает сама: висит с крестиком × до закрытия оператором
      (крестик закрывает только плашку, блокировка остаётся);
- [x] блокировка ШК, которого нет на выдаче: `pageHook` сверяет код со списком
      товаров сессии (`Postings` с `pvzState=ReadyToGiveout`) **до отправки**
      запроса (fetch/XHR) и не пускает в Ozon несуществующие/`InRoute` коды;
      на живой сессии набор = 4 кода (2 товара × `label`+`name`), плашка
      «ШК не найден на выдаче»;
- [x] проверено на живом Ozon (Chrome 158, вкладка ПВЗ): ввод `89367626*0328`
      → баннер «Выдача заблокирована: Сергей К. (должник)», кнопка «Выдать»
      `disabled` + `pointer-events: none`, в т.ч. после SPA-перехода
      «К выдаче»; код не-должника блокировку снимает;
- [x] README §4.17 — как устроена блокировка и её ограничения
      (кнопка ищется по тексту: «выдать», «завершить», «подтвердить»,
      «провести оплату»; крестик закрывает только плашку);
- [x] риск «кнопка без текста»: `giveoutGuard` считает проверки, где не нашёл
      ни одной кнопки, и через ~3.5 с пишет в консоль
      `[PrintNum:guard] кнопка выдачи не найдена по тексту…` — молчаливого
      отказа больше нет.

**Ограничение, о котором надо помнить:** блокировка на уровне DOM не
защищает от выдачи, начатой другим путём (другая вкладка, мобильное
приложение, прямой вызов API). Это защита от случайного клика оператора,
а не контроль доступа.

### 2.2. Выпуск 2.2.0 — готово

- [x] версия `2.1.0` → `2.2.0` в `extension/package.json` (WXT берёт её в
      `manifest.version`); `wxt.config.ts` отдельной версии не задаёт;
- [x] документы обновлены (этот файл, `README` §4.17);
- [x] локально: `./build.sh`, `./wine-ctl.sh test` (27/27), `npm run compile`,
      `npm run build`;
- [x] push → зелёный CI (тогда 2 джобы: C-служба и расширение; сейчас — 5, см. §1.4);
- [x] тег `v2.2.0` → CI собрал релиз;
- [x] релиз-ноуты: блокировка выдачи должнику, имя клиента в плашке,
      сверка ШК со списком «на выдаче».

### 2.3. Версия 2.5.0 — выпущено

- [x] кроссплатформенный TSPL-движок в `cPrintNum/src/` (`main.c`, `qr.c`,
      `canvas.c`, `tspl.c`, `transport_win.c`, `transport_mac.c`, заголовки);
- [x] сборки `build_win.sh` (MinGW-w64 → `dist/printnum-win7.exe`) и
      `build_mac.sh` (Clang + IOKit/CoreFoundation/cups → `dist/printnum-mac`);
- [x] сохранён контракт HTTP API и `features`
      `["shelf-dash","qr-number","qr-module-px","tspl-raw"]`;
- [x] CLI `--tspl-dump`, `--pbm`, `--list-printers`;
- [x] тесты `tests/test_core.c`, `tests/test_transport_stub.c`,
      `tests/smoke_tspl.sh`; CI-job'ы `tspl-linux` и `tspl-macos`;
- [x] документация: раздел §3.16–3.17 в `README.md`;
- [x] физическая проверка печати на IP-802BT через macOS CUPS (TSPL, USB-C): GAP 3 мм, SIZE 43×25 мм, `/print-number` и `/print-barcode` возвращают `OK`;
- [x] декларативные правила перехвата Ozon (`ozonRules.ts`), загрузка `rules.json` с GitHub Pages (`rulesStore.ts`), панель правил + песочница + захват нераспознанных ответов;
- [x] возвраты: `Entity/full-info` → `article.address` `Возврат-27` → `-27`;
- [x] версия в `extension/package.json` поднята до 2.5.0;
- [x] автозагрузка службы вместо заглушек `/service/*`: Windows — задача Планировщика задач `PrintNum` (`ONSTART`, fallback `ONLOGON`), macOS — LaunchAgent `com.printnum.service.plist` (`RunAtLoad`) — сделано в 2.6.0 (см. §2.12);
- [ ] Linux: автозагрузка вместо заглушки `/service/install` (`{"ok": true}`, ничего не ставит) — остаётся в бэклоге, см. §4.

### 2.4. Версия 2.5.1 — выпущено

- [x] автопечать только на `/receiving-v2/main` (на `/search` и других экранах печать заблокирована);
- [x] блокировка печати подписей «Возврат-…» и «Прямой поток-…» (включая преобразование `Возврат-27` → `-27`);
- [x] версия в `extension/package.json` поднята до 2.5.1.

### 2.5. Версия 2.5.2 — выпущено

- [x] ячейка не печатается повторно в течение настраиваемого времени `dedupeMs` (даже если между повторами были другие ячейки; работает для XHR/DOM/scanner);
- [x] TSPL по умолчанию: растровый шрифт + QR, модуль QR 2 px;
- [x] проверка обновлений расширения через `latest.json` + баннер в popup;
- [x] версия в `extension/package.json` поднята до 2.5.2.

### 2.6. Версия 2.5.3 — выпущено

- [x] ReceiveByScanV2: при нескольких объектах в `article.articles[]` берутся только «Отправление» (`typeName === "Отправление"` / `uiArticleType === GRPC_UI_ARTICLE_TYPE_POSTING`), контейнеры («Картонная коробка») игнорируются — их `label` больше не попадает в QR;
- [x] версия в `extension/package.json` поднята до 2.5.3.

### 2.7. Версия 2.5.4 — выпущено

- [x] `install.ps1`: UTF-8 BOM (фикс ошибки синтаксиса в PowerShell 5.1), установка за один запуск — версия из `latest.json`, TSPL-служба, авто-выбор принтера, запись `%APPDATA%\PrintNum\config.json`, запуск и проверка `/status-printer`, поиск Supermium/Chrome/Edge/Opera;
- [x] обновление существующей распакованной папки расширения на месте (без дубля в `%LOCALAPPDATA%`);
- [x] версия в `extension/package.json` поднята до 2.5.4.

### 2.8. Версия 2.5.5 — выпущено

- [x] TSPL-служба теперь форматирует этикетку как GDI: `idNum`, `endLine`, `hybrid` (при выключенном ID печатается основной номер с точкой без суффикса `-1`/`-N`, суффикс — только при включённом ID мелким колонтитулом);
- [x] версия в `extension/package.json` поднята до 2.5.5.

### 2.9. Версия 2.5.6 — выпущено

- [x] TSPL: модуль QR по умолчанию возвращён на 3 px (было 2);
- [x] TSPL: форматирование idNum/endLine/hybrid как в GDI;
- [x] версия в `extension/package.json` поднята до 2.5.6.

### 2.10. Версия 2.5.7 — выпущено

- [x] `install.ps1` по умолчанию ставит GDI-службу (`printnum-win7.exe` из windows.zip, печать через драйвер Windows); TSPL доступен параметром `-Engine tspl`;
- [x] конфиг: `printerMode: "gdi"`, `qrModulePx: 3` (старое значение 2 мигрирует на 3);
- [x] версия в `extension/package.json` поднята до 2.5.7.

### 2.11. Версия 2.5.8 — выпущено

- [x] GDI (`printnum-win7.c`): исправлен разбор `papers` из многострочного `config.json` (раньше после `]` захватывались имена следующих ключей);
- [x] GDI: `/status-printer` и печать больше не считают USB-принтер оффлайн из-за флага `WORK_OFFLINE` (ориентир — `PRINTER_STATUS_*`);
- [x] версия в `extension/package.json` поднята до 2.5.8.

### 2.12. Версия 2.6.0 — выпущено

- [x] автообновление распакованного расширения через локальную службу (`POST /update/extension`, Windows helper `update-extension.ps1`, macOS нативно `curl`+`unzip`), кнопка «Обновить автоматически» в popup и защита от повторного цикла (`appliedVersion`);
- [x] автозагрузка службы: Windows — задача Планировщика задач `PrintNum` (`ONSTART`, fallback `ONLOGON`), macOS — LaunchAgent `com.printnum.service` (`RunAtLoad`);
- [x] нативная macOS-реализация `/service/install|uninstall` и `/update/extension` в `src/main.c`;
- [x] правки `foreignGuard`: проверка `Entity/Find` и точный `Entity/full-info` с `entitySubType=ArticlePosting&imageSize=800`;
- [x] версия в `extension/package.json` поднята до 2.6.0.

### 2.12.1. Версия 2.6.1 — выпущено

- [x] Windows: нативная служба SCM `PrintNum` (автозапуск при загрузке компьютера, без входа в систему) вместо задачи Планировщика задач;
- [x] `printnum-win7.exe --install-service` / `--uninstall-service`, `POST /service/install|uninstall`, `GET /service`, `install.ps1 -Service` (самоповышение прав);
- [x] конфиг и лог службы в `%ProgramData%\PrintNum`, обычный запуск остался в `%APPDATA%\PrintNum`;
- [x] чистка старых способов автозагрузки (`Startup\PrintNum.cmd` и задача `PrintNum`);
- [x] версия в `extension/package.json` поднята до 2.6.1.

### 2.12.2. Версия 2.6.2 — выпущено

- [x] GDI: в этикетке «номер + QR» убран лимит 63% высоты цифр — однозначные и двузначные номера печатаются крупнее (как в TSPL);
- [x] TSPL: убрана точка в конце номера (`endLine:false`);
- [x] версия в `extension/package.json` поднята до 2.6.2.

### 2.13. Что дальше (кандидаты)

- [ ] блокировка «Провести оплату» по факту долга из Ozon (`allPrepaid:false`
      + сумма), а не только по локальной базе;
- [ ] журнал заблокированных выдач (кто, когда, какой clientId) для разбора;
- [ ] экран настроек «что блокируем»: `Выдать` / `Провести оплату` / оба;
- [ ] тесты парсера `Postings`/`search-v2` на сохранённых ответах в CI.

---

## 3. Бэклог (по приоритету)

### 3.1. Высокий приоритет

| Задача | Зачем | Оценка |
|---|---|---|
| Сменить Tauri-ключ из утёкшего `.env` | ключ подписи лежит в публичной истории (`1b69708`); пока он там, кто угодно может подписать «обновление» | 15 мин |
| Скриншоты 1280×800 для карточек магазинов | без них публикация в Chrome/Edge неполная | 30 мин |
| Публикация в Chrome Web Store | $5, максимальный охват, тот же zip | 1 день модерации |
| Opera Add-ons | принимает тот же пакет, бесплатно | 20 мин |

### 3.2. Средний приоритет

| Задача | Зачем | Оценка |
|---|---|---|
| Снизить `build.target` до `es2020` | на Win7 последний Chrome — 109; проверить, что popup не падает на старых сборках | 30 мин |
| Вернуть smoke-тесты в CI по желанию | код джобы — в истории (`git show 912c2e1:.github/workflows/ci.yml`), но wine на раннере медленный и нестабильный | — |
| Тест на разбор ответов Ozon в CI | сейчас `extractSessions`/`extractOrderCodes` проверяются только вручную | 1 ч |
| `install.ps1`: проверка хэшей | сейчас скачивает и запускает без сверки `SHA256SUMS.txt` | 40 мин |
| Ротация и ретраи `postSessions` | при потере пары после F5 проверка должника молчит до новой выдачи | 1 ч |

### 3.3. Низкий приоритет / обсудить

| Задача | Комментарий |
|---|---|
| Связь с прежним репозиторием (`kirill18734/PrintNum`) | **решено не поддерживать**: проект живёт в `SergeiKabak/cPrintNum` отдельно, старые ветки и remote `upstream` удалены |
| Переезд на домен/сайт с инструкцией | GitHub Pages пока хватает |
| Порт службы под macOS/Linux | **сделано в 2.5.0**: TSPL-движок в `src/`, транспорт Windows/macOS/Linux; физическая проверка на IP-802BT проведена через macOS CUPS (USB-C) |
| Firefox-порт | нужен прокси вместо `world: "MAIN"`, аудитория ПВЗ — 0 |
| Мультипринтер (разные принтеры на ячейки/QR) | запросов не было; усложняет C-службу |
| Автообновление расширения | **сделано в 2.6.0**: `POST /update/extension` (Windows GDI — `scripts/update-extension.ps1`; macOS/Linux — нативно `curl` + `unzip`; Windows TSPL — `501 not implemented`), кнопка «Обновить автоматически» в popup, защита от повтора `appliedVersion`; публикация в магазине — альтернативный канал обновлений |

---

## 4. Известные проблемы и подводные камни

| Проблема | Статус / что делать |
|---|---|
| Linux: `/service/install` — заглушка | возвращает `{"ok": true}`, ничего не устанавливает (`src/main.c:2498-2500`); `GET /service` → `{"installed": false}` (`src/main.c:2226`); автозагрузку ставить вручную (`systemd --user`, `crontab @reboot`, `.desktop`) |
| Windows TSPL: `POST /update/extension` | `501 {"error": "not implemented"}` (`src/main.c:2435-2472`, строка 2469); автообновление работает в GDI-службе (`update-extension.ps1`) и на macOS/Linux (POSIX-путь) |
| На 203 dpi 1 px печатается серым | поэтому минимальная клетка 2 px; не уменьшать |
| `clientId` 18+ цифр теряет точность в `JSON.parse` | обходим разбором сырого текста ответа |
| Магазины не могут проверить работу без службы | `Notes for certification` + self-hosted как основной канал |
| Win7: Chrome/Edge 109 — предел | MV3 работает; следить за `target` сборки |
| Ozon меняет API/вёрстку | `pageHook` перехватывает по URL-паттернам (`/giveout/`, `/inbound/`, `/Resolver/`); при поломке смотреть `debtorStats` и консоль `[PrintNum:…]` |
| `.env` с Tauri-ключом в истории | сменить ключ; при желании вычистить `git filter-repo` и force-push (для форка безопасно) |

---

## 5. Шпаргалка по выпуску версии

```bash
cd cPrintNum

# 1. версия
$EDITOR extension/package.json                              # версия X.Y.Z

# 2. проверки
./build.sh                                                  # GDI exe (MinGW, без CRT)
./wine-ctl.sh restart && ./wine-ctl.sh test                 # 27/27
./build_linux.sh && ./build_win.sh                          # TSPL: Linux + кросс-сборка Windows
./build_mac.sh                                              # TSPL: macOS (только на macOS)
gcc -O2 -Wall -Wextra -Werror -Isrc src/qr.c src/canvas.c src/tspl.c tests/test_core.c -o /tmp/test_core && /tmp/test_core
sh tests/smoke_tspl.sh                                      # CLI + HTTP API TSPL (заглушка транспорта)
cd extension && npm run format:check && npm run compile && npm run build && cd ..

# 3. релиз
git add -A && git commit -m "Release X.Y.Z: …"
git push origin main
git tag vX.Y.Z && git push origin vX.Y.Z                    # CI соберёт и опубликует

# 4. после релиза
gh release view vX.Y.Z -R SergeiKabak/cPrintNum
curl -sI https://github.com/SergeiKabak/cPrintNum/releases/latest/download/install.ps1
```

Обновление у оператора (с 2.6.0): в popup расширения — кнопка «Обновить
автоматически»: служба скачивает `printnum-extension-<ver>.zip` из GitHub
Releases и заменяет файлы текущей папки расширения (Windows GDI — через
`update-extension.ps1`; macOS/Linux — нативно `curl` + `unzip`; на Windows
TSPL-сборке `POST /update/extension` → `501`, там вручную). Повторно одна и та
же версия не ставится (`appliedVersion`).

Вручную: распаковать новый архив поверх папки (сохранив `config.json`) → в
`chrome://extensions` нажать «Обновить» → **F5 на вкладке Ozon** (иначе
работает старый `pageHook`).

---

## 6. История версий (крупные вехи)

| Версия | Что вошло |
|---|---|
| **2.6.0** | Автообновление распакованного расширения через локальную службу (`POST /update/extension`: Windows GDI — `update-extension.ps1`, macOS/Linux — нативно `curl` + `unzip`, кнопка «Обновить автоматически» в popup, защита от повтора `appliedVersion`); автозагрузка службы: Windows — Планировщик задач `PrintNum` (`ONSTART`, fallback `ONLOGON`), macOS — LaunchAgent `com.printnum.service.plist` (`RunAtLoad`); нативная macOS-реализация `/service/install\|uninstall` и `/update/extension` в `src/main.c`; правки `foreignGuard` (`Entity/Find` и точный `Entity/full-info` с `entitySubType=ArticlePosting`) |
| **2.5.1** | Автопечать только на странице приёмки `/receiving-v2/main` (XHR-хук на `/search` и других экранах больше не печатает); блокировка печати подписей «Возврат-…» и «Прямой поток-…» во всех правилах разбора |
| **2.5.0** | Кроссплатформенная TSPL-печать (Windows/macOS/Linux): движок `src/` (`main.c`, `qr.c`, `canvas.c`, `tspl.c`, `transport_{win,mac,linux}.c`), QR Nayuki, 1-bit canvas + шахматка/обводка, TSPL `BITMAP` + нативный `TEXT` font `"7"` OCR-B, GAP 3 мм по умолчанию, USB/Spooler/CUPS/libusb, CLI `--tspl-dump`/`--pbm`/`--list-printers`, тесты и CI `tspl-*`, физическая проверка на IP-802BT (macOS CUPS); расширение: декларативные правила перехвата (`ozonRules.ts`), `rules.json` с GitHub Pages (`rulesStore.ts`, TTL/ETag/fallback), панель правил + песочница + захват нераспознанных ответов, возвраты `Entity/full-info` (`Возврат-27` → `-27`) |
| **2.4.2** | Дефолт URL приёмки уточнён на точный путь Ozon `/p-api/inbound/Receive/ReceiveByScanV2` (в `receiveUrl` и README/popup placeholder); матчинг по-прежнему `url.includes(receiveUrl)` |
| **2.4.1** | API приёмки Ozon: поддержан `POST /p-api/inbound/Receive/ReceiveByScanV2`; в popup добавлены настройки «Приёмка по скану: URL и поля ответа» — `receiveUrl`, `receiveAddressPath`, `receiveQrPath` (JSON-path с `[*]`/`[0]`/`[]`); QR приёмки берётся из `article.articles[].article.label` ответа, fallback — `Entity/Find`; встроенный структурный разбор оставлен для пустых путей; настройки прокидываются в `pageHook` через `SETTINGS`; тесты на реальном JSON из Ozon |
| **2.4.0** | QR-энкодер переведён на Nayuki qrcodegen (без malloc/CRT), добавлен быстрый bitset-скоринг масок для v1–v3 (u32) и v4–v10 (u64), GF(256) exp/log для Рида–Соломона, выбор версии по фактическому режиму, `-O2`; новый параметр `qrModulePx` (default 3 px = 0.375 мм, −44% чёрных точек QR, 0=авто, 4=прежний вид); исправления аудита (checked-арифметика/UB, handle leak, fail-open запись, safe LE BMP, checked ByteBuf, строгий JSON/строки/лог); синхронизировано превью расширения (режим/версия, ASCII 32..126); добавлена Windows-джоба CI `windows-smoke` (CLI-демо, API, previewDir, config) |
| **2.3.1** | режим назван «Перехват засыла» и переехал в popup → «Автопечать при размещении»; QR на приёмке берётся из `Entity/Find` (`entity.name`); при выключенном режиме печатается только ячейка из `ReceiveByScan`, без QR; токен обновляется из `POST /api2/stores/select-v2` и запрос повторяется при 401 |
| 2.3.0 | блокировка приёмки чужих отправлений (`foreignGuard`): `Entity/Find` → `full-info` → сравнение `destinationPlaceName` с `stores/current.name`; при несовпадении `ReceiveByScan` не уходит, плашка с названием чужого ПВЗ. Проверено: `ii19995964524` (КОПИЩЕ_1) — блок, `ii21076267591` (МИНСК_89) — проходит |
| 2.2.9 | новый источник ячейки — `/p-api/inbound/ReceiveByScan` (приёмка по скану): `article.articles[].article.position.address` (`"1-2"`, `"275"`), QR из `label`/`barcode` того же объекта |
| **2.2.8** | `TransferByBarcodeArticle`/`TransferPackingArticle`: `cell` понимается и как ячейка (`"382"`, `"163-1"`), и как полка (`"Полка 88"` → `-88`) |
| **2.2.7** | `preview_label` → 1/0/-1: недоступная папка предпросмотра даёт `500 preview failed` вместо молчаливого `200 OK` |
| **2.2.6** | фикс C-парсера JSON: `json_str` не раскрывал `\\`, из-за чего `previewDir` удваивал обратные слэши при каждом сохранении (`Z:\\\\tmp…`, 32 слэша); теперь round-trip стабилен |
| 2.2.5 | проверка ШК привязана к экрану выдачи явно (`/orders/session(-new)/<id>`); приёмка, полки и список заказов не затрагиваются — там сканы уходят в Ozon как раньше |
| 2.2.4 | «Errors» в chrome://extensions: штатные события (блокировка должника, блокировка скана) переведены с `console.warn` на `console.info`; предупреждение «кнопка не найдена» больше не срабатывает на списке заказов (только на `/session(-new)/<id>`) |
| 2.2.3 | фикс: настройка `scanGuard` не доходила до `pageHook` (content script стартует раньше инъекции) — добавлено рукопожатие `SETTINGS_REQUEST` → `SETTINGS`; проверено: чужой/`InRoute` ШК не уходит в Ozon (синтетический 404), свой — проходит |
| 2.2.2 | страж ШК «нет на выдаче» стал опциональным (по умолчанию выключен): он блокировал резолвер — тот же путь, что и печать этикеток, из-за чего переставала работать печать; галка в popup «Должники» |
| 2.2.1 | QR товара берётся из `article.label` (КИЗ/DataMatrix из `barcode` не печатается: непечатаемые разделители и base64 не влезают в QR 43×25); `barcode` — только если `label` нет или он битый |
| 2.2.0 | блокировка выдачи должнику («Провести оплату»/«Выдать», баннер, висящая плашка с крестиком, `shortName` клиента), три триггера проверки (код `clientId*NNNN`, `search-v2`, `Sessions`+`Postings`), сверка ШК со списком «на выдаче» до отправки запроса, чекбокс блокировки в popup |
| 2.1.0 | должники (база + проверка на выдаче, `Sessions`+`Postings`), диагностика пар, self-hosted релизы, CI/CD, страницы, подготовка к магазинам |
| 2.0.x | единая сборка «exe + расширение», режим предпросмотра, RAW ESC/POS, производительность (LRU QR, scratch-буферы, mem-DC), исправления stride/округления, Ctrl+O |
| 1.x | переход на resolver-источник (ячейки + ШК), QR товара рядом с номером, лимит 1–4 цифры, контрольная клетка 2 px, чистка расширения, перенос в `cPrintNum/` |
| 0.x → 1.0 | первый сервер на C без CRT, GDI-печать этикеток, QR, расширение WXT + Preact |
