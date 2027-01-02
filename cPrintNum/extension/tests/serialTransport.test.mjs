/**
 * Тесты транспорта BT SPP / COM: Web Serial (`serialTransport.ts`).
 * Реальные порты не нужны — `navigator.serial` подменяется моками.
 */

import assert from "node:assert/strict";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import path from "node:path";
import { after, before, test } from "node:test";
import { fileURLToPath } from "node:url";

import { build } from "esbuild";

const EXT_DIR = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");

let workDir;
let serial;

async function bundle(entry) {
  const outfile = path.join(workDir, `${path.basename(entry, ".ts")}.mjs`);
  await build({
    entryPoints: [path.join(EXT_DIR, entry)],
    bundle: true,
    format: "esm",
    platform: "neutral",
    define: { "import.meta.env": "{}" },
    alias: { "@": path.join(EXT_DIR, "src") },
    outfile,
  });
  return import(outfile);
}

function setNavigator(value) {
  Object.defineProperty(globalThis, "navigator", { value, configurable: true, writable: true });
}

before(async () => {
  workDir = mkdtempSync(path.join(tmpdir(), "printnum-transports-"));
  serial = await bundle("src/utils/serialTransport.ts");
});

after(() => {
  rmSync(workDir, { recursive: true, force: true });
});

// ---------------------------------------------------------------- Web Serial

function makeSerialPort({ failOpen = false, failWriteAt = -1 } = {}) {
  const log = { opened: null, writes: [], closed: 0, writerClosed: 0 };
  let writeCount = 0;
  const port = {
    async open(opts) {
      if (failOpen) throw Object.assign(new Error("open failed"), { name: "NetworkError" });
      log.opened = opts;
    },
    async close() {
      log.closed++;
    },
    get writable() {
      return {
        getWriter() {
          return {
            async write(chunk) {
              if (writeCount++ === failWriteAt) {
                throw Object.assign(new Error("write failed"), { name: "NetworkError" });
              }
              log.writes.push(Array.from(chunk));
            },
            async close() {
              log.writerClosed++;
            },
          };
        },
      };
    },
  };
  return { port, log };
}

test("serial: isSerialSupported зависит от navigator.serial", () => {
  setNavigator({});
  assert.equal(serial.isSerialSupported(), false);
  setNavigator({ serial: { requestPort: async () => {}, getPorts: async () => [] } });
  assert.equal(serial.isSerialSupported(), true);
});

test("serial: writeToSerialPort открывает порт 115200 8N1 и пишет чанками", async () => {
  const { port, log } = makeSerialPort();
  const bytes = Uint8Array.from({ length: 10 }, (_, i) => i + 1);
  const progress = [];
  const res = await serial.writeToSerialPort(port, bytes, {
    chunkSize: 4,
    onProgress: (p) => progress.push(p),
  });

  assert.deepEqual(res, { ok: true });
  assert.equal(log.opened.baudRate, 115200);
  assert.equal(log.opened.dataBits, 8);
  assert.equal(log.opened.stopBits, 1);
  assert.equal(log.opened.parity, "none");
  assert.deepEqual(log.writes, [
    [1, 2, 3, 4],
    [5, 6, 7, 8],
    [9, 10],
  ]);
  assert.deepEqual(progress, [
    { sent: 4, total: 10 },
    { sent: 8, total: 10 },
    { sent: 10, total: 10 },
    { sent: 10, total: 10 },
  ]);
  assert.equal(log.writerClosed, 1);
  assert.equal(log.closed, 1);
});

test("serial: ошибка открытия/записи возвращает ok:false и закрывает порт", async () => {
  const bad = makeSerialPort({ failOpen: true });
  let res = await serial.writeToSerialPort(bad.port, Uint8Array.of(1, 2, 3));
  assert.equal(res.ok, false);
  assert.match(res.error, /недоступен/);
  assert.equal(bad.log.closed, 0, "порт не открывался — закрывать нечего");

  const failing = makeSerialPort({ failWriteAt: 1 });
  res = await serial.writeToSerialPort(failing.port, Uint8Array.of(1, 2, 3), { chunkSize: 1 });
  assert.equal(res.ok, false);
  assert.equal(failing.log.closed, 1);
});

test("serial: printOverSerial вызывает requestPort и требует жест/выбор порта", async () => {
  let requested = 0;
  const { port, log } = makeSerialPort();
  setNavigator({
    serial: {
      async requestPort() {
        requested++;
        return port;
      },
      async getPorts() {
        return [port];
      },
    },
  });

  const res = await serial.printOverSerial(Uint8Array.of(9, 8, 7), { chunkSize: 2 });
  assert.deepEqual(res, { ok: true });
  assert.equal(requested, 1);
  assert.deepEqual(log.writes, [[9, 8], [7]]);

  // Отмена диалога выбора порта
  setNavigator({
    serial: {
      async requestPort() {
        throw Object.assign(new Error("cancelled"), { name: "NotFoundError" });
      },
      async getPorts() {
        return [];
      },
    },
  });
  const cancelled = await serial.printOverSerial(Uint8Array.of(1));
  assert.equal(cancelled.ok, false);
  assert.match(cancelled.error, /не выбран/);

  // Нет Web Serial
  setNavigator({});
  const unsupported = await serial.printOverSerial(Uint8Array.of(1));
  assert.equal(unsupported.ok, false);
  assert.match(unsupported.error, /Web Serial недоступен/);
});
