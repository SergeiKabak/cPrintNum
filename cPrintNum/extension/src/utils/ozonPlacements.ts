/**
 * Разбор ответов Ozon, из которых берётся номер для автопечати.
 *
 * Модуль чистый (без chrome/DOM): его использует и MAIN-world hook, и
 * isolated content script, и background.
 *
 * # Форматы
 *
 * - `Resolver/GetResolveEntity` → `article.address` (ячейка) и
 *   `article.barcode` (ШК товара) — основной источник для приёмки;
 *   повтор подряд подавляется.
 * - `TransferByBarcodeArticle` / `TransferPackingArticle` →
 *   `"Ozon Полка-88"` → `-88`. Ведущий дефис маркирует полку и при этом
 *   проходит валидацию `/print-number` (только цифры/дефис/пробел).
 *
 * `Movement/put/v2` намеренно НЕ используется: его ответ короткий
 * (`articlePositions`, ~105 байт) и штрихкода не содержит, а резолвер
 * отдаёт и адрес, и ШК сразу.
 */

import { CELL_CODE_RE, LABEL_BARCODE_RE, QR_PAYLOAD_RE } from "@/utils/constants";

/** Настройки приёмки по скану: URL-подстрока и JSON-пути к значениям ответа. */
export type ReceiveExtractionConfig = {
  receiveUrl: string;
  receiveAddressPath: string;
  receiveQrPath: string;
};

/**
 * Значения по умолчанию для нового ReceiveByScanV2:
 *   GET /p-api/inbound/Receive/ReceiveByScanV2
 *   article.articles[].article.position.address  -> "164-10"
 *   article.articles[].article.label             -> "ii50310198162"
 */
export const DEFAULT_RECEIVE_EXTRACTION: ReceiveExtractionConfig = {
  // Точная подстрока текущего запроса приёмки Ozon (ReceiveByScanV2).
  receiveUrl: "/p-api/inbound/Receive/ReceiveByScanV2",
  receiveAddressPath: "article.articles[*].article.position.address",
  receiveQrPath: "article.articles[*].article.label",
};

/** Подстроки URL, по которым узнаём нужные ответы Ozon. */
export const OZON_ENDPOINTS = {
  transferByBarcode: "/MicroFFTransferApi/TransferByBarcodeArticle",
  transferPacking: "/MicroFFTransferApi/TransferPackingArticle",
  // Приёмка по скану: отдаёт ячейку в article.articles[].article.position.address.
  receiveByScan: DEFAULT_RECEIVE_EXTRACTION.receiveUrl,
  // Резолвер приёмки: отдаёт И адрес ячейки, И штрихкод товара.
  resolve: "/p-api/inbound/Resolver/GetResolveEntity",
} as const;

export type PlacementEndpoint = keyof typeof OZON_ENDPOINTS;
export type PlacementKind = "cell" | "shelf";
export type PlacementOrigin = "xhr" | "dom" | "scanner";
export type PlacementDedupe = "consecutive" | "none";

export type Placement = {
  /** Что отправляем в `/print-number`: `163-1` или `-88`. */
  text: string;
  kind: PlacementKind;
  endpoint: PlacementEndpoint;
  origin: PlacementOrigin;
  dedupe: PlacementDedupe;
  /** Исходное значение из ответа — только для логов. */
  raw: string;
  /**
   * Штрихкод товара (`ii…`), если он есть в том же ответе Ozon.
   * Печатается как QR рядом с номером (config → `qrWithNumber`).
   */
  qr?: string;
};

/** Полка: ведущий дефис + 1–4 цифры. */
export const SHELF_CODE_RE = /^-\d{1,4}$/;

/**
 * `"Ozon Полка-88"` → `-88`.
 *
 * Дефис поддерживает разные варианты написания: «Полка-88», «Полка 88»,
 * «Полка—88» (типографские тире).
 */
export function shelfToCode(raw: unknown): string | null {
  if (typeof raw !== "string") return null;

  const m = /Полка\s*[-\u2010-\u2015\u2212]?\s*(\d{1,4})/i.exec(raw);
  const digits = m?.[1];
  return digits ? `-${digits}` : null;
}

/**
 * Ищет первый штрихкод товара (`ii` + 9–14 цифр) в JSON-ответе Ozon.
 *
 * Поля у Ozon отличаются от сборки к сборке, поэтому не привязываемся к
 * путям: обходим объект в глубину с жёстким бюджетом (глубина ≤ 6,
 * ≤ 20 элементов массива, ≤ 40 ключей объекта, ≤ 400 узлов всего).
 *
 * @returns ШК либо `null`, если в ответе его нет.
 */
export function findBarcode(value: unknown): string | null {
  // Счётчик узлов вместо замыкания-объекта: без аллокации на каждый вызов.
  // Бюджет увеличен: ответы Ozon с перечнями товаров бывают крупными.
  let budget = 2000;

  const walk = (node: unknown, depth: number): string | null => {
    if (budget-- <= 0 || depth > 8 || node == null) return null;

    if (typeof node === "string") {
      const trimmed = node.trim();
      return LABEL_BARCODE_RE.test(trimmed) ? trimmed : null;
    }

    if (typeof node !== "object") return null;

    // Обходим без Object.values()/slice(): на больших ответах Ozon они
    // создавали временные массивы на каждом уровне вложенности.
    if (Array.isArray(node)) {
      const n = node.length < 50 ? node.length : 50;
      for (let i = 0; i < n; i++) {
        const found = walk(node[i], depth + 1);
        if (found) return found;
      }
      return null;
    }

    let seen = 0;
    for (const key in node as Record<string, unknown>) {
      if (seen++ >= 80) break;
      const found = walk((node as Record<string, unknown>)[key], depth + 1);
      if (found) return found;
    }
    return null;
  };

  return walk(value, 0);
}

/**
 * Код для QR товара.
 *
 * Всегда предпочитаем `label` (номер отправления вида `0121553149-0095-1`):
 * `barcode` у КИЗ/DataMatrix — длинная строка с непечатаемыми разделителями
 * (`\u001d`, `*`, base64), она не проходит `QR_PAYLOAD_RE` и на этикетку
 * не влезает. Если `label` нет или он битый — пробуем `barcode`.
 */
function pickQrCode(obj: Record<string, unknown> | null | undefined): string | null {
  for (const value of [obj?.label, obj?.barcode]) {
    if (typeof value !== "string") continue;
    const code = value.trim();
    if (code && QR_PAYLOAD_RE.test(code)) return code;
  }
  return null;
}

/**
 * Ячейка/полка из `transferSuccess.cell` или `success.cell`.
 *
 * Ozon отдаёт там и «Полка 88» (тогда это полка `-88`), и обычный номер
 * ячейки — `"382"` (перемещение/приёмка). Раньше второй вариант отбрасывался,
 * и этикетка не печаталась.
 */
function cellOrShelf(raw: unknown): { text: string; kind: PlacementKind } | null {
  if (typeof raw !== "string") return null;

  const shelf = shelfToCode(raw);
  if (shelf) return { text: shelf, kind: "shelf" };

  const text = raw.trim();
  if (!text || !CELL_CODE_RE.test(text)) return null;
  return { text, kind: "cell" };
}

/**
 * ШК из ответа о полке: `label`, иначе `barcode` внутри указанного объекта.
 * Резолвер для ячеек отдаёт его же в `article.*`.
 */
function shelfQr(data: unknown, key: string): string | null {
  const obj = (data as Record<string, any> | null)?.[key];
  return pickQrCode(obj);
}

type JsonPathStep = { key?: string; index?: number | null };

/** Простой JSON-path: `a.b[0].c`, `a.b[*].c`, `a.b[].c`. */
function parseJsonPath(path: string): JsonPathStep[] | null {
  const src = path.trim();
  if (!src) return null;
  const steps: JsonPathStep[] = [];
  let i = 0;
  while (i < src.length) {
    const ch = src.charAt(i);
    if (ch === ".") {
      i++;
      continue;
    }
    if (ch === "[") {
      const close = src.indexOf("]", i + 1);
      if (close < 0) return null;
      const inside = src.slice(i + 1, close).trim();
      if (inside === "" || inside === "*") steps.push({ index: null });
      else if (/^\d+$/.test(inside)) steps.push({ index: Number(inside) });
      else return null;
      i = close + 1;
      continue;
    }
    let j = i;
    while (j < src.length && src.charAt(j) !== "." && src.charAt(j) !== "[") j++;
    const key = src.slice(i, j).trim();
    if (!key) return null;
    steps.push({ key });
    i = j;
  }
  return steps.length ? steps : null;
}

/**
 * Достаёт все значения из JSON по пути с поддержкой массивов:
 * `article.articles[*].article.position.address`.
 * Возвращает [] при пустом/невалидном пути или отсутствии значений.
 */
export function extractJsonPath(value: unknown, path: string): unknown[] {
  const steps = parseJsonPath(path);
  if (!steps) return [];
  const out: unknown[] = [];
  let visited = 0;

  const walk = (node: unknown, si: number): void => {
    if (out.length >= 32 || visited++ > 500) return;
    if (si === steps.length) {
      out.push(node);
      return;
    }
    const step = steps[si];
    if (!step) return;
    if (typeof step.key === "string") {
      if (!node || typeof node !== "object" || Array.isArray(node)) return;
      const rec = node as Record<string, unknown>;
      if (!Object.prototype.hasOwnProperty.call(rec, step.key)) return;
      walk(rec[step.key], si + 1);
      return;
    }
    if (!Array.isArray(node)) return;
    if (step.index === null) {
      const n = Math.min(node.length, 50);
      for (let k = 0; k < n; k++) walk(node[k], si + 1);
    } else if (typeof step.index === "number" && step.index < node.length) {
      walk(node[step.index], si + 1);
    }
  };

  walk(value, 0);
  return out;
}

function firstQrPath(value: unknown, path: string): string | null {
  for (const candidate of extractJsonPath(value, path)) {
    if (typeof candidate !== "string") continue;
    const code = candidate.trim();
    if (code && QR_PAYLOAD_RE.test(code)) return code;
  }
  return null;
}

/** Быстрый префильтр URL до `JSON.parse`. */
export function isInterestingUrl(
  url: string,
  receive: ReceiveExtractionConfig = DEFAULT_RECEIVE_EXTRACTION,
): boolean {
  return (
    url.includes(OZON_ENDPOINTS.transferByBarcode) ||
    url.includes(OZON_ENDPOINTS.transferPacking) ||
    (!!receive.receiveUrl && url.includes(receive.receiveUrl)) ||
    url.includes(OZON_ENDPOINTS.resolve)
  );
}

/**
 * Приводит входящий объект (из XHR или `window.postMessage`) к `Placement`.
 *
 * Возвращает `null` для мусора. Тип (`cell`/`shelf`) определяется по тексту,
 * поэтому страница не может подсунуть `-88` как обычную ячейку.
 */
export function normalizePlacement(value: unknown): Placement | null {
  if (!value || typeof value !== "object") return null;

  const p = value as Partial<Placement>;
  if (typeof p.text !== "string") return null;

  const text = p.text.trim();
  if (!text || text.length > 64) return null;

  const kind: PlacementKind = SHELF_CODE_RE.test(text) ? "shelf" : "cell";

  if (kind === "cell") {
    // Максимум 4 цифры в номере ячейки (9999), опционально «-» и 1–4 цифры.
    // Ячейки не начинаются с дефиса: это зарезервировано под полку.
    if (!CELL_CODE_RE.test(text)) return null;
  }

  const endpoint: PlacementEndpoint =
    typeof p.endpoint === "string" &&
    Object.prototype.hasOwnProperty.call(OZON_ENDPOINTS, p.endpoint)
      ? (p.endpoint as PlacementEndpoint)
      : kind === "shelf"
        ? "transferByBarcode"
        : "resolve";

  const origin: PlacementOrigin = p.origin === "dom" || p.origin === "scanner" ? p.origin : "xhr";

  const dedupe: PlacementDedupe =
    p.dedupe === "none" || p.dedupe === "consecutive"
      ? p.dedupe
      : kind === "cell"
        ? "consecutive"
        : "none";

  // QR-полезная нагрузка: печатный ASCII до 64 символов. Это может быть
  // `ii…` (штрихкод товара) или номер отправления вида `78060603-0180-1` —
  // резолвер приёмки отдаёт именно его в `article.barcode`.
  const qr = typeof p.qr === "string" && QR_PAYLOAD_RE.test(p.qr.trim()) ? p.qr.trim() : undefined;

  return {
    text,
    kind,
    endpoint,
    origin,
    dedupe,
    raw: typeof p.raw === "string" ? p.raw.slice(0, 256) : text,
    ...(qr ? { qr } : {}),
  };
}

/**
 * Разбирает ответ Ozon.
 *
 * @param url    `xhr.responseURL` / `response.url`
 * @param data   распарсенный JSON
 * @param origin откуда пришло событие
 */
export function parsePlacement(
  url: string,
  data: unknown,
  origin: PlacementOrigin = "xhr",
  receive: ReceiveExtractionConfig = DEFAULT_RECEIVE_EXTRACTION,
): Placement | null {
  // Сначала дешёвая проверка размещения: findBarcode обходит весь JSON,
  // поэтому запускаем его только для ответов с валидной ячейкой/полкой.
  let qr: string | undefined;

  if (url.includes(OZON_ENDPOINTS.transferByBarcode)) {
    // {"transferSuccess":{"cell":"382","barcode":{"scanit":"ii…"}}}
    const ts = (data as any)?.transferSuccess;
    const parsed = cellOrShelf(ts?.cell);
    if (!parsed) return null;

    qr =
      pickQrCode(ts?.barcode) ??
      (typeof (data as any)?.barcode === "string"
        ? pickQrCode({ barcode: (data as any).barcode })
        : null) ??
      shelfQr(data, "transferSuccess") ??
      findBarcode(data) ??
      undefined;

    return normalizePlacement({
      text: parsed.text,
      kind: parsed.kind,
      endpoint: "transferByBarcode",
      origin,
      dedupe: "none",
      raw: String(ts?.cell ?? ""),
      qr,
    });
  }

  if (url.includes(OZON_ENDPOINTS.resolve)) {
    // {"article":{"address":"1","barcode":"ii…","label":"ii…"}}
    const article = (data as any)?.article;
    const raw = article?.address;
    if (typeof raw !== "string" || !raw.trim()) return null;

    // QR берём из того же ответа: label, иначе barcode (КИЗ не печатается).
    const code = pickQrCode(article) ?? "";

    return normalizePlacement({
      text: raw.trim(),
      kind: "cell",
      endpoint: "resolve",
      origin,
      dedupe: "consecutive",
      raw,
      qr: code || undefined,
    });
  }

  if (!!receive.receiveUrl && url.includes(receive.receiveUrl)) {
    // ReceiveByScanV2:
    // {"article":{"articles":[{"article":{"label":"ii…","position":{"address":"164-10"}}}]}}
    const qrFromPath = receive.receiveQrPath ? firstQrPath(data, receive.receiveQrPath) : null;

    // 1) Настраиваемый JSON-путь к номеру (по умолчанию position.address).
    if (receive.receiveAddressPath) {
      for (const value of extractJsonPath(data, receive.receiveAddressPath)) {
        const parsed = cellOrShelf(value);
        if (!parsed) continue;
        return normalizePlacement({
          text: parsed.text,
          kind: parsed.kind,
          endpoint: "receiveByScan",
          origin,
          dedupe: "consecutive",
          raw: typeof value === "string" ? value.trim() : String(value ?? ""),
          qr: qrFromPath ?? undefined,
        });
      }
    }

    // 2) Резервный структурный разбор (если путь пустой/не подошёл).
    const list = (data as any)?.article?.articles;
    if (!Array.isArray(list)) return null;

    for (const item of list) {
      const inner = item?.article ?? {};
      const pos = inner.position ?? {};
      const raw = typeof pos.address === "string" ? pos.address.trim() : "";
      const parsed = cellOrShelf(raw);
      if (!parsed) continue;

      const code = qrFromPath ?? pickQrCode(inner) ?? findBarcode(data) ?? undefined;
      return normalizePlacement({
        text: parsed.text,
        kind: parsed.kind,
        endpoint: "receiveByScan",
        origin,
        dedupe: "consecutive",
        raw,
        qr: code,
      });
    }
    return null;
  }

  if (url.includes(OZON_ENDPOINTS.transferPacking)) {
    const ok = (data as any)?.success;
    const parsed = cellOrShelf(ok?.cell);
    if (!parsed) return null;

    qr = pickQrCode(ok?.barcode) ?? shelfQr(data, "success") ?? findBarcode(data) ?? undefined;

    return normalizePlacement({
      text: parsed.text,
      kind: parsed.kind,
      endpoint: "transferPacking",
      origin,
      dedupe: "none",
      raw: String(ok?.cell ?? ""),
      qr,
    });
  }

  return null;
}
