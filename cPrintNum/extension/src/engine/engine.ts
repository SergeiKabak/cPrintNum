/**
 * JS-загрузчик TSPL-движка (extension/public/printnum_engine.wasm).
 *
 * Модуль собран из того же C-кода, что и нативная служба
 * (src/qr.c + canvas.c + tspl.c + label.c + wasm/runtime.c), не имеет
 * импортов ОС/WASI и экспортирует C-API pn_alloc/pn_free/pn_label_build/
 * pn_barcode_build/pn_label_result_free. Структуры PnLabelParams и
 * PnLabelResult кладутся в линейную память по фиксированным смещениям
 * (их соответствие label.h проверяется _Static_assert в wasm/runtime.c).
 *
 * Файл не использует TS-специфику (enum/namespace и т.п.), поэтому его
 * можно импортировать в Node >= 22.18 напрямую (type stripping) в тестах
 * tests/wasm_*.mjs.
 */

// Как в остальных файлах расширения: chrome приходит из MV3-окружения,
// без @types/chrome (глобальное объявление).
declare const chrome: any;

/** Параметры раскладки этикетки (подмножество Config службы). */
export type LabelBuildParams = {
  paper: string;
  text: string;
  qr?: string | null;
  idNum?: boolean;
  endLine?: boolean;
  hybrid?: boolean;
  checker?: boolean;
  /** Размер клетки шахматки, мм (в службе хранится как checker_mm_x10). */
  checkerMm?: number;
  outline?: boolean;
  /** Толщина контура, мм (в службе хранится как outline_mm_x100). */
  outlineMm?: number;
  expand?: number;
  qrWithNumber?: boolean;
  qrModulePx?: number;
  /** Зазор между этикетками, мм (в службе хранится как label_gap_mm_x10). */
  labelGapMm?: number;
  tsplFont?: string;
};

export type LabelBuildResult = {
  tspl: Uint8Array;
  pbm: Uint8Array | null;
  width: number;
  height: number;
};

export type LabelBuildOptions = {
  /** Запросить PBM-превью (по умолчанию true). */
  pbm?: boolean;
};

type EngineExports = {
  memory: WebAssembly.Memory;
  pn_alloc(size: number): number;
  pn_free(ptr: number): void;
  pn_label_build(paramsPtr: number, wantPbm: number, resultPtr: number): number;
  pn_barcode_build(paramsPtr: number, wantPbm: number, resultPtr: number): number;
  pn_label_result_free(resultPtr: number): void;
  pn_version(): number;
};

/** Смещения полей PnLabelParams в линейной памяти wasm32 (см. label.h). */
const P_PARAMS_SIZE = 60;
const P_PAPER = 0;
const P_TEXT = 4;
const P_QR = 8;
const P_TSPL_FONT = 12;
const P_ID_NUM = 16;
const P_END_LINE = 20;
const P_HYBRID = 24;
const P_CHECKER = 28;
const P_CHECKER_MM_X10 = 32;
const P_OUTLINE = 36;
const P_OUTLINE_MM_X100 = 40;
const P_EXPAND = 44;
const P_QR_WITH_NUMBER = 48;
const P_QR_MODULE_PX = 52;
const P_LABEL_GAP_MM_X10 = 56;

/** Смещения полей PnLabelResult в линейной памяти wasm32 (см. label.h). */
const R_SIZE = 24;
const R_TSPL = 0;
const R_TSPL_LEN = 4;
const R_PBM = 8;
const R_PBM_LEN = 12;
const R_WIDTH = 16;
const R_HEIGHT = 20;

/** Дефолты соответствуют cfg_defaults() в src/main.c и config.json. */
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
} as const;

let engine: EngineExports | null = null;
let enginePromise: Promise<void> | null = null;

/** Загружает модуль из байтов (ArrayBuffer/Uint8Array). Импортов у модуля нет. */
export async function initEngineFromBytes(bytes: ArrayBuffer | Uint8Array): Promise<void> {
  const source = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  const result = await WebAssembly.instantiate(source, {});
  engine = result.instance.exports as unknown as EngineExports;
}

/** Загружает printnum_engine.wasm из пакета расширения. */
export async function initEngine(): Promise<void> {
  if (enginePromise) return enginePromise;
  const load = async (): Promise<void> => {
    const url = chrome.runtime.getURL("/printnum_engine.wasm");
    const res = await fetch(url);
    if (!res.ok) {
      throw new Error(`printnum_engine.wasm: HTTP ${res.status}`);
    }
    await initEngineFromBytes(new Uint8Array(await res.arrayBuffer()));
  };
  enginePromise = load().catch((err: unknown) => {
    enginePromise = null;
    throw err;
  });
  return enginePromise;
}

function requireEngine(): EngineExports {
  if (!engine) {
    throw new Error("engine: модуль не инициализирован (initEngine/initEngineFromBytes)");
  }
  return engine;
}

/** Текущий размер линейной памяти движка в страницах wasm (64 КиБ) — для теста утечек. */
export function engineMemoryPages(): number {
  return requireEngine().memory.buffer.byteLength / 65536;
}

function clampInt(value: number, min: number, max: number): number {
  const n = Number.isFinite(value) ? Math.round(value) : min;
  if (n < min) return min;
  if (n > max) return max;
  return n;
}

/** Миллиметры → фикс-точка (как в Config службы) с теми же клампами. */
function mmToFixed(
  value: number | undefined,
  scale: number,
  fallbackMm: number,
  min: number,
  max: number,
): number {
  // В службе json_long не читает отрицательные числа — остаётся дефолт.
  const mm = value === undefined || !Number.isFinite(value) || value < 0 ? fallbackMm : value;
  return clampInt(mm * scale, min, max);
}

function encodeCString(
  exp: EngineExports,
  value: string | null | undefined,
  scratch: number[],
): number {
  if (value === null || value === undefined) return 0;
  const bytes = new TextEncoder().encode(value);
  const ptr = exp.pn_alloc(bytes.length + 1);
  if (!ptr) throw new Error("engine: pn_alloc failed");
  const view = new Uint8Array(exp.memory.buffer, ptr, bytes.length + 1);
  view.set(bytes);
  view[bytes.length] = 0;
  scratch.push(ptr);
  return ptr;
}

function buildWith(
  kind: "label" | "barcode",
  params: LabelBuildParams,
  opts?: LabelBuildOptions,
): LabelBuildResult {
  const exp = requireEngine();
  const wantPbm = opts?.pbm !== false;
  const scratch: number[] = [];
  let paramsPtr = 0;
  let resultPtr = 0;
  try {
    const paperPtr = encodeCString(exp, params.paper ?? DEFAULTS.paper, scratch);
    const textPtr = encodeCString(exp, params.text ?? "", scratch);
    const qrPtr = encodeCString(exp, params.qr ?? null, scratch);
    const fontPtr = encodeCString(exp, params.tsplFont ?? DEFAULTS.tsplFont, scratch);

    resultPtr = exp.pn_alloc(R_SIZE);
    if (!resultPtr) throw new Error("engine: pn_alloc failed");
    const rvInit = new DataView(exp.memory.buffer);
    rvInit.setUint32(resultPtr + R_TSPL, 0, true);
    rvInit.setUint32(resultPtr + R_TSPL_LEN, 0, true);
    rvInit.setUint32(resultPtr + R_PBM, 0, true);
    rvInit.setUint32(resultPtr + R_PBM_LEN, 0, true);
    rvInit.setInt32(resultPtr + R_WIDTH, 0, true);
    rvInit.setInt32(resultPtr + R_HEIGHT, 0, true);

    paramsPtr = exp.pn_alloc(P_PARAMS_SIZE);
    if (!paramsPtr) throw new Error("engine: pn_alloc failed");

    const dv = new DataView(exp.memory.buffer);

    dv.setUint32(paramsPtr + P_PAPER, paperPtr, true);
    dv.setUint32(paramsPtr + P_TEXT, textPtr, true);
    dv.setUint32(paramsPtr + P_QR, qrPtr, true);
    dv.setUint32(paramsPtr + P_TSPL_FONT, fontPtr, true);
    dv.setInt32(paramsPtr + P_ID_NUM, params.idNum ? 1 : 0, true);
    dv.setInt32(paramsPtr + P_END_LINE, params.endLine ? 1 : 0, true);
    dv.setInt32(paramsPtr + P_HYBRID, params.hybrid ? 1 : 0, true);
    dv.setInt32(paramsPtr + P_CHECKER, (params.checker ?? DEFAULTS.checker) ? 1 : 0, true);
    dv.setInt32(
      paramsPtr + P_CHECKER_MM_X10,
      mmToFixed(params.checkerMm, 10, DEFAULTS.checkerMm, 1, 5000),
      true,
    );
    dv.setInt32(paramsPtr + P_OUTLINE, (params.outline ?? DEFAULTS.outline) ? 1 : 0, true);
    dv.setInt32(
      paramsPtr + P_OUTLINE_MM_X100,
      mmToFixed(params.outlineMm, 100, DEFAULTS.outlineMm, 0, 5000),
      true,
    );
    dv.setInt32(
      paramsPtr + P_EXPAND,
      clampInt(params.expand ?? DEFAULTS.expand, 1, 1000000000),
      true,
    );
    dv.setInt32(
      paramsPtr + P_QR_WITH_NUMBER,
      (params.qrWithNumber ?? DEFAULTS.qrWithNumber) ? 1 : 0,
      true,
    );
    dv.setInt32(
      paramsPtr + P_QR_MODULE_PX,
      clampInt(params.qrModulePx ?? DEFAULTS.qrModulePx, 0, 8),
      true,
    );
    dv.setInt32(
      paramsPtr + P_LABEL_GAP_MM_X10,
      mmToFixed(params.labelGapMm, 10, DEFAULTS.labelGapMm, 0, 5000),
      true,
    );

    const rc =
      kind === "barcode"
        ? exp.pn_barcode_build(paramsPtr, wantPbm ? 1 : 0, resultPtr)
        : exp.pn_label_build(paramsPtr, wantPbm ? 1 : 0, resultPtr);
    if (rc !== 0) {
      throw new Error(kind === "barcode" ? "pn_barcode_build failed" : "pn_label_build failed");
    }

    // Память могла вырасти внутри вызова — читаем результат через свежий view.
    const rv = new DataView(exp.memory.buffer);
    const tsplPtr = rv.getUint32(resultPtr + R_TSPL, true);
    const tsplLen = rv.getUint32(resultPtr + R_TSPL_LEN, true);
    const pbmPtr = rv.getUint32(resultPtr + R_PBM, true);
    const pbmLen = rv.getUint32(resultPtr + R_PBM_LEN, true);
    const width = rv.getInt32(resultPtr + R_WIDTH, true);
    const height = rv.getInt32(resultPtr + R_HEIGHT, true);

    // Копируем байты из wasm-памяти ДО освобождения результата.
    const tspl = new Uint8Array(tsplLen);
    if (tsplLen > 0) {
      if (!tsplPtr) throw new Error("engine: пустой указатель TSPL");
      tspl.set(new Uint8Array(exp.memory.buffer, tsplPtr, tsplLen));
    }
    let pbm: Uint8Array | null = null;
    if (wantPbm) {
      if (pbmLen > 0 && pbmPtr) {
        pbm = new Uint8Array(pbmLen);
        pbm.set(new Uint8Array(exp.memory.buffer, pbmPtr, pbmLen));
      } else {
        pbm = new Uint8Array(0);
        if (pbmLen > 0) throw new Error("engine: пустой указатель PBM");
      }
    }
    return { tspl, pbm, width, height };
  } finally {
    if (resultPtr) exp.pn_label_result_free(resultPtr);
    if (paramsPtr) exp.pn_free(paramsPtr);
    if (resultPtr) exp.pn_free(resultPtr);
    for (const ptr of scratch) exp.pn_free(ptr);
  }
}

/** Строит этикетку «номер + QR» (или только номер/QR) в TSPL и PBM. */
export function buildLabel(params: LabelBuildParams, opts?: LabelBuildOptions): LabelBuildResult {
  return buildWith("label", params, opts);
}

/** Строит комбинированную этикетку /print-barcode (2 QR + текст между). */
export function buildBarcode(params: LabelBuildParams, opts?: LabelBuildOptions): LabelBuildResult {
  return buildWith("barcode", params, opts);
}
