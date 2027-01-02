#!/bin/sh
# build_mac.sh — сборка PrintNum для macOS (Clang, IOKit + CUPS).
#
# Результат: dist/printnum-mac
set -e

ROOT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$ROOT_DIR"

CC="${CC:-clang}"

if ! command -v "$CC" >/dev/null 2>&1; then
    echo "Ошибка: не найден компилятор $CC (установите Xcode Command Line Tools)." >&2
    exit 1
fi

mkdir -p dist

echo "=== Сборка PrintNum TSPL (macOS) ==="
"$CC" -O2 -Wall -Wextra \
    src/main.c src/qr.c src/canvas.c src/tspl.c src/label.c src/transport_mac.c \
    -framework IOKit -framework CoreFoundation -lcups \
    -o dist/printnum-mac

echo "OK: dist/printnum-mac"
