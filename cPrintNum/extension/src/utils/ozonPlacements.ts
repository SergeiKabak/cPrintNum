/**
 * Разбор ответов Ozon, из которых берётся номер для автопечати.
 *
 * Модуль чистый (без chrome/DOM): его использует и MAIN-world hook, и
 * isolated content script, и background.
 *
 * # Как устроено
 *
 * Сами источники описаны декларативно в `ozonRules.ts` (`DEFAULT_RULES`):
 * URL-подстрока + JSON-пути к ячейке/полке и QR + regex-преобразования.
 * Здесь — нормализация результата (`Placement`), быстрый префильтр URL и
 * сборка динамического правила для настраиваемой приёмки (`receiveUrl`).
 *
 * # Форматы
 *
 * - `Resolver/GetResolveEntity` → `article.address` (ячейка) и
 *   `article.barcode` (ШК товара) — основной источник для приёмки;
 *   повтор подряд подавляется.
 * - `TransferByBarcodeArticle` / `TransferPackingArticle` →
 *   `"Ozon Полка-88"` → `-88`. Ведущий дефис маркирует полку и при этом
 *   проходит валидацию `/print-number` (только цифры/дефис/пробел).
 * - `Entity/full-info` → возвраты: `article.address = "Возврат-27"` → `-27`.
 *
 * `Movement/put/v2` намеренно НЕ используется: его ответ короткий
 * (`articlePositions`, ~105 байт) и штрихкода не содержит, а резолвер
 * отдаёт и адрес, и ШК сразу.
 */

import { CELL_CODE_RE, QR_PAYLOAD_RE } from "@/utils/constants";
import {
  DEFAULT_RULES,
  SHELF_CODE_RE,
  evaluateRules,
  extractJsonPath,
  findBarcode,
  matchesAnyRule,
  shelfToCode,
  type OzonRule,
  type OzonRulesConfig,
} from "@/utils/ozonRules";

export {
  DEFAULT_RULES,
  SHELF_CODE_RE,
  evaluateRules,
  extractJsonPath,
  findBarcode,
  matchesAnyRule,
  shelfToCode,
  type OzonRule,
  type OzonRulesConfig,
};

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
 *
 * В ответе бывает два объекта: контейнер («Картонная коробка», без position)
 * и отправление («Отправление»). Для ячейки/QR берём только отправления
 * (`article.typeName === "Отправление"` или `uiArticleType === ...POSTING`).
 */
export const DEFAULT_RECEIVE_EXTRACTION: ReceiveExtractionConfig = {
  // Точная подстрока текущего запроса приёмки Ozon (ReceiveByScanV2).
  receiveUrl: "/p-api/inbound/Receive/ReceiveByScanV2",
  receiveAddressPath: "article.articles[*].article.position.address",
  receiveQrPath: "article.articles[*].article.label",
};

/**
 * Известные имена endpoint'ов. С правилами из конфига допускаются любые
 * непустые имена (см. `PlacementEndpoint`), OZON_ENDPOINTS оставлен как
 * справочник используемых сейчас.
 */
export const OZON_ENDPOINTS = {
  transferByBarcode: "/MicroFFTransferApi/TransferByBarcodeArticle",
  transferPacking: "/MicroFFTransferApi/TransferPackingArticle",
  // Приёмка по скану: отдаёт ячейку в article.articles[].article.position.address.
  receiveByScan: DEFAULT_RECEIVE_EXTRACTION.receiveUrl,
  // Резолвер приёмки: отдаёт И адрес ячейки, И штрихкод товара.
  resolve: "/p-api/inbound/Resolver/GetResolveEntity",
  // Возвраты: Entity/full-info отдаёт article.address (например «Возврат-27»).
  entityFullInfo: "/api2/article-tracking/Entity/full-info",
} as const;

export type PlacementEndpoint = keyof typeof OZON_ENDPOINTS | (string & {});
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

/** Статический URL приёмки из настроек — чтобы префильтр URL его видел. */
function receiveRule(receive: ReceiveExtractionConfig): OzonRule | null {
  if (!receive.receiveUrl) return null;
  const cellPaths = [receive.receiveAddressPath, "article.articles[*].article.position.address"]
    .map((p) => p.trim())
    .filter(Boolean);
  const qrPaths = [
    receive.receiveQrPath,
    "article.articles[*].article.label",
    "article.articles[*].article.barcode",
  ]
    .map((p) => p.trim())
    .filter(Boolean);

  return {
    id: "receive-by-scan",
    endpoint: "receiveByScan",
    match: { urlContains: receive.receiveUrl },
    cell: { paths: cellPaths, mode: "auto" },
    qr: { paths: qrPaths, deepSearch: true },
    dedupe: "consecutive",
  };
}

function isPostingArticleItem(item: unknown): boolean {
  if (!item || typeof item !== "object") return false;
  const article = (item as { article?: unknown }).article;
  if (!article || typeof article !== "object") return false;
  const a = article as { typeName?: unknown; uiArticleType?: unknown };
  // Основной признак — enum типа; fallback — русское название типа.
  if (a.uiArticleType === "GRPC_UI_ARTICLE_TYPE_POSTING") return true;
  return typeof a.typeName === "string" && a.typeName.trim() === "Отправление";
}

/**
 * Если в ответе приёмки есть контейнеры и отправления — оставляем только
 * отправления, чтобы label/адрес не брались от «Картонной коробки».
 */
function preferPostingArticles(data: unknown): unknown {
  if (!data || typeof data !== "object") return data;
  const root = data as { article?: { articles?: unknown } };
  const articles = root.article?.articles;
  if (!Array.isArray(articles)) return data;

  const postings = articles.filter(isPostingArticleItem);
  if (!postings.length || postings.length === articles.length) return data;

  return {
    ...root,
    article: { ...(root.article as object), articles: postings },
  };
}

/** Быстрый префильтр URL до `JSON.parse`. */
export function isInterestingUrl(
  url: string,
  receive: ReceiveExtractionConfig = DEFAULT_RECEIVE_EXTRACTION,
  rules: OzonRule[] = DEFAULT_RULES.rules,
): boolean {
  if (receive.receiveUrl && url.includes(receive.receiveUrl)) return true;
  return matchesAnyRule(url, rules);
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
    typeof p.endpoint === "string" && /^[A-Za-z][A-Za-z0-9_-]{0,63}$/.test(p.endpoint)
      ? p.endpoint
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
 * Разбирает ответ Ozon по правилам (`DEFAULT_RULES` + динамическое правило
 * настраиваемой приёмки).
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
  rules: OzonRule[] = DEFAULT_RULES.rules,
): Placement | null {
  const active: OzonRule[] = [];
  const recv = receiveRule(receive);
  if (recv) active.push(recv);
  active.push(...rules);

  const candidate = evaluateRules(url, preferPostingArticles(data), active);
  if (!candidate) return null;

  return normalizePlacement({
    text: candidate.text,
    kind: candidate.kind,
    endpoint: candidate.endpoint,
    origin,
    dedupe: candidate.dedupe,
    raw: candidate.raw,
    ...(candidate.qr ? { qr: candidate.qr } : {}),
  });
}
