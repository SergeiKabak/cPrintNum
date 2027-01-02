#!/bin/sh
# smoke_tspl.sh — Linux/macOS smoke-тест кроссплатформенной TSPL-службы.
#
# Собирает бинарник с транспортной заглушкой, проверяет CLI (--tspl-dump,
# --pbm, --list-printers) и HTTP API на 127.0.0.1:5000 (с previewDir).
set -eu

ROOT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT_DIR"

CC="${CC:-gcc}"
BIN="${PN_SMOKE_BIN:-/tmp/pn-tspl}"

WORK_DIR=$(mktemp -d "${TMPDIR:-/tmp}/pn-smoke.XXXXXX")
CFG_DIR="$WORK_DIR/cfg"
PREVIEW_DIR="$WORK_DIR/preview"
mkdir -p "$CFG_DIR" "$PREVIEW_DIR"
SERVER_PID=""

cleanup() {
    if [ -n "$SERVER_PID" ]; then
        kill "$SERVER_PID" 2>/dev/null || true
        wait "$SERVER_PID" 2>/dev/null || true
        SERVER_PID=""
    fi
    rm -rf "$WORK_DIR"
}

trap cleanup 0
trap 'exit 1' 1 2 15

fail() {
    echo "FAIL: $*" >&2
    if [ -f "$WORK_DIR/server.log" ]; then
        echo "--- server.log ---" >&2
        cat "$WORK_DIR/server.log" >&2
    fi
    exit 1
}

echo "== 1. Сборка с транспортной заглушкой =="
"$CC" -O2 -Wall -Wextra -Werror -Isrc \
    src/main.c src/qr.c src/canvas.c src/tspl.c src/label.c \
    tests/test_transport_stub.c \
    -o "$BIN"

# CLI не должен читать/писать конфиг в домашний каталог.
export PRINTNUM_CONFIG_DIR="$CFG_DIR"

echo "== 2. CLI: --tspl-dump =="
TSPL_OUT="$WORK_DIR/out.tspl"
"$BIN" --tspl-dump 164-10 ii50310198162 "$TSPL_OUT" || fail "tspl-dump завершился с ошибкой"
[ -s "$TSPL_OUT" ] || fail "out.tspl пуст или не создан"
grep -aq 'SIZE ' "$TSPL_OUT" || fail "в out.tspl нет SIZE"
grep -aq 'BITMAP ' "$TSPL_OUT" || fail "в out.tspl нет BITMAP"
grep -aq 'PRINT ' "$TSPL_OUT" || fail "в out.tspl нет PRINT"

echo "== 3. CLI: --pbm =="
PBM_OUT="$WORK_DIR/out.pbm"
"$BIN" --pbm 164-10 ii50310198162 "$PBM_OUT" || fail "pbm завершился с ошибкой"
[ -s "$PBM_OUT" ] || fail "out.pbm пуст или не создан"
[ "$(head -n 1 "$PBM_OUT")" = "P4" ] || fail "out.pbm не формата P4"

echo "== 4. CLI: --list-printers =="
"$BIN" --list-printers > "$WORK_DIR/printers.txt" || fail "list-printers завершился с ошибкой"
grep -q 'Stub Printer' "$WORK_DIR/printers.txt" || fail "в списке нет Stub Printer"

if ! command -v curl >/dev/null 2>&1; then
    echo "WARN: curl не найден — HTTP-часть smoke пропущена" >&2
    echo "smoke_tspl: CLI OK (HTTP skipped)"
    exit 0
fi

echo "== 5. Сервер и HTTP API =="
LOG="$WORK_DIR/server.log"
PRINTNUM_CONFIG_DIR="$CFG_DIR" PRINTNUM_STUB_SENT="$WORK_DIR/sent.bin" \
    "$BIN" --service > "$LOG" 2>&1 &
SERVER_PID=$!

BASE="http://127.0.0.1:5000"
READY=0
i=0
while [ "$i" -lt 50 ]; do
    if curl -s --max-time 1 -o /dev/null "$BASE/" 2>/dev/null; then
        READY=1
        break
    fi
    if ! kill -0 "$SERVER_PID" 2>/dev/null; then
        fail "сервер завершился до готовности"
    fi
    i=$((i + 1))
    sleep 0.2
done
[ "$READY" -eq 1 ] || fail "сервер не поднялся на 127.0.0.1:5000"

# GET /config: features tspl-raw, qrModulePx=3
CODE=$(curl -s --max-time 5 -o "$WORK_DIR/config.json" -w '%{http_code}' "$BASE/config")
[ "$CODE" = "200" ] || fail "GET /config: HTTP $CODE"
grep -q '"tspl-raw"' "$WORK_DIR/config.json" || fail "в features нет tspl-raw"
grep -q '"qrModulePx":3' "$WORK_DIR/config.json" || fail "qrModulePx по умолчанию не 3"

# POST /config: previewDir=<tmp>
POST_CFG=$(printf '{"previewDir":"%s"}' "$PREVIEW_DIR")
CODE=$(curl -s --max-time 5 -o "$WORK_DIR/post-config.json" -w '%{http_code}' \
    -X POST -H 'Content-Type: application/json' \
    --data "$POST_CFG" "$BASE/config")
[ "$CODE" = "200" ] || fail "POST /config: HTTP $CODE"
grep -qF "$PREVIEW_DIR" "$WORK_DIR/post-config.json" || fail "previewDir не сохранился в ответе /config"

# POST /print-number: 200 OK + .pbm в previewDir
CODE=$(curl -s --max-time 10 -o "$WORK_DIR/print-number.txt" -w '%{http_code}' \
    -X POST -H 'Content-Type: application/json' \
    --data '{"text":"164-10","qr":"ii50310198162"}' "$BASE/print-number")
[ "$CODE" = "200" ] || fail "POST /print-number: HTTP $CODE"
[ "$(tr -d '\r\n' < "$WORK_DIR/print-number.txt")" = "OK" ] || fail "POST /print-number: тело не OK"

PBM_COUNT=0
for f in "$PREVIEW_DIR"/*.pbm; do
    [ -f "$f" ] || continue
    PBM_COUNT=$((PBM_COUNT + 1))
    [ "$(head -n 1 "$f")" = "P4" ] || fail "preview $f не P4"
done
[ "$PBM_COUNT" -ge 1 ] || fail "в previewDir нет .pbm после /print-number"

# POST /print-barcode: 200 OK
CODE=$(curl -s --max-time 10 -o "$WORK_DIR/print-barcode.txt" -w '%{http_code}' \
    -X POST -H 'Content-Type: application/json' \
    --data '{"text":"ii50310198162"}' "$BASE/print-barcode")
[ "$CODE" = "200" ] || fail "POST /print-barcode: HTTP $CODE"
[ "$(tr -d '\r\n' < "$WORK_DIR/print-barcode.txt")" = "OK" ] || fail "POST /print-barcode: тело не OK"

PBM_COUNT=0
for f in "$PREVIEW_DIR"/*.pbm; do
    [ -f "$f" ] || continue
    PBM_COUNT=$((PBM_COUNT + 1))
    [ "$(head -n 1 "$f")" = "P4" ] || fail "preview $f не P4"
done
[ "$PBM_COUNT" -ge 2 ] || fail "в previewDir меньше 2 .pbm после /print-barcode"

# POST /print-number text=12345: 400
CODE=$(curl -s --max-time 5 -o "$WORK_DIR/bad.txt" -w '%{http_code}' \
    -X POST -H 'Content-Type: application/json' \
    --data '{"text":"12345"}' "$BASE/print-number")
[ "$CODE" = "400" ] || fail "POST /print-number 12345: ожидался 400, получен $CODE"

# POST /print-raw: тело = out.tspl -> 200 OK + label_*.bin в previewDir
CODE=$(curl -s --max-time 10 -o "$WORK_DIR/print-raw.txt" -w '%{http_code}' \
    -X POST -H 'Content-Type: application/octet-stream' \
    --data-binary @"$TSPL_OUT" "$BASE/print-raw")
[ "$CODE" = "200" ] || fail "POST /print-raw: HTTP $CODE"
[ "$(tr -d '\r\n' < "$WORK_DIR/print-raw.txt")" = "OK" ] || fail "POST /print-raw: тело не OK"

BIN_COUNT=0
BIN_PATH=""
for f in "$PREVIEW_DIR"/*.bin; do
    [ -f "$f" ] || continue
    BIN_COUNT=$((BIN_COUNT + 1))
    BIN_PATH="$f"
done
[ "$BIN_COUNT" -eq 1 ] || fail "в previewDir ожидался 1 .bin после /print-raw, найдено $BIN_COUNT"
cmp -s "$TSPL_OUT" "$BIN_PATH" || fail "label_*.bin не совпадает с телом /print-raw"

# POST /print-raw с пустым телом -> 400 empty
CODE=$(curl -s --max-time 5 -o "$WORK_DIR/print-raw-empty.txt" -w '%{http_code}' \
    -X POST -H 'Content-Type: application/octet-stream' \
    --data-binary '' "$BASE/print-raw")
[ "$CODE" = "400" ] || fail "POST /print-raw пустое тело: ожидался 400, получен $CODE"
[ "$(tr -d '\r\n' < "$WORK_DIR/print-raw-empty.txt")" = "empty" ] || fail "POST /print-raw пустое тело: ответ не empty"

# POST /print-raw без Content-Length -> 411 length required (без тихого усечения)
if command -v python3 >/dev/null 2>&1; then
    CODE=$(python3 - "$BASE" <<'PY'
import socket, sys, urllib.parse

u = urllib.parse.urlparse(sys.argv[1])
s = socket.create_connection((u.hostname, u.port), timeout=5)
s.sendall(
    b"POST /print-raw HTTP/1.1\r\nHost: 127.0.0.1\r\n"
    b"Content-Type: application/octet-stream\r\n\r\nABC"
)
data = b""
s.settimeout(2)
try:
    while True:
        chunk = s.recv(4096)
        if not chunk:
            break
        data += chunk
except Exception:
    pass
s.close()
first = data.split(b"\r\n", 1)[0].decode("latin1", "replace").split()
sys.stdout.write(first[1] if len(first) > 1 else "?")
PY
)
    [ "$CODE" = "411" ] || fail "POST /print-raw без Content-Length: ожидался 411, получен $CODE"
fi

# POST /print-raw с телом > 262144 -> 400 too large
head -c 262145 /dev/zero > "$WORK_DIR/too_big.bin"
CODE=$(curl -s --max-time 15 -o "$WORK_DIR/print-raw-big.txt" -w '%{http_code}' \
    -X POST -H 'Content-Type: application/octet-stream' -H 'Expect:' \
    --data-binary @"$WORK_DIR/too_big.bin" "$BASE/print-raw")
[ "$CODE" = "400" ] || fail "POST /print-raw > лимита: ожидался 400, получен $CODE"
[ "$(tr -d '\r\n' < "$WORK_DIR/print-raw-big.txt")" = "too large" ] || fail "POST /print-raw > лимита: ответ не too large"

# POST /print-raw при running=false -> 503 stopped, затем вернуть running=true
CODE=$(curl -s --max-time 5 -o "$WORK_DIR/stopped-cfg.json" -w '%{http_code}' \
    -X POST -H 'Content-Type: application/json' \
    --data '{"running":false}' "$BASE/config")
[ "$CODE" = "200" ] || fail "POST /config running=false: HTTP $CODE"
CODE=$(curl -s --max-time 10 -o "$WORK_DIR/print-raw-stopped.txt" -w '%{http_code}' \
    -X POST -H 'Content-Type: application/octet-stream' \
    --data-binary @"$TSPL_OUT" "$BASE/print-raw")
[ "$CODE" = "503" ] || fail "POST /print-raw при running=false: ожидался 503, получен $CODE"
[ "$(tr -d '\r\n' < "$WORK_DIR/print-raw-stopped.txt")" = "stopped" ] || fail "POST /print-raw при running=false: ответ не stopped"
CODE=$(curl -s --max-time 5 -o "$WORK_DIR/resumed-cfg.json" -w '%{http_code}' \
    -X POST -H 'Content-Type: application/json' \
    --data '{"running":true}' "$BASE/config")
[ "$CODE" = "200" ] || fail "POST /config running=true: HTTP $CODE"

# POST /print-raw без previewDir -> байты уходят в transport_send_raw (stub)
CODE=$(curl -s --max-time 5 -o "$WORK_DIR/raw-cfg.json" -w '%{http_code}' \
    -X POST -H 'Content-Type: application/json' \
    --data '{"previewDir":""}' "$BASE/config")
[ "$CODE" = "200" ] || fail "POST /config previewDir="": HTTP $CODE"
rm -f "$WORK_DIR/sent.bin"
CODE=$(curl -s --max-time 10 -o "$WORK_DIR/print-raw-sent.txt" -w '%{http_code}' \
    -X POST -H 'Content-Type: application/octet-stream' \
    --data-binary @"$TSPL_OUT" "$BASE/print-raw")
[ "$CODE" = "200" ] || fail "POST /print-raw через transport: HTTP $CODE"
[ "$(tr -d '\r\n' < "$WORK_DIR/print-raw-sent.txt")" = "OK" ] || fail "POST /print-raw через transport: тело не OK"
cmp -s "$TSPL_OUT" "$WORK_DIR/sent.bin" || fail "transport_send_raw получил не те байты"

# OPTIONS: 204
CODE=$(curl -s --max-time 5 -o /dev/null -w '%{http_code}' -X OPTIONS "$BASE/print-number")
[ "$CODE" = "204" ] || fail "OPTIONS: ожидался 204, получен $CODE"

# Остановить сервер и убедиться, что процесс завершён.
STOP_PID="$SERVER_PID"
kill "$STOP_PID" 2>/dev/null || true
wait "$STOP_PID" 2>/dev/null || true
if kill -0 "$STOP_PID" 2>/dev/null; then
    fail "сервер не остановился (pid $STOP_PID)"
fi
SERVER_PID=""

echo "smoke_tspl: OK"
