#!/usr/bin/env node
/**
 * tests/wasm_load.mjs — T3: instantiate wasm + 50 вызовов buildLabel.
 *
 * Проверяет, что модуль поднимается в V8 без импортов, а malloc/free в
 * wasm/runtime.c переиспользуют память: число страниц линейной памяти после
 * прогрева не растёт, результаты детерминированы.
 *
 * Требования: Node >= 22.18 (импорт engine.ts через type stripping).
 */
import { spawnSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

import {
  initEngineFromBytes,
  buildLabel,
  engineMemoryPages,
} from "../extension/src/engine/engine.ts";

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const WASM_PATH = path.join(ROOT, "extension/public/printnum_engine.wasm");
const CALLS = 50;

const CASES = [
  { paper: "43*25", text: "163-1", qr: "ii50310198162" },
  { paper: "30*20", text: "1-22", qr: null },
  {
    paper: "58*40",
    text: "9999",
    qr: "ii503101981620123456789",
    qrModulePx: 2,
  },
  {
    paper: "43*25",
    text: "163-1",
    qr: "ii50310198162",
    idNum: true,
    hybrid: true,
  },
  { paper: "43*25", text: "-88", qr: "ii50310198162", qrModulePx: 4 },
];

function sameBytes(a, b) {
  if (a.length !== b.length) return false;
  for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
  return true;
}

async function main() {
  const build = spawnSync("sh", ["wasm/build_wasm.sh"], {
    cwd: ROOT,
    encoding: "utf8",
  });
  if (build.status !== 0) {
    process.stderr.write(build.stderr ?? "");
    throw new Error(`wasm build failed (exit ${build.status})`);
  }

  await initEngineFromBytes(new Uint8Array(fs.readFileSync(WASM_PATH)));
  const initialPages = engineMemoryPages();
  console.log(`wasm: ${path.relative(ROOT, WASM_PATH)}, initial pages: ${initialPages}`);

  // Прогрев: по одному вызову на каждый набор параметров (выделение/рост памяти).
  const baseline = new Map();
  for (let idx = 0; idx < CASES.length; idx++) {
    const res = buildLabel(CASES[idx], { pbm: true });
    if (res.tspl.length < 100) throw new Error(`warmup ${idx}: empty tspl`);
    if (!res.pbm || res.pbm.length < 100) throw new Error(`warmup ${idx}: empty pbm`);
    baseline.set(idx, {
      tspl: res.tspl.slice(),
      pbm: res.pbm.slice(),
      width: res.width,
      height: res.height,
    });
  }
  const warmPages = engineMemoryPages();

  const pages = [];
  let totalTspl = 0;
  let totalPbm = 0;

  for (let i = 0; i < CALLS; i++) {
    const idx = i % CASES.length;
    const res = buildLabel(CASES[idx], { pbm: true });
    if (res.tspl.length < 100) throw new Error(`call ${i}: empty tspl`);
    if (!res.pbm || res.pbm.length < 100) throw new Error(`call ${i}: empty pbm`);
    if (res.width <= 0 || res.height <= 0) throw new Error(`call ${i}: bad dims`);
    totalTspl += res.tspl.length;
    totalPbm += res.pbm.length;

    const prev = baseline.get(idx);
    if (
      !sameBytes(prev.tspl, res.tspl) ||
      !sameBytes(prev.pbm, res.pbm) ||
      prev.width !== res.width ||
      prev.height !== res.height
    ) {
      throw new Error(`call ${i}: non-deterministic result for case ${idx}`);
    }
    pages.push(engineMemoryPages());
  }

  const first = pages[0];
  const last = pages[pages.length - 1];
  const unique = [...new Set(pages)].sort((a, b) => a - b);

  console.log(
    `calls: ${CALLS} (+${CASES.length} warmup), pages: initial=${initialPages}, after warmup=${warmPages}, ` +
      `first=${first}, last=${last}, unique=[${unique.join(", ")}]`,
  );
  console.log(`bytes returned: tspl=${totalTspl}, pbm=${totalPbm}`);

  if (first !== warmPages || last !== warmPages) {
    throw new Error(
      `memory grew after warmup: warmup=${warmPages}, first=${first}, last=${last} pages`,
    );
  }
  if (unique.some((p) => p !== warmPages)) {
    throw new Error(`memory unstable across calls: [${unique.join(", ")}]`);
  }
  console.log("memory pages stabilized after warmup");
  console.log("wasm_load: OK");
}

await main();
