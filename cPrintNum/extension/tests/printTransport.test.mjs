/**
 * Тесты тонкого транспорта WASM-движка (`src/utils/printTransport.ts`).
 *
 * Модуль написан для браузера (`@/utils/api` → `import.meta.env`), поэтому
 * перед импортом он собирается esbuild'ом во временный файл. Запросы
 * подменяются через `globalThis.fetch` — сеть и служба не нужны.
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
let transport;

before(async () => {
  workDir = mkdtempSync(path.join(tmpdir(), "printnum-transport-"));
  const outfile = path.join(workDir, "printTransport.mjs");

  await build({
    entryPoints: [path.join(EXT_DIR, "src/utils/printTransport.ts")],
    bundle: true,
    format: "esm",
    platform: "neutral",
    define: { "import.meta.env": "{}" },
    alias: { "@": path.join(EXT_DIR, "src") },
    outfile,
  });

  transport = await import(outfile);
});

after(() => {
  rmSync(workDir, { recursive: true, force: true });
});

/** Подменяет fetch на время теста и возвращает журнал вызовов. */
function mockFetch(handler) {
  const calls = [];
  const original = globalThis.fetch;

  globalThis.fetch = async (url, init) => {
    calls.push({ url, init });
    return handler(url, init);
  };

  return {
    calls,
    restore: () => {
      globalThis.fetch = original;
    },
  };
}

/** Минимальный ответ fetch для тестов. */
function reply(status, body = "") {
  return {
    ok: status >= 200 && status < 300,
    status,
    text: async () => body,
  };
}

test("parsePbm: заголовок P4 и упакованные строки (1 = чёрный)", () => {
  const header = new TextEncoder().encode("P4\n9 2\n");
  const raster = Uint8Array.of(0b10000000, 0b01000000, 0b11111111, 0);
  const bytes = new Uint8Array(header.length + raster.length);
  bytes.set(header, 0);
  bytes.set(raster, header.length);

  const img = transport.parsePbm(bytes);
  assert.equal(img.width, 9);
  assert.equal(img.height, 2);
  // Ширина 9 → строка 2 байта: 9 бит в первых двух байтах каждой строки.
  assert.deepEqual(Array.from(img.data), [0b10000000, 0b01000000, 0b11111111, 0]);
});

test("parsePbm: пропускает комментарии в заголовке", () => {
  const text = "P4\n# превью\n8 1\n";
  const header = new TextEncoder().encode(text);
  const bytes = new Uint8Array(header.length + 1);
  bytes.set(header, 0);
  bytes[header.length] = 0xaa;

  const img = transport.parsePbm(bytes);
  assert.equal(img.width, 8);
  assert.equal(img.height, 1);
  assert.deepEqual(Array.from(img.data), [0xaa]);
});

test("parsePbm: ошибки на неверном формате и обрезанном растре", () => {
  assert.throws(() => transport.parsePbm(new TextEncoder().encode("P5\n8 1\n")), /P4/);
  assert.throws(() => transport.parsePbm(new TextEncoder().encode("P4\n8 x\n")), /заголовок/);
  // 2 строки по 8 пикселей = 2 байта растра, даём один.
  const truncated = new Uint8Array([...new TextEncoder().encode("P4\n8 2\n"), 0xff]);
  assert.throws(() => transport.parsePbm(truncated), /PBM обрезан/);
});

test("sendRawTspl: POST /print-raw с octet-stream и телом-байтами", async () => {
  const mock = mockFetch(() => reply(200));
  try {
    const bytes = Uint8Array.of(0x1b, 0x00, 0xff);
    const result = await transport.sendRawTspl(bytes);

    assert.deepEqual(result, { ok: true });
    assert.equal(mock.calls.length, 1);

    const [{ url, init }] = mock.calls;
    assert.equal(url, "http://127.0.0.1:5000/print-raw");
    assert.equal(init.method, "POST");
    assert.equal(init.headers["Content-Type"], "application/octet-stream");
    assert.equal(init.body, bytes);
    assert.ok(init.signal instanceof AbortSignal);
  } finally {
    mock.restore();
  }
});

test("sendRawTspl: текст ошибки службы попадает в error", async () => {
  const mock = mockFetch(() => reply(503, "stopped\n"));
  try {
    const result = await transport.sendRawTspl(Uint8Array.of(1));
    assert.equal(result.ok, false);
    assert.equal(result.error, "stopped");
    assert.equal(result.status, 503);
  } finally {
    mock.restore();
  }
});

test("sendRawTspl: недоступная служба и таймаут не бросают исключений", async () => {
  let mock = mockFetch(() => {
    throw new TypeError("fetch failed");
  });
  try {
    const result = await transport.sendRawTspl(Uint8Array.of(1));
    assert.equal(result.ok, false);
    assert.match(result.error, /не запущено/);
  } finally {
    mock.restore();
  }

  mock = mockFetch(() => {
    const err = new Error("aborted");
    err.name = "AbortError";
    throw err;
  });
  try {
    const result = await transport.sendRawTspl(Uint8Array.of(1));
    assert.equal(result.ok, false);
    assert.match(result.error, /не ответила/);
  } finally {
    mock.restore();
  }
});

test("downloadTsplFile/downloadPbmFile в Node не падают", () => {
  assert.equal(transport.downloadTsplFile(Uint8Array.of(1), "label.tspl"), false);
  assert.equal(transport.downloadPbmFile(Uint8Array.of(1), "label.pbm"), false);
});

test("validateCellText: те же правила, что у /print-number", () => {
  const okCases = [
    ["163-1", "163-1"],
    ["12", "12"],
    ["9999", "9999"],
    ["-88", "-88"],
    ["1-22", "1-22"],
    ["163 1", "1631"], // пробел допустим и вырезается, как в main.c
    [" 5 - 3 ", "5-3"],
  ];
  for (const [raw, clean] of okCases) {
    assert.deepEqual(transport.validateCellText(raw.trim()), { ok: true, clean });
  }

  const badCases = ["", "12345", "12345-1", "1-54321", "1-2-3", "abc", "-", "163a", "1--2"];
  for (const raw of badCases) {
    const res = transport.validateCellText(raw);
    assert.equal(res.ok, false, `ожидалась ошибка для «${raw}»`);
    assert.ok(res.error.length > 0);
  }
});

test("validateQrText: пусто → null, не-ASCII отклоняется", () => {
  assert.deepEqual(transport.validateQrText(""), { ok: true, qr: null });
  assert.deepEqual(transport.validateQrText("   "), { ok: true, qr: null });
  assert.deepEqual(transport.validateQrText(" ii19382868529 "), { ok: true, qr: "ii19382868529" });
  const bad = transport.validateQrText("привет");
  assert.equal(bad.ok, false);
  assert.match(bad.error, /ASCII/);
});
