/**
 * Превью комбинированной этикетки `/print-barcode`:
 * QR слева + значение по центру + QR справа.
 *
 * Геометрия повторяет C-службу (`draw_qr_label_core`):
 * - QR кодирует всё значение (`ii19382868529`), ECC Medium, тихая зона 4 модуля;
 * - последние 4 символа печатаются жирным на новой строке;
 * - размеры модуля/шрифтов подбираются под размер этикетки.
 *
 * Результат — SVG-строка, которую можно показать в popup и напечатать
 * из браузера. Печать через PrintNum всё равно выполняет C-служба.
 */

import qrcode from "qrcode-generator";

export type TextMeasurer = (text: string, fontSizePx: number, bold: boolean) => number;

export type QrLabelOptions = {
  /** Ширина этикетки в мм (из `paper`, по умолчанию 43). */
  widthMm?: number;
  /** Высота этикетки в мм (из `paper`, по умолчанию 25). */
  heightMm?: number;
  /** DPI для расчёта пикселей (preview — 203, как у термопринтера). */
  dpi?: number;
  /** Точное измерение текста (canvas); без него — приблизительная оценка. */
  measureText?: TextMeasurer;
};

export type QrLabel = {
  svg: string;
  widthPx: number;
  heightPx: number;
  widthMm: number;
  heightMm: number;
};

const DEFAULT_WIDTH_MM = 43;
const DEFAULT_HEIGHT_MM = 25;
const DEFAULT_DPI = 203;

function mmToPx(mm: number, dpi: number): number {
  return Math.round((mm / 25.4) * dpi);
}

function escapeXml(value: string): string {
  return value
    .replace(/&/g, "&amp;")
    .replace(/</g, "&lt;")
    .replace(/>/g, "&gt;")
    .replace(/"/g, "&quot;")
    .replace(/'/g, "&apos;");
}

/** Приблизительная ширина текста Arial, если canvas недоступен. */
function approxTextWidth(text: string, size: number, bold: boolean): number {
  return text.length * size * (bold ? 0.62 : 0.58);
}

/** Canvas-измеритель для точной подгонки текста, как в GDI. */
export function createCanvasTextMeasurer(): TextMeasurer | undefined {
  if (typeof document === "undefined") return undefined;

  const canvas = document.createElement("canvas");
  const ctx = canvas.getContext("2d");
  if (!ctx) return undefined;

  return (text, size, bold) => {
    ctx.font = `${bold ? "700" : "400"} ${size}px Arial, Helvetica, sans-serif`;
    return ctx.measureText(text).width;
  };
}

// Таблицы из C-службы (printnum-win7.c): число сырых модулей данных
// и число ECC-кодовых слов для уровня Medium (индекс — версия - 1).
const NUM_RAW_DATA_MODULES = [
  208, 359, 567, 807, 1079, 1383, 1568, 1936, 2336, 2768, 3232, 3728, 4256, 4651, 5243, 5867, 6523,
  7211, 7931, 8683, 9252, 10068, 10916, 11796, 12708, 13652, 14628, 15371, 16411, 17483, 18587,
  19723, 20891, 22091, 23008, 24272, 25568, 26896, 28256, 29648,
];

const NUM_ECC_CODEWORDS_MEDIUM = [
  10, 16, 26, 36, 48, 64, 72, 88, 110, 130, 150, 176, 198, 216, 240, 280, 308, 338, 364, 416, 442,
  476, 504, 560, 588, 644, 700, 728, 784, 812, 868, 924, 980, 1036, 1064, 1120, 1204, 1260, 1316,
  1372,
];

/**
 * Максимальная версия, которую поддерживает C-служба (PNQR_MAX_VERSION).
 * Для ECC Medium в байтовом режиме это 213 байт (версия 10).
 */
const MAX_QR_VERSION = 10;

type QrMode = "Numeric" | "Alphanumeric" | "Byte";

const ALPHANUMERIC_CHARS = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";

/** Число кодовых слов данных версии `version` для ECC Medium. */
function qrDataCodewords(version: number): number {
  const rawModules = NUM_RAW_DATA_MODULES[version - 1];
  const eccCodewords = NUM_ECC_CODEWORDS_MEDIUM[version - 1];
  if (rawModules === undefined || eccCodewords === undefined) return 0;
  return Math.floor(rawModules / 8) - eccCodewords;
}

/** Число бит служебных полей/символов для режима и версии. */
function qrModeDataBits(version: number, mode: QrMode, chars: number): number {
  const countBits =
    mode === "Numeric"
      ? version <= 9
        ? 10
        : version <= 26
          ? 12
          : 14
      : mode === "Alphanumeric"
        ? version <= 9
          ? 9
          : version <= 26
            ? 11
            : 13
        : version <= 9
          ? 8
          : 16;
  let payloadBits: number;
  if (mode === "Numeric") {
    const rem = chars % 3;
    payloadBits = Math.floor(chars / 3) * 10 + (rem === 0 ? 0 : rem === 1 ? 4 : 7);
  } else if (mode === "Alphanumeric") {
    payloadBits = Math.floor(chars / 2) * 11 + (chars % 2) * 6;
  } else {
    payloadBits = chars * 8;
  }
  return 4 + countBits + payloadBits;
}

/** Максимальное число символов версии `version` в данном режиме (ECC Medium). */
export function qrCapacity(version: number, mode: QrMode): number {
  const dataBits = qrDataCodewords(version) * 8;
  if (dataBits <= 0) return 0;
  let n = 0;
  while (qrModeDataBits(version, mode, n + 1) <= dataBits) n++;
  return n;
}

/** Ёмкость версии в байтовом режиме (совместимость с прежним API). */
export function qrByteCapacity(version: number): number {
  return qrCapacity(version, "Byte");
}

/**
 * Режим кодирования по правилам C-службы (`encodeDataCodewords`):
 * только цифры → Numeric, иначе только алфавитно-цифровой набор QR →
 * Alphanumeric, иначе Byte.
 */
export function qrModeForText(text: string): QrMode {
  if (/^[0-9]+$/.test(text)) return "Numeric";
  for (let i = 0; i < text.length; i++) {
    if (!ALPHANUMERIC_CHARS.includes(text.charAt(i))) return "Byte";
  }
  return "Alphanumeric";
}

/**
 * Минимальная версия QR (1..MAX_QR_VERSION), вмещающая `length` символов
 * в данном режиме для ECC Medium. 0 — не помещается.
 */
export function qrMinVersion(length: number, mode: QrMode): number {
  for (let version = 1; version <= MAX_QR_VERSION; version++) {
    if (length <= qrCapacity(version, mode)) return version;
  }
  return 0;
}

/**
 * Строит SVG комбинированной этикетки.
 *
 * Бросает ошибку, если значение пустое или содержит не-ASCII символы:
 * C-служба (`draw_qr_label_core`) тоже принимает только ASCII 32..126.
 */
export function buildQrLabelSvg(input: string, options: QrLabelOptions = {}): QrLabel {
  const text = input.trim();
  if (!text) throw new Error("Пустая строка: нечего кодировать");

  for (const ch of text) {
    const code = ch.charCodeAt(0);
    if (code < 32 || code >= 127) {
      throw new Error(`Недопустимый символ '${ch}': QR-этикетка поддерживает только ASCII 32..126`);
    }
  }

  const widthMm = options.widthMm ?? DEFAULT_WIDTH_MM;
  const heightMm = options.heightMm ?? DEFAULT_HEIGHT_MM;
  const dpi = options.dpi ?? DEFAULT_DPI;
  const measure = options.measureText ?? approxTextWidth;

  // QR: ECC Medium, режим и версия — как в C-службе (PNQR_DEMO_ECC):
  // режим выбирается автоматически, версия — минимальная под этот режим.
  const mode = qrModeForText(text);
  const version = qrMinVersion(text.length, mode);
  if (version < 1) {
    throw new Error(
      `Слишком длинное значение для QR-этикетки: максимум ${qrCapacity(MAX_QR_VERSION, mode)} символов`,
    );
  }
  const qr = qrcode(version as Parameters<typeof qrcode>[0], "M");
  qr.addData(text, mode);
  qr.make();

  const count = qr.getModuleCount();
  const widthPx = mmToPx(widthMm, dpi);
  const heightPx = mmToPx(heightMm, dpi);

  // Константы C-службы: 0.5 мм поля, 0.125 мм зазор,
  // 4 мм обычный текст, 6 мм жирный суффикс.
  const marginX = Math.max(1, mmToPx(0.5, dpi));
  const gapBetween = Math.max(0, mmToPx(0.125, dpi));
  let prefixSize = Math.max(8, mmToPx(4, dpi));
  let suffixSize = Math.max(10, mmToPx(6, dpi));

  const qrModules = count + 8; // + тихая зона 4 модуля с каждой стороны
  const minTextW = Math.max(1, Math.round((widthPx * 88) / 344));
  const availW = widthPx - 2 * marginX - minTextW;
  const availH = heightPx - Math.max(1, Math.round((4 * dpi) / 203));

  const byW = Math.floor(availW / (2 * qrModules));
  const byH = Math.floor(availH / qrModules);
  let modulePx = Math.min(byW, byH);
  if (modulePx < 1) modulePx = 1;

  const qrSide = qrModules * modulePx;
  const leftX = marginX;
  const rightX = widthPx - marginX - qrSide;
  const qrY = Math.floor((heightPx - qrSide) / 2);

  // Всё, кроме последних 4 символов — обычным; последние 4 — жирным.
  const split = text.length > 4 ? text.length - 4 : 0;
  const prefix = text.slice(0, split);
  const suffix = text.slice(split);

  const quietPx = 4 * modulePx;
  const textGap = 2 * modulePx + gapBetween;
  const centerLeft = leftX + quietPx + count * modulePx + textGap;
  const centerRight = rightX + quietPx - textGap;
  const centerW = Math.max(1, centerRight - centerLeft);
  const cx = (centerLeft + centerRight) / 2;

  // Авто-сжатие текста под центральную область (как в C-службе).
  while (prefix && prefixSize > 8 && measure(prefix, prefixSize, false) > centerW) {
    prefixSize--;
  }
  while (suffixSize > 10 && measure(suffix, suffixSize, true) > centerW) {
    suffixSize--;
  }

  const lineGap = Math.max(1, Math.round((2 * dpi) / 203));
  const prefixHeight = Math.round(prefixSize * 1.15);
  const suffixHeight = Math.round(suffixSize * 1.15);
  const totalH = prefixHeight + lineGap + suffixHeight;
  const y0 = Math.floor((heightPx - totalH) / 2);

  const parts: string[] = [];
  parts.push(
    `<svg xmlns="http://www.w3.org/2000/svg" width="${widthMm}mm" height="${heightMm}mm" ` +
      `viewBox="0 0 ${widthPx} ${heightPx}" shape-rendering="crispEdges">`,
  );
  parts.push(`<rect width="${widthPx}" height="${heightPx}" fill="#ffffff"/>`);

  // Два одинаковых QR: слева и справа.
  for (const qrX of [leftX, rightX]) {
    parts.push(`<rect x="${qrX}" y="${qrY}" width="${qrSide}" height="${qrSide}" fill="#ffffff"/>`);

    const rects: string[] = [];
    for (let row = 0; row < count; row++) {
      for (let col = 0; col < count; col++) {
        if (!qr.isDark(row, col)) continue;
        const x = qrX + (col + 4) * modulePx;
        const y = qrY + (row + 4) * modulePx;
        rects.push(`<rect x="${x}" y="${y}" width="${modulePx}" height="${modulePx}"/>`);
      }
    }
    parts.push(`<g fill="#000000">${rects.join("")}</g>`);
  }

  // Текст: верхняя строка — обычная, нижняя (последние 4) — жирная.
  const textAttrs =
    `text-anchor="middle" font-family="Arial, Helvetica, sans-serif" fill="#000000" ` +
    `dominant-baseline="text-before-edge"`;

  if (prefix) {
    parts.push(
      `<text x="${cx}" y="${y0}" font-size="${prefixSize}" font-weight="400" ${textAttrs}>` +
        `${escapeXml(prefix)}</text>`,
    );
  }

  parts.push(
    `<text x="${cx}" y="${y0 + prefixHeight + lineGap}" font-size="${suffixSize}" ` +
      `font-weight="700" ${textAttrs}>${escapeXml(suffix)}</text>`,
  );

  parts.push("</svg>");

  return {
    svg: parts.join(""),
    widthPx,
    heightPx,
    widthMm,
    heightMm,
  };
}

/** `"43*25"` → `{ widthMm: 43, heightMm: 25 }`. */
export function parsePaperSize(paper: string | undefined): {
  widthMm: number;
  heightMm: number;
} {
  const m = /^\s*(\d+)\s*\*\s*(\d+)\s*$/.exec(paper ?? "");
  if (!m) return { widthMm: DEFAULT_WIDTH_MM, heightMm: DEFAULT_HEIGHT_MM };

  return {
    widthMm: Number(m[1]),
    heightMm: Number(m[2]),
  };
}
