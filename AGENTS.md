# PrintNum — инструкция для ИИ-агентов

Кратко: как устроен репозиторий, что обязательно проверить и какие правила
соблюдать. Полные нормативные правила —
[`cPrintNum/docs/development-rules.md`](./cPrintNum/docs/development-rules.md).

## Карта

```
cPrintNum/
├── printnum-win7.c      # GDI/ESC-POS служба (Windows, без CRT) — build.sh
├── src/                 # кроссплатформенный TSPL-движок: main.c, qr/canvas/tspl,
│                        #   transport_{win,mac,linux}.c, transport.h
├── build.sh             # Windows GDI exe (MinGW, -nostdlib)
├── build_win.sh         # Windows TSPL exe (MinGW)
├── build_linux.sh       # Linux (gcc + libusb-1.0)
├── build_mac.sh         # macOS (clang + IOKit/CoreFoundation/CUPS)
├── tests/               # test_core.c, smoke_tspl.sh, test_transport_stub.c
├── extension/           # WXT + Preact + TS (клиент для turbo-pvz.ozon.ru)
├── docs/                # features.md, status-and-roadmap.md, platform-matrix.md,
│                        #   development-rules.md, improvement-plan.md, privacy.md,
│                        #   edge-store-listing.md
├── scripts/             # install.ps1, update-extension.ps1, release.sh
└── README.md            # ЕДИНАЯ база знаний (контракт API, рецепты, инварианты)
../.github/workflows/    # ci.yml, release.yml, pages.yml
../docs/                 # GitHub Pages: index/install/privacy.html, rules.json, latest.json
```

## Целевые платформы

Windows 7 SP1 x64, Windows 10/11 x64, macOS 12+, Linux x86_64 (glibc, libusb).
Любая новая возможность должна работать на всех трёх ОС либо явно отдавать
ошибку/отсутствовать в `features` и быть описана в документации.

## Обязательные проверки перед сдачей

```bash
cd cPrintNum
# L0/L1: ядро без предупреждений + юнит-тест
gcc -O2 -Wall -Wextra -Werror -Isrc src/qr.c src/canvas.c src/tspl.c tests/test_core.c -o /tmp/test_core && /tmp/test_core
# L2: CLI + HTTP API с транспортной заглушкой
sh tests/smoke_tspl.sh
# L3: сборки затронутых ОС
./build_win.sh            # MinGW
./build_linux.sh          # нужен libusb-1.0-0-dev
./build_mac.sh            # только на macOS
./build.sh                # Windows GDI exe (без CRT)

cd extension
npm run format:check && npm run compile && npm run build
```

Правила и антипаттерны — в `cPrintNum/docs/development-rules.md` §2, §5, §10.
Коротко о главном:

- новый функционал — только в `src/`, не в `printnum-win7.c` (кроме багфиксов);
- платформенный код — только в `transport_*.c` / под `#ifdef`;
- Windows 7: без CRT, `-municode`, подсистема GUI;
- контракт HTTP API одинаков на всех ОС; различия — только в `features`;
- код и документация (`cPrintNum/README.md`, `docs/features.md`) — одним коммитом;
- перед сдачей — прогнать проверки и приложить их вывод; «готово» без
  выполненных команд не принимается.

## Ревью

Изменения принимаются только после независимой проверки (reviewer):
факты в доках против кода, прохождение L0–L3, соблюдение правил. Замечания
ревьюера блокируют сдачу до устранения.
