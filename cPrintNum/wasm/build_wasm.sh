#!/bin/sh
# build_wasm.sh — сборка TSPL-движка в self-contained wasm32 (ноль импортов).
#
# Требуется clang с целями wasm32 + wasm-ld (lld). Без libc/WASI:
# заголовки берутся из wasm/include, рантайм (memcpy/malloc/...) — wasm/runtime.c.
# Файловые функции canvas_save_pbm/tspl_save_file исключены через -DPN_WASM.
set -eu

ROOT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT_DIR"

OUT="${PN_WASM_OUT:-extension/public/printnum_engine.wasm}"
CC="${CC:-clang}"

mkdir -p "$(dirname -- "$OUT")"

"$CC" --target=wasm32 -nostdlib -O2 -ffreestanding -fno-builtin -DPN_WASM \
    -Iwasm/include -Isrc \
    -Wl,--no-entry \
    -Wl,-z,stack-size=131072 \
    -Wl,--export=pn_alloc \
    -Wl,--export=pn_free \
    -Wl,--export=pn_label_build \
    -Wl,--export=pn_barcode_build \
    -Wl,--export=pn_label_result_free \
    -Wl,--export=pn_version \
    -o "$OUT" \
    src/qr.c src/canvas.c src/tspl.c src/label.c wasm/runtime.c

echo "built $OUT ($(wc -c < "$OUT") bytes)"
