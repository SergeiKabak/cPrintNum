#!/bin/sh
# build_linux.sh — сборка PrintNum TSPL для Linux (gcc + libusb-1.0).
#
# Требуется пакет libusb-1.0-0-dev (заголовок libusb-1.0/libusb.h и -lusb-1.0).
# Результат: dist/printnum-linux
set -e

ROOT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$ROOT_DIR"

CC="${CC:-gcc}"
if ! command -v "$CC" >/dev/null 2>&1; then
    echo "Ошибка: не найден компилятор $CC." >&2
    exit 1
fi
if ! printf '#include <libusb-1.0/libusb.h>\nint main(void){libusb_init(0);return 0;}\n' | \
     "$CC" -x c - -lusb-1.0 -o /tmp/pn_usb_probe 2>/dev/null; then
    echo "Ошибка: нужны libusb-1.0-0-dev (libusb.h) и -lusb-1.0." >&2
    echo "  Debian/Ubuntu: sudo apt install libusb-1.0-0-dev" >&2
    echo "  Fedora:        sudo dnf install libusb1-devel" >&2
    exit 1
fi
rm -f /tmp/pn_usb_probe

mkdir -p dist
echo "=== Сборка PrintNum TSPL (Linux, libusb) ==="
"$CC" -O2 -Wall -Wextra \
    src/main.c src/qr.c src/canvas.c src/tspl.c src/label.c src/transport_linux.c \
    -lusb-1.0 -o dist/printnum-linux

echo "OK: dist/printnum-linux"
echo "Примечание: для доступа к USB-принтеру без root нужны udev-правила (uaccess/plugdev)."
