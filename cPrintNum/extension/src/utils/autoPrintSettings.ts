/**
 * Настройки автопечати и ключи `chrome.storage.local`.
 *
 * Модуль чистый: используется в popup, content script и background.
 */

import { DEFAULT_RECEIVE_EXTRACTION } from "@/utils/ozonPlacements";

export const AUTO_PRINT_KEY = "autoPrint";
export const LAST_AUTO_PRINT_KEY = "lastAutoPrint";
export const LAST_AUTO_PRINT_EVENT_KEY = "lastAutoPrintEvent";
/** Последние напечатанные ячейки (для окна дублей dedupeMs). */
export const RECENT_AUTO_PRINTS_KEY = "recentAutoPrints";

/** Возможность backend'а, которую проверяем перед печатью полок. */
export const SHELF_FEATURE = "shelf-dash";

export type AutoPrintMode = "off" | "dom" | "xhr" | "both";

export type AutoPrintSettings = {
  /** off — выключено, dom — как раньше, xhr — перехват, both — отладка. */
  mode: AutoPrintMode;
  /** Печатать полки (`-88`). */
  shelf: boolean;
  /** Печатать `TransferPackingArticle` (переупаковка). */
  packing: boolean;
  /** Печатать по `Resolver/GetResolveEntity` (срабатывает на скан). */
  resolve: boolean;
  /** Не печатать ту же ячейку повторно в пределах окна, мс (0 — выключить). */
  dedupeMs: number;
  /** Защита DOM+XHR от двойной печати в режиме `both`, мс. */
  overlapGuardMs: number;
  /** URL-подстрока запроса приёмки по скану (ReceiveByScanV2). */
  receiveUrl: string;
  /** JSON-путь к номеру ячейки в ответе приёмки. */
  receiveAddressPath: string;
  /** JSON-путь к ШК/QR в ответе приёмки. */
  receiveQrPath: string;
};

/**
 * Безопасный дефолт: `dom`, чтобы обновление расширения не меняло
 * поведение существующих пользователей. Новым установкам background
 * выставляет `xhr` через `chrome.runtime.onInstalled`.
 */
export const DEFAULT_AUTO_PRINT: AutoPrintSettings = {
  mode: "dom",
  shelf: true,
  packing: true,
  resolve: true,
  dedupeMs: 5000,
  overlapGuardMs: 1000,
  receiveUrl: DEFAULT_RECEIVE_EXTRACTION.receiveUrl,
  receiveAddressPath: DEFAULT_RECEIVE_EXTRACTION.receiveAddressPath,
  receiveQrPath: DEFAULT_RECEIVE_EXTRACTION.receiveQrPath,
};

export type AutoPrintEvent = {
  text: string;
  kind: "cell" | "shelf";
  ok: boolean;
  status: number | null;
  error?: string;
  /** ШК из ответа Ozon, который ушёл в QR (если был). */
  qr?: string;
  at: number;
};

function textSetting(value: unknown, fallback: string): string {
  if (typeof value !== "string") return fallback;
  return value.trim().slice(0, 256);
}

function clampInt(value: unknown, min: number, max: number, fallback: number): number {
  const n = typeof value === "number" ? value : Number(value);
  if (!Number.isFinite(n)) return fallback;
  return Math.min(max, Math.max(min, Math.round(n)));
}

/** Приводит значение из storage к полному объекту настроек. */
export function normalizeAutoPrint(value: unknown): AutoPrintSettings {
  const v = (value && typeof value === "object" ? value : {}) as Partial<AutoPrintSettings>;

  const mode: AutoPrintMode =
    v.mode === "off" || v.mode === "dom" || v.mode === "xhr" || v.mode === "both"
      ? v.mode
      : DEFAULT_AUTO_PRINT.mode;

  return {
    mode,
    shelf: typeof v.shelf === "boolean" ? v.shelf : DEFAULT_AUTO_PRINT.shelf,
    packing: typeof v.packing === "boolean" ? v.packing : DEFAULT_AUTO_PRINT.packing,
    resolve: typeof v.resolve === "boolean" ? v.resolve : DEFAULT_AUTO_PRINT.resolve,
    dedupeMs: clampInt(v.dedupeMs, 0, 3600000, DEFAULT_AUTO_PRINT.dedupeMs),
    overlapGuardMs: clampInt(v.overlapGuardMs, 0, 10000, DEFAULT_AUTO_PRINT.overlapGuardMs),
    receiveUrl: textSetting(v.receiveUrl, DEFAULT_AUTO_PRINT.receiveUrl),
    receiveAddressPath: textSetting(v.receiveAddressPath, DEFAULT_AUTO_PRINT.receiveAddressPath),
    receiveQrPath: textSetting(v.receiveQrPath, DEFAULT_AUTO_PRINT.receiveQrPath),
  };
}
