#!/usr/bin/env node
/**
 * tests/wasm_parity.mjs — побитовая сверка WASM ↔ native (T2).
 *
 * Собирает:
 *   1) wasm-движок: sh wasm/build_wasm.sh → extension/public/printnum_engine.wasm;
 *   2) нативный stub: gcc ... src/main.c ... tests/test_transport_stub.c → /tmp/pn-native-stub;
 *   3) нативный дамп barcode-этикетки (в CLI main.c нет --barcode-dump):
 *      wasm/native_barcode_dump.c → /tmp/pn-native-barcode.
 *
 * Для каждого кейса пишет config.json в PRINTNUM_CONFIG_DIR, гоняет native
 * `--tspl-dump`/`--pbm` (или native_barcode_dump для buildBarcode) и
 * buildLabel()/buildBarcode() из extension/src/engine/engine.ts, сравнивает
 * TSPL и PBM побайтово. Exit 1 при любом расхождении.
 *
 * Требования: Node >= 22.18 (импорт engine.ts через type stripping; TS в
 * engine.ts только стираемый), gcc, clang+wasm-ld.
 *
 * Известный пробел (согласовано): pn_label_build/CLI не валидируют формат
 * ячейки/QR — валидация живёт в HTTP-обработчиках main.c. Поэтому для
 * ''/'12345'/пустого qr harness проверяет паритет native↔WASM (native CLI
 * принимает → байты должны совпасть), а для плохой бумаги — ошибку с обеих
 * сторон.
 */
import { spawnSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

import {
  initEngineFromBytes,
  buildLabel,
  buildBarcode,
} from "../extension/src/engine/engine.ts";

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const WASM_PATH = path.join(ROOT, "extension/public/printnum_engine.wasm");
const NATIVE_BIN = "/tmp/pn-native-stub";
const BARCODE_BIN = "/tmp/pn-native-barcode";

const DEFAULTS = {
  paper: "43*25",
  checker: true,
  checkerMm: 1.0,
  outline: true,
  outlineMm: 0.05,
  expand: 500,
  qrWithNumber: true,
  qrModulePx: 3,
  labelGapMm: 3.0,
  tsplFont: "raster",
};

function clampInt(value, min, max) {
  const n = Number.isFinite(value) ? Math.round(value) : min;
  return n < min ? min : n > max ? max : n;
}

function mmToFixed(value, scale, fallbackMm, min, max) {
  const mm =
    value === undefined || !Number.isFinite(value) || value < 0 ? fallbackMm : value;
  return clampInt(mm * scale, min, max);
}

/** Config.json для native из тех же параметров и фикс-точки, что engine.ts. */
function nativeConfig(params) {
  const p = { ...DEFAULTS, ...params };
  return {
    paper: p.paper,
    idNum: !!p.idNum,
    endLine: !!p.endLine,
    hybrid: !!p.hybrid,
    checker: !!p.checker,
    checkerMm: mmToFixed(p.checkerMm, 10, DEFAULTS.checkerMm, 1, 5000),
    outline: !!p.outline,
    outlineMm: mmToFixed(p.outlineMm, 100, DEFAULTS.outlineMm, 0, 5000),
    expand: clampInt(p.expand ?? DEFAULTS.expand, 1, 1000000000),
    qrWithNumber: !!p.qrWithNumber,
    qrModulePx: clampInt(p.qrModulePx ?? DEFAULTS.qrModulePx, 0, 8),
    labelGapMm: mmToFixed(p.labelGapMm, 10, DEFAULTS.labelGapMm, 0, 5000),
    tsplFont: p.tsplFont ?? DEFAULTS.tsplFont,
  };
}

function mustRun(cmd, args, label) {
  const res = spawnSync(cmd, args, { cwd: ROOT, encoding: "utf8" });
  if (res.error) throw new Error(`${label}: ${res.error.message}`);
  if (res.status !== 0) {
    process.stderr.write(res.stdout ?? "");
    process.stderr.write(res.stderr ?? "");
    throw new Error(`${label}: exit ${res.status}`);
  }
  return res;
}

/** Разбор секций wasm: количество импортов и имена экспортов (без зависимостей). */
function inspectWasm(bytes) {
  let i = 8;
  const exportsList = [];
  let imports = 0;
  const uleb = () => {
    let v = 0;
    let shift = 0;
    for (;;) {
      const b = bytes[i++];
      v |= (b & 0x7f) << shift;
      if ((b & 0x80) === 0) return v;
      shift += 7;
    }
  };
  while (i < bytes.length) {
    const id = bytes[i++];
    const size = uleb();
    const end = i + size;
    if (id === 2) {
      imports += uleb(); // vec(import)
    } else if (id === 7) {
      const n = uleb();
      for (let k = 0; k < n; k++) {
        const len = uleb();
        const name = Buffer.from(bytes.subarray(i, i + len)).toString("utf8");
        i += len;
        i += 1; // kind
        uleb(); // index
        exportsList.push(name);
      }
    }
    i = end;
  }
  return { imports, exports: exportsList };
}

function buildCases() {
  const valid = [];
  const invalid = [];
  const add = (kind, params) => valid.push({ mode: "valid", kind, params });

  const CELLS = ["163-1", "1", "12", "9999", "5-3", "1-22", "-88"];
  const PAPERS = ["43*25", "30*20", "58*40", "100*150"];
  const QR_SHORT = "ii50310198162";
  const QR_LONG = "ii503101981620123456789";

  // 1. Ячейки × бумаги × QR есть/нет (56).
  for (const cell of CELLS) {
    for (const paper of PAPERS) {
      for (const qr of [null, QR_SHORT]) add("label", { paper, text: cell, qr });
    }
  }

  // 2. qrModulePx 0/2/3/4 × бумаги × длина QR (32).
  for (const qrModulePx of [0, 2, 3, 4]) {
    for (const paper of PAPERS) {
      for (const qr of [QR_SHORT, QR_LONG]) {
        add("label", { paper, text: "163-1", qr, qrModulePx });
      }
    }
  }

  // 3. tsplFont raster/7 × ячейки × бумаги × QR (24).
  for (const tsplFont of ["raster", "7"]) {
    for (const cell of ["163-1", "9999", "-88"]) {
      for (const paper of ["43*25", "30*20"]) {
        for (const qr of [null, QR_SHORT]) {
          add("label", { paper, text: cell, qr, tsplFont });
        }
      }
    }
  }

  // 4. idNum/endLine/hybrid/expand (36).
  const FLAG_SETS = [
    { idNum: true },
    { endLine: true },
    { hybrid: true },
    { hybrid: true, expand: 0 },
    { hybrid: true, expand: 500 },
    { idNum: true, endLine: true, hybrid: true, expand: 0 },
  ];
  for (const flags of FLAG_SETS) {
    for (const cell of ["163-1", "9999", "-88"]) {
      for (const qr of [null, QR_SHORT]) {
        add("label", { paper: "43*25", text: cell, qr, ...flags });
      }
    }
  }

  // 5. checker/outline и их размеры (30).
  const STYLE_SETS = [
    { checker: false },
    { outline: false },
    { checker: false, outline: false },
    { checker: true, checkerMm: 0.5, outline: true, outlineMm: 0.1 },
    { checker: true, checkerMm: 2.0, outline: true, outlineMm: 0.0 },
  ];
  for (const style of STYLE_SETS) {
    for (const cell of ["163-1", "1", "-88"]) {
      for (const qr of [null, QR_SHORT]) {
        add("label", { paper: "43*25", text: cell, qr, ...style });
      }
    }
  }

  // 6. labelGapMm (3).
  for (const labelGapMm of [0, 2.5, 5.0]) {
    add("label", { paper: "43*25", text: "163-1", qr: QR_SHORT, labelGapMm });
  }

  // 7. qrWithNumber=false (без qr: CLI форсирует qr_with_number=1 при непустом QR) (2).
  add("label", { paper: "43*25", text: "163-1", qrWithNumber: false });
  add("label", { paper: "58*40", text: "-88", qr: null, qrWithNumber: false, idNum: true });

  // 8. buildBarcode: тексты × бумаги + qrModulePx (32).
  const BC_TEXTS = ["ii50310198162", "12345", "163-1", QR_LONG];
  for (const text of BC_TEXTS) {
    for (const paper of PAPERS) add("barcode", { paper, text });
  }
  for (const qrModulePx of [0, 2, 3, 4]) {
    for (const paper of ["43*25", "100*150"]) {
      for (const text of ["ii50310198162", QR_LONG]) {
        add("barcode", { paper, text, qrModulePx });
      }
    }
  }

  // Некорректный ввод.
  invalid.push(
    {
      mode: "bothError",
      kind: "label",
      params: { paper: "999*999", text: "163-1" },
      note: "bad paper 999*999",
    },
    {
      mode: "bothError",
      kind: "label",
      params: { paper: "abc", text: "163-1" },
      note: "bad paper abc",
    },
    {
      mode: "bothError",
      kind: "label",
      params: { paper: "0*0", text: "163-1" },
      note: "bad paper 0*0",
    },
    {
      mode: "bothError",
      kind: "barcode",
      params: { paper: "43*25", text: "" },
      note: "barcode empty text",
    },
    {
      mode: "parity",
      kind: "label",
      params: { paper: "43*25", text: "" },
      note: "empty text (native CLI accepts)",
    },
    {
      mode: "parity",
      kind: "label",
      params: { paper: "43*25", text: "12345" },
      note: "12345 (native CLI accepts)",
    },
    {
      mode: "parity",
      kind: "label",
      params: { paper: "43*25", text: "163-1", qr: "" },
      note: "empty qr (native CLI accepts as no QR)",
    },
    {
      mode: "parity",
      kind: "barcode",
      params: { paper: "43*25", text: "12345" },
      note: "barcode 12345 (native CLI accepts)",
    },
  );

  return { valid, invalid };
}

function bytesToBuffer(u8) {
  return Buffer.from(u8.buffer, u8.byteOffset, u8.byteLength);
}

function compareBytes(actual, expected) {
  if (actual.length !== expected.length) {
    return `length ${actual.length} vs ${expected.length}`;
  }
  if (Buffer.compare(actual, expected) === 0) return null;
  let i = 0;
  while (i < actual.length && actual[i] === expected[i]) i++;
  return `first diff at byte ${i}: ${actual[i]} vs ${expected[i]}`;
}

async function main() {
  console.log("== build wasm ==");
  mustRun("sh", ["wasm/build_wasm.sh"], "wasm build");

  console.log("== build native stub ==");
  mustRun(
    "gcc",
    [
      "-O2",
      "-Wall",
      "-Wextra",
      "-Isrc",
      "src/main.c",
      "src/qr.c",
      "src/canvas.c",
      "src/tspl.c",
      "src/label.c",
      "tests/test_transport_stub.c",
      "-o",
      NATIVE_BIN,
    ],
    "native stub build",
  );

  console.log("== build native barcode dump ==");
  mustRun(
    "gcc",
    [
      "-O2",
      "-Wall",
      "-Wextra",
      "-Isrc",
      "wasm/native_barcode_dump.c",
      "src/qr.c",
      "src/canvas.c",
      "src/tspl.c",
      "src/label.c",
      "-o",
      BARCODE_BIN,
    ],
    "native barcode dump build",
  );

  const wasmBytes = fs.readFileSync(WASM_PATH);
  const info = inspectWasm(wasmBytes);
  await initEngineFromBytes(new Uint8Array(wasmBytes));
  const required = [
    "memory",
    "pn_alloc",
    "pn_free",
    "pn_label_build",
    "pn_barcode_build",
    "pn_label_result_free",
    "pn_version",
  ];
  const missing = required.filter((name) => !info.exports.includes(name));
  console.log(
    `wasm: ${path.relative(ROOT, WASM_PATH)} (${wasmBytes.length} bytes, imports: ${info.imports})`,
  );
  console.log(`exports: ${info.exports.join(", ")}`);
  if (info.imports !== 0) {
    throw new Error(`wasm has ${info.imports} imports (expected 0)`);
  }
  if (missing.length > 0) {
    throw new Error(`wasm missing exports: ${missing.join(", ")}`);
  }

  const { valid, invalid } = buildCases();
  const cases = [...valid, ...invalid];

  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "pn-parity-"));
  const cfgDir = path.join(tmpDir, "cfg");
  fs.mkdirSync(cfgDir, { recursive: true });
  const outTspl = path.join(tmpDir, "native.tspl");
  const outPbm = path.join(tmpDir, "native.pbm");
  const env = { ...process.env, PRINTNUM_CONFIG_DIR: cfgDir };

  const failures = [];
  let parityAccepted = 0;
  let parityRejected = 0;
  let bothErrorOk = 0;
  let caseIndex = 0;

  for (const c of cases) {
    caseIndex++;
    const params = c.params;
    const cfg = nativeConfig(params);
    fs.writeFileSync(path.join(cfgDir, "config.json"), JSON.stringify(cfg));
    fs.rmSync(outTspl, { force: true });
    fs.rmSync(outPbm, { force: true });

    let nativeOk = false;
    let nativeDims = null;
    let nativeErr = "";
    if (c.kind === "label") {
      const text = params.text ?? "";
      const qrArg =
        params.qr === undefined || params.qr === null ? "-" : params.qr;
      const r1 = spawnSync(NATIVE_BIN, ["--tspl-dump", text, qrArg, outTspl], {
        encoding: "utf8",
        env,
      });
      nativeOk = r1.status === 0;
      if (nativeOk) {
        const m = /canvas: (\d+)x(\d+) px/.exec(r1.stdout ?? "");
        if (m) nativeDims = { width: Number(m[1]), height: Number(m[2]) };
        const r2 = spawnSync(NATIVE_BIN, ["--pbm", text, qrArg, outPbm], {
          encoding: "utf8",
          env,
        });
        if (r2.status !== 0) {
          nativeOk = false;
          nativeErr = `pbm rc=${r2.status}: ${(r2.stderr ?? "").trim()}`;
        }
      } else {
        nativeErr = `rc=${r1.status}: ${(r1.stderr ?? r1.stdout ?? "").trim()}`;
      }
    } else {
      const r = spawnSync(
        BARCODE_BIN,
        [
          cfg.paper,
          params.text ?? "",
          String(cfg.qrModulePx),
          String(cfg.labelGapMm),
          outTspl,
          outPbm,
        ],
        { encoding: "utf8", env },
      );
      nativeOk = r.status === 0;
      if (!nativeOk) {
        nativeErr = `rc=${r.status}: ${(r.stderr ?? r.stdout ?? "").trim()}`;
      }
    }

    let wasmResult = null;
    let wasmErr = null;
    try {
      wasmResult =
        c.kind === "label"
          ? buildLabel(params, { pbm: true })
          : buildBarcode(params, { pbm: true });
    } catch (err) {
      wasmErr = err instanceof Error ? err.message : String(err);
    }

    let reason = null;
    const label = `${c.kind} ${JSON.stringify(params)}${c.note ? ` [${c.note}]` : ""}`;
    if (c.mode === "bothError") {
      if (nativeOk) reason = `native succeeded, expected error`;
      else if (!wasmErr) reason = `wasm succeeded, expected error`;
      else bothErrorOk++;
    } else if (c.mode === "parity") {
      if (!nativeOk) {
        if (wasmErr) parityRejected++;
        else reason = `native failed (${nativeErr}), wasm succeeded`;
      } else if (wasmErr) {
        reason = `native succeeded, wasm failed: ${wasmErr}`;
      } else {
        parityAccepted++;
      }
    } else {
      // valid: native обязан успешно собрать, wasm — совпасть байтами.
      if (!nativeOk) {
        reason = `native failed: ${nativeErr}`;
      } else if (wasmErr) {
        reason = `wasm failed: ${wasmErr}`;
      }
    }

    if (!reason && nativeOk && wasmResult) {
      const nativeTspl = fs.readFileSync(outTspl);
      const nativePbm = fs.readFileSync(outPbm);
      const tsplDiff = compareBytes(bytesToBuffer(wasmResult.tspl), nativeTspl);
      const pbmDiff = wasmResult.pbm
        ? compareBytes(bytesToBuffer(wasmResult.pbm), nativePbm)
        : "wasm pbm is null";
      if (tsplDiff) reason = `TSPL mismatch: ${tsplDiff}`;
      else if (pbmDiff) reason = `PBM mismatch: ${pbmDiff}`;
      else if (
        c.kind === "label" &&
        nativeDims &&
        (wasmResult.width !== nativeDims.width ||
          wasmResult.height !== nativeDims.height)
      ) {
        reason = `dims mismatch: ${wasmResult.width}x${wasmResult.height} vs ${nativeDims.width}x${nativeDims.height}`;
      }
    }

    if (reason) {
      failures.push({ index: caseIndex, label, reason });
      console.error(`FAIL #${caseIndex} ${label}: ${reason}`);
    }
  }

  const summary =
    `cases: ${cases.length} (valid: ${valid.length}, invalid: ${invalid.length}; ` +
    `bothError: ${bothErrorOk}, parity accepted: ${parityAccepted}, parity rejected: ${parityRejected}), ` +
    `mismatches: ${failures.length}`;
  console.log(summary);
  console.log(
    "known gap: cell/QR format validation lives in main.c HTTP handlers, not in pn_label_build/CLI; " +
      "invalid cases verify native↔wasm parity (bad paper errors on both sides).",
  );

  if (failures.length > 0) {
    console.error(`artifacts kept in ${tmpDir}`);
    process.exit(1);
  }
  fs.rmSync(tmpDir, { recursive: true, force: true });
  console.log("wasm_parity: OK");
}

await main();
