# PrintNum — фичи и планы

Документ фиксирует функциональность проекта и планы по развитию.
Текущая стабильная линия — ветка `main` (версия 2.6.2).

## 1. Что работает в main

| Фича | Где / как |
|---|---|
| Печать этикеток ячеек 1–4 цифры и полок (`-88`) | C-служба `printnum-win7.exe`, `POST /print-number` |
| QR товара рядом с номером (`qrWithNumber`) | `printnumber` + `qrModulePx`, этикетка 43×25 |
| Печать только ШК (`print-barcode`) | `POST /print-barcode` |
| Предпросмотр в BMP вместо печати | `previewDir` в `config.json` |
| Автопечать на приёмке Ozon | `pageHook` + `background` + `/print-number`; только `/receiving-v2/main` |
| Перехват ответов Ozon по декларативным правилам | `ozonRules.ts`, `rules.json` с GitHub Pages |
| Проверка должников и блокировка выдачи | `debtorWatch`, `giveoutGuard`, локальная база должников |
| Блокировка приёмки чужих отправлений | `foreignGuard`: `Entity/Find` → `full-info` (`entitySubType=ArticlePosting`) → `destinationPlaceName` |
| Автозагрузка службы (Windows) | нативная служба Windows (SCM) `PrintNum`, автозапуск при загрузке; `install.ps1 -Service`, `printnum-win7.exe --install-service`, `POST /service/install` |
| Автозагрузка службы (macOS) | LaunchAgent `~/Library/LaunchAgents/com.printnum.service.plist`, `RunAtLoad` (запуск при входе в систему), `POST /service/install` |
| Автообновление распакованного расширения | `POST /update/extension`: Windows — `scripts/update-extension.ps1`; macOS — нативно `curl` + `unzip`, замена файлов в папке текущего расширения; кнопка в popup |
| Защита автообновления от повтора | `appliedVersion` в `updateInfo`: после успешной замены файлов та же версия повторно не ставится |
| Обновление правил и проверка версии | `rulesStore.ts`, `updateCheck.ts`, баннер в popup |

## 2. COM-сканер штрихкодов (экспериментальная фича)

Статус: **экспериментальная ветка `feat/com-scanner-autodetect` остановлена и удалена**.
Код фичи в `main` не переносился; ниже зафиксированы результаты и план,
чтобы не потерять наработки.

### 2.1. Что было сделано в экспериментальной ветке

**C-служба (`printnum-win7.c`, GDI):**
- фоновый поток чтения COM-порта сканера;
- автоопределение порта через реестр `HKLM\HARDWARE\DEVICEMAP\SERIALCOMM`;
- настройки `scanner_port`, `scanner_baud` (по умолчанию 9600, 8N1),
  `scanner_enabled`, `scanner_auto`;
- кольцевой буфер сканов (16 записей) с порядковым номером `seq`;
- API: `GET /scan/ports`, `GET /scan/status`, `GET /scan/next?since=&timeout=`
  (long-poll в отдельном потоке), `POST /scan/config`;
- тестовый хук `POST /scan/_test` только при `PRINTNUM_TEST_SCAN=1`;
- признак `com-scanner` в `features` ответа `/config`.

**Расширение:**
- `scannerClient.ts`: long-poll `/scan/next`, событие `onScan`,
  проверка доступности `checkScannerAvailable()`, список портов;
- `ScannerPanel.tsx` в popup: статус, порт, последний скан, вкл/выкл;
- вставка полученного кода в активное поле страницы Ozon и нажатие Enter
  (`sendPrintNum.content.ts`);
- активная вкладка: вставка только при `document.visibilityState === "visible"`.

**Найденные и исправленные проблемы:**
- прямой `fetch` из content script на `http://127.0.0.1:5000` на HTTPS-странице
  Ozon блокируется (CSP / Private Network Access) — запросы сканера переведены
  через background service worker (`scannerFetch`);
- content script стартует на `document_start`, когда service worker/служба
  могут быть не готовы — добавлен повтор первичной проверки раз в 2 с;
- новый клиент не должен получать старые сканы — baseline `lastSeq` через
  `/scan/status` + защита от гонки stop/start через поколение цикла.

### 2.2. Результаты замеров

Замеры проводились на macOS с Chrome for Testing, расширение из ветки,
служба под Wine, страница `https://turbo-pvz.ozon.ru/search`, код
`ii19384691218`.

| Что мерили | Результат |
|---|---|
| `PrintNumScan.pick("ii19384691218")` — синхронная эмуляция 13 символов | 2.7–3.4 мс (первый холодный вызов 5.8 мс) |
| Реакция Ozon: появление `filter=...` в URL | 106–247 мс |
| Реакция Ozon: появление результата «Отправление» | 440–596 мс |
| Серверный путь `/scan/_test` → вставка в поле (включая запуск `curl`, Wine, watcher 1 мс) | ~18 мс |
| Тот же путь после холодного старта браузера (с retry-инициализацией) | ~18 мс |

Вывод: серверный путь не быстрее посимвольной эмуляции по самой вставке
(дополнительные hop'ы: COM/HTTP → background → content script), но он нужен
для реального COM-сканера, атомарной вставки кода целиком и отказа от
зависимости от HID-эмуляции. На нативной Windows 10 без Wine/`curl` задержка
должна быть меньше.

### 2.3. Ограничения текущей реализации

- **Netum C750:** нужен режим USB Virtual COM / CDC. В HID-режиме «клавиатура»
  служба скан не видит; текущий код перехватывает только COM-порт.
- **Неактивный/закрытый браузер:**
  - при `document.visibilityState !== "visible"` вставка сейчас блокируется;
  - если Chrome закрыт, расширение не работает — запускать браузер должна
    C-служба;
  - при запуске нового браузера текущий baseline `lastSeq` отбросит скан,
    который стал причиной запуска (нужен pending-скан).
- **Поиск поля ввода:** при отсутствии фокуса берётся первый
  `input[type=text]`; на `/search` это выбор ПВЗ, а не поле штрихкода.
- **TSPL-служба (`src/main.c`):** COM-сканер и `/scan/*` не реализованы,
  только GDI-служба `printnum-win7.exe`.
- **Физический COM-сканер на Windows 10:** не проверялся.

## 3. План развития COM-сканера (следующая итерация)

Цель: сканировать штрихкод Netum C750 в фоне, при необходимости открывать
браузер и вставлять код в поле поиска/приёмки без ручных действий оператора.

1. **Подготовка сканера**
   - перевести Netum C750 в USB Virtual COM (CDC/Serial) конфигурационным ШК;
   - проверить baud/8N1 (по умолчанию 9600) и терминатор `CR`/`LF`;
   - при нескольких COM-устройствах предусмотреть явный `scanner_port`.

2. **C-служба: захват и запуск браузера**
   - читать COM в фоне и хранить последний скан как `pending` до доставки;
   - определять, запущен ли браузер (Chrome / Edge / Supermium / Opera);
   - если браузер закрыт — запускать его на `https://turbo-pvz.ozon.ru/search`;
   - не отбрасывать pending-скан при подключении нового клиента;
   - для уже запущенного браузера — поднимать окно/вкладку (через расширение
     `chrome.windows.update` / `chrome.tabs.update`).

3. **Расширение: доставка и поле ввода**
   - один центральный long-poll в background вместо отдельного на каждую вкладку;
   - снять/переработать guard `visibilityState` для вставки в фоне;
   - искать поле по placeholder `Введите или отсканируйте штрихкод`
     (запасной вариант — навигация на `/search` и фокус поля);
   - после вставки кода отправлять `input`/`change` и `Enter`;
   - не вставлять в селектор ПВЗ и другие `input[type=text]`.

4. **Проверка на Windows 10**
   - физический Netum C750 в COM-режиме;
   - сценарий «браузер закрыт → скан → открылся браузер → найденное поле → поиск → печать»;
   - сценарий «браузер свёрнут → скан → окно поднялось → вставка»;
   - несколько вкладок Ozon (вставка только в одну);
   - перезапуск службы/COM-порта, повторное подключение;
   - замер задержки от терминатора скана до вставки в поле нативной Windows 10.

5. **Опционально**
   - поддержка TSPL-службой (`src/main.c`) или явная пометка, что COM-сканер
     доступен только в GDI-службе;
   - fallback для HID-сканера через Raw Input, если C750 нельзя перевести в COM.

## 4. Нативная macOS-реализация

Добавлено в `src/main.c` (сборка `dist/printnum-mac`):
- `GET /service` проверяет наличие `~/Library/LaunchAgents/com.printnum.service.plist`;
- `POST /service/install` создаёт LaunchAgent с `ProgramArguments = [<путь к printnum-mac>, --service]` и `RunAtLoad=true`;
- `POST /service/uninstall` выгружает/удаляет LaunchAgent;
- `POST /update/extension` валидирует `version`/GitHub URL, скачивает `printnum-extension-<ver>.zip` через `/usr/bin/curl`, распаковывает через `/usr/bin/unzip`, проверяет `manifest.json` и атомарно заменяет папку расширения (backup + rollback);
- поиск папки расширения: `PRINTNUM_EXTENSION_DIR` (для отладки), рядом с бинарником (`extension/`), затем по профилям Chrome/Chromium/Edge/Supermium/Opera в `~/Library/Application Support/...`;
- `updateCheck` сохраняет `appliedVersion`, чтобы после успешной замены не запускать установку по кругу до выхода новой версии.

Проверено на macOS (нативная служба `dist/printnum-mac`, без Wine):
- `/service/install` создаёт plist, `/service/uninstall` удаляет;
- `/update/extension` скачал реальный архив `v2.5.8`, заменил файлы в тестовой папке расширения;
- popup: баннер «Доступна версия 2.5.9» → «Обновить автоматически» → один вызов обновления → перезагрузка расширения → повторный запуск не запускает обновление заново.
