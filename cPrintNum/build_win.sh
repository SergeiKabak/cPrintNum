#!/bin/sh
# build_win.sh — сборка PrintNum для Windows 7+ (MinGW-w64, консольная сборка).
#
# Собирает TSPL-версию: src/main.c + qr.c + canvas.c + tspl.c + transport_win.c
# Результат: dist/printnum-win7.exe (корневой printnum-win7.exe не трогается).
set -e

ROOT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$ROOT_DIR"

CC="${CC:-x86_64-w64-mingw32-gcc}"

if ! command -v "$CC" >/dev/null 2>&1; then
    echo "Ошибка: не найден кросс-компилятор MinGW-w64 ($CC)." >&2
    echo "  macOS:         brew install mingw-w64" >&2
    echo "  Debian/Ubuntu: sudo apt install mingw-w64" >&2
    echo "  Fedora:        sudo dnf install mingw64-gcc" >&2
    echo "  Либо задайте CC=/path/to/x86_64-w64-mingw32-gcc" >&2
    exit 1
fi

mkdir -p dist

echo "=== Сборка PrintNum TSPL (Windows, MinGW) ==="
"$CC" -O2 -Wall -Wextra \
    src/main.c src/qr.c src/canvas.c src/tspl.c src/label.c src/transport_win.c \
    -o dist/printnum-win7.exe \
    -lws2_32 -lsetupapi -lwinspool -ladvapi32

echo "OK: dist/printnum-win7.exe"
