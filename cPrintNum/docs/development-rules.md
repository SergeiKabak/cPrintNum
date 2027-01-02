# PrintNum — правила разработки: платформы, проверки, новый функционал

Документ нормативный: он отвечает на вопрос **«что обязан сделать автор изменения,
чтобы фича считалась готовой и не сломалась на одной из платформ»**.

Цель проекта — **один сервер печати, одинаково работающий на Windows 7–11,
macOS и Linux**, и одно расширение для Chrome/Edge/Opera 109+.

Смежные документы:

| Документ | О чём |
|---|---|
| [`../README.md`](../README.md) | база знаний: контракт API, логика этикеток, рецепты изменений (§7) |
| [`features.md`](./features.md) | что работает сейчас |
| [`status-and-roadmap.md`](./status-and-roadmap.md) | статус, бэклог, известные проблемы |
| [`improvement-plan.md`](./improvement-plan.md) | план устранения слабых мест (по итогам аудита) |
| [`../../AGENTS.md`](../../AGENTS.md) | краткая инструкция для ИИ-агентов и ревьюеров |

---

## 1. Целевые платформы

| Платформа | Минимальная версия | Компилятор/зависимости | Артефакт |
|---|---|---|---|
| Windows (GDI/ESC-POS служба) | 7 SP1 x64 | MinGW-w64, `-nostdlib` (без CRT), `-municode`, `-mwindows` | `printnum-win7.exe` (из `printnum-win7.c`, `build.sh`) |
| Windows (TSPL) | 7 SP1 x64 | MinGW-w64 | `dist/printnum-win7.exe` (из `src/`, `build_win.sh`) |
| Windows 10/11 x64 | — | то же, тот же артефакт | — |
| macOS | 12+, arm64 (`macos-latest` собирает только arm64; Intel — при сборке на Intel, универсальный бинарник пока не собирается — `improvement-plan.md` P1-6) | clang, IOKit/CoreFoundation/CUPS (`-lcups`) | `dist/printnum-mac` (`build_mac.sh`) |
| Linux | x86_64, glibc | gcc, `libusb-1.0-0-dev`; доступ к USB без root — udev-правила | `dist/printnum-linux` (`build_linux.sh`) |
| Браузер | Chrome/Edge/Opera 109+ (MV3) | Node 20, WXT, Preact, TS | `extension/output/chrome-mv3`, `dist/store/*.zip` |

**Не поддерживается** (не «должно работать по умолчанию»): Windows x86/ARM,
Linux ARM, macOS < 12, Firefox (нужен прокси вместо `world: "MAIN"`),
браузеры младше 109 (Win7 выше 109 не обновляется).

Платформенные уровни поддержки:

- **Tier 1 (обязателен для любой фичи)** — Windows 7 SP1 x64, Windows 10/11 x64,
  macOS, Linux.
- Фича, доступная не на всех платформах, обязана:
  1. возвращать внятную ошибку (`501 not implemented` / `{"error": …}`), а не
     молча ничего не делать;
  2. **не** попадать в список `features` на платформе, где её нет;
  3. быть явно указана в [`platform-matrix.md`](./platform-matrix.md) и в
     [`features.md`](./features.md), а её отсутствие — в `improvement-plan.md` (P1).

---

## 2. Инварианты (нарушение = блокер ревью)

1. **Один источник правды на возможность.** Сейчас в репозитории два сервера:
   `printnum-win7.c` (GDI/ESC-POS, только Windows, без CRT — то, что публикуется
   как основной `printnum-win7.exe`) и `src/*` (кроссплатформенный TSPL-движок).
   Правило до их объединения: **новый функционал — только в `src/`**;
   `printnum-win7.c` получает только багфиксы и правки контракта, если фичу
   нельзя не сделать на GDI-службе. Любой новый эндпоинт/настройка появляются
   в обоих серверах либо явно документируются как TSPL-only.
2. **Платформенный код изолирован.** Win/macOS/Linux-специфика — только в
   `src/transport_win.c`, `src/transport_mac.c`, `src/transport_linux.c` и под
   `#ifdef _WIN32 / __APPLE__` в `src/main.c`. Интерфейс — `src/transport.h`
   (`transport_list_printers`, `transport_send_raw`, `transport_last_error`).
   Общие файлы (`qr.c`, `canvas.c`, `tspl.c`) обязаны компилироваться без
   системных API.
3. **Windows 7 без CRT.** В `printnum-win7.c`/`build.sh`: `-nostdlib`, только
   системные DLL Windows 7, `-municode`, подсистема `Windows GUI`. CI проверяет
   отсутствие `api-ms-win-crt` и `Subsystem: Windows GUI`.
4. **Один HTTP-контракт на всех ОС.** Порт 127.0.0.1:5000, эндпоинты, коды ответов,
   текстовые тела (`OK`), формат JSON — одинаковые. Различия — только в `features`
   и в предсказуемых кодах ошибок.
5. **Никаких Win-only допущений в общем коде**: пути в UTF-8 (`utf8_to_wide` —
   только под `_WIN32`), переводы строк, `snprintf` (не `sprintf`), `size_t`,
   только `str_copy`/`str_append`/`Jb`-сборщик JSON — без «сырых» буферов.
6. **Кириллица в печать не выводится** (Code128/QR/TEXT) — см. инварианты в
   `README.md` §6. Проверка текста и на клиенте, и на сервере.
7. **Локальный сервер не доверяет браузеру.** Любой эндпоинт, который меняет
   файлы/запускает процессы (`/update/extension`, `/service/install`, `/config`
   с путями), обязан иметь защиту от вызова со стороннего сайта (Origin/Referer/
   токен) — см. `improvement-plan.md` P0-1, P0-2.
8. **Расширение не является платформенным посредником.** Сервер обязан уметь всё,
   что умеет расширение, без браузера (CLI/HTTP), иначе это не проверяется в CI.
9. **Артефакты не коммитятся** (`dist/`, `*.exe`, `node_modules`, `*.bmp`) —
   они перечислены в `.gitignore`.
10. **Версия одна**: `extension/package.json` → `package-lock.json` →
    `docs/latest.json` → `README`/`status-and-roadmap`/`features` — поднимаются в
    одном коммите релиза.

---

## 3. Что делать при добавлении функционала

Порядок для любой фичи:

1. **Опиши контракт до кода**: эндпоинт/настройка/поле `config.json`, поведение
   на 3 ОС, что делать при отсутствии принтера/папки/сети, какие коды ошибок.
2. **Сервер** (`src/`):
   - общий код — без `#ifdef`; платформенные ветки — через `transport_*`;
   - настройка — в `Config` + `cfg_defaults` + `cfg_load` +
     `apply_config_json` + `cfg_to_json_jb` + `cfg_save` + `config.json`
     (и в `dist/config.json`);
   - признак возможности — в `features` (`cfg_to_json_jb`, `with_features`);
   - данные/ввод — лимиты и валидация (как `is_printable` для ячеек).
3. **Второй сервер** (`printnum-win7.c`): либо поддержка, либо явная запись в
   документации, что фича TSPL-only.
4. **Расширение** (`extension/src/`): тип настройки + дефолт, UI в
   `PrintSettingsPanel`/`App.tsx` (если нужно), мягкая деградация при отсутствии
   сервера (`api.ts` — запросы не бросают исключение наружу).
5. **Тесты**: юнит (`tests/test_core.c`), smoke (`tests/smoke_tspl.sh`), при
   необходимости — новый скрипт `tests/smoke_<фича>.sh` + шаг в `ci.yml`.
6. **Документация** — в том же коммите: `cPrintNum/README.md` (KB, §3.7 контракт,
   §7 рецепты, §6 инварианты), `docs/features.md`, при необходимости
   `docs/status-and-roadmap.md`.
7. **CI** — убедись, что новая фича проверяется хотя бы на одной ОС, а сборка —
   на всех трёх.

### 3.1. Матрица «тип изменения → что проверить»

| Тип изменения | Обязательные проверки | Документы |
|---|---|---|
| Ядро печати (`qr.c`, `canvas.c`, `tspl.c`) | `gcc -Werror` тест ядра; `--tspl-dump` → визуальная сверка; smoke; сборка Windows/macOS | README §3.10–3.12, §6 |
| Транспорт (`transport_*.c`) | сборка **каждой** ОС; `--list-printers`; физическая печать на целевой ОС | README §3.16–3.17, матрица платформ |
| HTTP API / конфиг (`src/main.c`, `printnum-win7.c`) | `test_core` + `smoke_tspl.sh` + `wine-ctl.sh test` (Windows GDI) + `windows-smoke` | README §3.7, §3.8; `features.md` |
| Автозагрузка / автообновление (`/service/*`, `/update/extension`) | сборка 3 ОС + реальный вызов эндпоинта на Windows и macOS (ручной прогон), Linux — явный отказ | README §3.7, `status-and-roadmap` |
| Скрипты установки (`scripts/*.ps1`, `install.html`) | прогон на чистой Windows (PowerShell 5.1, BOM UTF-8), сверка `SHA256SUMS` | `docs/install.html`, `edge-store-listing` |
| Расширение (`extension/src/**`) | `npm run format:check`, `npm run compile`, `npm run build`, проверка манифеста, ручная проверка в браузере | README §4, §5 |
| Правила перехвата Ozon (`ozonRules.ts`, `docs/rules.json`) | тест на сохранённом JSON ответа (`PrintNumHook.emit`/`evaluateRules`); валидация `rules.json` | README §7.1 |
| CI (`.github/workflows/**`) | прогон на ветке, сверка времени джоб, `act`/`workflow_dispatch` при возможности | этот документ, README §8 |

---

## 4. Уровни проверки

| Уровень | Что проверяет | Команда | Где выполняется |
|---|---|---|---|
| **L0 статический** | предупреждения компилятора, типы TS, формат, манифест | `gcc/clang/mingw -Wall -Wextra -Werror` (сейчас `-Werror` есть в локальном тесте ядра и джобе `tspl-linux`; TSPL-сборки и macOS-CI идут без `-Werror` — `improvement-plan.md` P2-8/P2-10), `npm run format:check`, `npm run compile`, манифест-чек из `ci.yml` | локально + CI |
| **L1 юнит** | `qr.c`, `canvas.c`, `tspl.c` без транспорта | `gcc -O2 -Wall -Wextra -Werror -Isrc src/qr.c src/canvas.c src/tspl.c tests/test_core.c -o /tmp/test_core && /tmp/test_core` | локально + CI (Linux/macOS) |
| **L2 smoke** | CLI (`--tspl-dump`, `--pbm`, `--list-printers`) + HTTP API с транспортной заглушкой | `sh cPrintNum/tests/smoke_tspl.sh` | локально + CI (Linux) |
| **L2' Windows smoke** | реальный `printnum-win7.exe` (GDI): CLI, `/config`, `/print-number`, `/print-barcode`, `previewDir`, сохранение `config.json` | `windows-smoke` джоба `ci.yml` | CI |
| **L3 сборка всех ОС** | Windows (без CRT) / Linux (libusb) / macOS (IOKit+CUPS) | `build.sh`, `build_win.sh`, `build_linux.sh`, `build_mac.sh` | локально + CI |
| **L4 железо** | реальная печать: TSPL — IP-802BT через CUPS/USB или `--tspl-dump`/`--pbm` + печать дампа; GDI — принтер под Windows (`--demo-file`/`--demo-qr` → печать) | вручную, сверка этикетки глазами | человек |

Минимум перед любым PR: **L0 + L1 + L2 + сборка затронутых ОС**.
Перед релизом: **всё, включая L2' и L3**; L4 — как минимум один прогон на
изменившемся пути печати.

---

## 5. Правила CI/CD

1. **Каждая ОС собирается в CI**: Windows (MinGW, GDI + TSPL), Linux (gcc +
   libusb), macOS (clang + IOKit/CUPS). Пропуск сборки ОС — только если джоба
   недоступна (macOS capacity), и это должно быть видно как `continue-on-error`,
   а не как «зелёный» релиз без бинарника — в релиз-ноутах фиксируется явно.
2. **Проверка Windows-7-специфики** (отсутствие CRT, GUI-подсистема) — в CI
   обязательна для **каждого** Windows exe. Сейчас проверяется только GDI
   `printnum-win7.exe` (`ci.yml`, джоба `server`); TSPL-Windows exe — нет,
   добавить (см. `improvement-plan.md` P1-5, P2-7).
3. **Smoke реального HTTP API** — минимум на Linux (заглушка транспорта) и на
   Windows (реальный exe). macOS: сборка + тест ядра; smoke — по возможности
   (`smoke_tspl.sh` работает и на macOS).
4. **Публикация релиза не может опережать проверки**: `publish` зависит от
   `build`; в `build` должны входить `test_core`, `smoke_tspl.sh`, проверка
   манифеста расширения и `format:check`. Сейчас в `release.yml` их нет —
   добавить job `verify` (`improvement-plan.md` P2-2), а также закрыть гонку
   `publish`/`macos` (P2-1).
5. **Никаких «тихих» `|| true`** в шагах проверок: если шаг может быть пустым —
   переписать так, чтобы ошибка компилятора валила шаг (сейчас в `server`-джобе
   `out=$(…) \|\| true` + проверка непустого вывода — этот обход закрывается
   `improvement-plan.md` P2-10).
6. **Дубли прогонов**: `release.yml` запускается только на тегах и
   `workflow_dispatch`; `ci.yml` — на push/PR с `concurrency` (уже есть).
7. **Валидация данных перед публикацией**: `docs/rules.json` и
   `docs/latest.json` должны проверяться на валидный JSON и ожидаемые поля в
   `pages.yml` (сейчас не реализовано — `improvement-plan.md` P2-6).
8. **Кэш**: npm — через `cache-dependency-path`; apt — по возможности не тратить
   время на обновление индексов в джобах, где пакеты не меняются.
9. **Время джобы** — ориентир: ≤ 5 минут. Дольше — повод выделить медленный шаг
   или разбить джобу.

---

## 6. Definition of Done (чек-лист PR)

- [ ] Контракт описан (эндпоинт/настройка/поведение на 3 ОС).
- [ ] Код в `src/` (или обоснованно в `printnum-win7.c`), платформенные ветки
      изолированы.
- [ ] `test_core` зелёный; новый код ядра покрыт тестом.
- [ ] `smoke_tspl.sh` зелёный; новый эндпоинт/настройка добавлены в smoke.
- [ ] Сборка Windows/Linux/macOS проходит (L0/L3), предупреждений нет.
- [ ] Расширение: `format:check`, `compile`, `build`, манифест — зелёные.
- [ ] `features` в `/config` отражает новую возможность.
- [ ] Документация обновлена: `cPrintNum/README.md` (KB), `docs/features.md`,
      при необходимости `status-and-roadmap.md`, `docs/*.html`.
- [ ] Тесты/проверки добавлены в CI, если фича того требует.
- [ ] Ревью вторым агентом/человеком пройдено (см. §10).

---

## 7. Правила выпуска версии

См. `status-and-roadmap.md` §5. Дополнительно:

- `docs/latest.json` (`version`, `releaseUrl`, `downloadUrl`, `extensionZipUrl`,
  `notes`) обновляется в том же коммите, что и `package.json`;
- `SHA256SUMS.txt` пересчитывается при любом изменении состава релиза
  (в `release.yml` это делается после добавления macOS-бинарника);
- в релиз-ноутах обязательно: поддерживаемые ОС, изменения контракта API,
  инструкция обновления (распаковать поверх, сохранить `config.json`, F5 на
  вкладке Ozon).

---

## 8. Правила документации

1. `cPrintNum/README.md` — **единая база знаний**; изменения кода и KB идут
   одним коммитом.
2. Никаких «голых» утверждений о платформах: «работает на Windows/macOS/Linux»
   — только если это подтверждено сборкой/CI/тестом.
3. Устаревшее не удаляется молча: переносится в `README.md` §9 «История,
   устаревшее, мёртвый код» (как уже сделано для `printnum-win7.c`).
4. Числа (размеры, пиксели, дефолты) обязаны совпадать с кодом; при изменении
   геометрии — один источник (в research-ветке это WASM-движок `label.c`,
   в `main` — синхронно с `qrLabel.ts`).

---

## 9. Роли при работе с ИИ-агентами

- **Исполнитель (worker)** — пишет код/документы по заданию, прикладывает
  доказательства (вывод команд, логи).
- **Контролёр качества (reviewer)** — независимо проверяет: факты в документах
  против кода, отсутствие регрессий, прохождение L0–L3, соответствие этому
  документу. Его замечания блокируют сдачу.
- Запрещено отчитываться «готово» без фактического запуска проверок; в отчёте
  указываются команды и их результат.

---

## 10. Антипаттерны (что уже случалось / чего не делать)

| Антипаттерн | Почему плохо |
|---|---|
| Фича только в `src/main.c`, без `printnum-win7.c` и без пометки в доках | основной exe для Windows её не получит |
| Новый `#ifdef _WIN32` в общем коде | ломает сборку Linux/macOS (`-Werror`) |
| `\|\| true` в проверке компилятора | «зелёный» CI при предупреждениях |
| Релиз без smoke/тестов в `build` | артефакты могут быть нерабочими |
| `Access-Control-Allow-Origin: *` на мутирующих эндпоинтах | сторонний сайт может управлять печатью/обновлением |
| Правка только в C без превью (в `main` — `qrLabel.ts`, в research — WASM-движок) | превью расширения расходится с печатью |
| Документация «в следующем PR» | KB перестаёт быть источником правды |
| Скрипты PowerShell без UTF-8 BOM | PowerShell 5.1 ломает кириллицу |
