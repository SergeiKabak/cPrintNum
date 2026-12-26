/**
 * Декларативные правила разбора ответов Ozon.
 *
 * Здесь нет привязки «URL → захардкоженная ветка if»: каждый источник описан
 * JSON-совместимым объектом (URL-подстрока/регэксп, JSON-пути к ячейке и QR,
 * regex-преобразования, фильтры). `evaluateRules()` проходит по правилам и
 * возвращает первое сработавшее.
 *
 * Это заготовка под рантайм-конфиг: позже те же правила можно грузить из
 * `rules.json` (GitHub Pages / файл в popup / локальная служба), не пересобирая
 * расширение. Пока `DEFAULT_RULES` встроены в код и дают поведение 1:1 с
 * прежним `parsePlacement()`.
 *
 * Модуль чистый (без chrome/DOM).
 */

import { CELL_CODE_RE, LABEL_BARCODE_RE, QR_PAYLOAD_RE } from "@/utils/constants";

/** Преобразование строки (применяется до разбора ячейки/полки). */
export type RuleTransform = {
  regex: string;
  replace: string;
  flags?: string;
};

/** Условие отбора ответа по полю JSON. Все условия в `filter[]` — И. */
export type RuleFilter = {
  path: string;
  equals?: unknown;
  contains?: string;
  regex?: string;
  flags?: string;
};

/** Как трактовать найденное значение ячейки. */
export type RuleCellMode = "auto" | "shelfOnly" | "cellOnly";

export type RuleCell = {
  /** JSON-пути (первое валидное значение). Поддерживается `[*]` / `[]`. */
  paths: string[];
  /** auto — полка или ячейка; shelfOnly — только полка; cellOnly — только ячейка. */
  mode?: RuleCellMode;
  /** Regex-преобразования значения перед разбором (например Возврат-27 → -27). */
  transform?: RuleTransform[];
};

export type RuleQr = {
  /** JSON-пути к QR-значению (первое, проходящее QR_PAYLOAD_RE). */
  paths?: string[];
  /** Если по путям ничего нет — искать `ii…` в глубину по всему ответу. */
  deepSearch?: boolean;
};

export type RuleMatch = {
  /** Подстрока URL (путь без хоста/query). */
  urlContains?: string;
  /** Regex по URL (если задан вместе с urlContains — оба должны совпасть). */
  urlRegex?: string;
  flags?: string;
  /** Метод HTTP (опционально; сейчас не используется в перехвате XHR). */
  method?: string;
};

export type OzonRule = {
  id: string;
  enabled?: boolean;
  /** Имя endpoint для `Placement.endpoint` (для логов/фильтров). */
  endpoint: string;
  match: RuleMatch;
  filter?: RuleFilter[];
  cell: RuleCell;
  qr?: RuleQr;
  dedupe?: "none" | "consecutive";
};

export type OzonRulesConfig = {
  schema: number;
  engineMin?: string;
  updatedAt?: string;
  rules: OzonRule[];
};

export type RuleCandidate = {
  text: string;
  kind: "cell" | "shelf";
  endpoint: string;
  dedupe?: "none" | "consecutive";
  raw: string;
  qr?: string;
};

/**
 * Встроенные правила (поведение 1:1 с прежними ветками `parsePlacement`).
 *
 * `receiveByScan` здесь намеренно нет: его URL и пути приходят из настроек
 * приёмки (`ReceiveExtractionConfig`, меняется в popup) — правило собирается
 * динамически в `parsePlacement` / `isInterestingUrl`.
 */
export const DEFAULT_RULES: OzonRulesConfig = {
  schema: 1,
  engineMin: "2.4.2",
  rules: [
    {
      id: "transfer-by-barcode",
      endpoint: "transferByBarcode",
      match: { urlContains: "/MicroFFTransferApi/TransferByBarcodeArticle" },
      cell: { paths: ["transferSuccess.cell"], mode: "auto" },
      qr: {
        paths: [
          "transferSuccess.barcode.label",
          "transferSuccess.barcode.barcode",
          "transferSuccess.barcode.scanit",
          "transferSuccess.barcode.name",
          "transferSuccess.label",
          "barcode",
        ],
        deepSearch: true,
      },
      dedupe: "none",
    },
    {
      id: "resolve",
      endpoint: "resolve",
      match: { urlContains: "/p-api/inbound/Resolver/GetResolveEntity" },
      cell: { paths: ["article.address"], mode: "cellOnly" },
      qr: { paths: ["article.label", "article.barcode"], deepSearch: false },
      dedupe: "consecutive",
    },
    {
      id: "return-full-info",
      endpoint: "entityFullInfo",
      match: { urlContains: "/api2/article-tracking/Entity/full-info" },
      cell: { paths: ["article.address"], mode: "shelfOnly" },
      qr: {
        paths: ["article.label", "article.barcode", "article.name"],
        deepSearch: true,
      },
      dedupe: "none",
    },
    {
      id: "transfer-packing",
      endpoint: "transferPacking",
      match: { urlContains: "/MicroFFTransferApi/TransferPackingArticle" },
      cell: { paths: ["success.cell"], mode: "auto" },
      qr: {
        paths: [
          "success.barcode.label",
          "success.barcode.barcode",
          "success.barcode.scanit",
          "success.barcode.name",
          "success.label",
          "success.barcode",
        ],
        deepSearch: true,
      },
      dedupe: "none",
    },
  ],
};

/** Ключи chrome.storage.local для рантайм-правил. */
export const RULES_CONFIG_KEY = "rulesConfig";
/** Включён ли захват нераспознанных ответов Ozon (bool). */
export const RULES_CAPTURE_KEY = "rulesCapture";
/** Последние захваченные ответы [{url, at, json}] (до 20 шт.). */
export const RULES_CAPTURED_KEY = "rulesCaptured";
/** Переопределение URL rules.json (если пусто — DEFAULT_RULES_URL). */
export const RULES_URL_KEY = "rulesUrl";
export const DEFAULT_RULES_URL = "https://sergeikabak.github.io/cPrintNum/rules.json";
/** Как часто перезапрашивать rules.json (мс). */
export const RULES_TTL_MS = 30 * 60 * 1000;

export type RulesSource = "builtin" | "remote" | "local";

export type StoredRulesConfig = {
  config: OzonRulesConfig;
  source: RulesSource;
  url?: string;
  fetchedAt?: number;
  etag?: string;
  error?: string;
};

const MAX_RULES = 50;
const MAX_PATH_LEN = 256;
const MAX_REGEX_LEN = 512;

function ruleStr(value: unknown, max = 256): string {
  return typeof value === "string" ? value.trim().slice(0, max) : "";
}

function regexOk(src: string, flags?: string): boolean {
  if (!src || src.length > MAX_REGEX_LEN) return false;
  try {
    // проверяем, что регэксп компилируется
    new RegExp(src, flags || "");
    return true;
  } catch {
    return false;
  }
}

function normalizeTransform(value: unknown): RuleTransform | null {
  if (!value || typeof value !== "object") return null;
  const t = value as Partial<RuleTransform>;
  const regex = ruleStr(t.regex, MAX_REGEX_LEN);
  if (!regex || typeof t.replace !== "string" || !regexOk(regex, t.flags)) return null;
  return {
    regex,
    replace: t.replace.slice(0, MAX_PATH_LEN),
    ...(typeof t.flags === "string" && t.flags ? { flags: t.flags.slice(0, 8) } : {}),
  };
}

function normalizeFilter(value: unknown): RuleFilter | null {
  if (!value || typeof value !== "object") return null;
  const f = value as Partial<RuleFilter>;
  const path = ruleStr(f.path, MAX_PATH_LEN);
  if (!path) return null;
  if (typeof f.regex === "string" && f.regex && !regexOk(f.regex, f.flags)) return null;
  return {
    path,
    ...(f.equals !== undefined ? { equals: f.equals } : {}),
    ...(typeof f.contains === "string" ? { contains: f.contains.slice(0, MAX_PATH_LEN) } : {}),
    ...(typeof f.regex === "string" && f.regex ? { regex: f.regex.slice(0, MAX_REGEX_LEN) } : {}),
    ...(typeof f.flags === "string" && f.flags ? { flags: f.flags.slice(0, 8) } : {}),
  };
}

function normalizeRule(value: unknown): OzonRule | null {
  if (!value || typeof value !== "object") return null;
  const r = value as any;

  const id = ruleStr(r.id, 64);
  const endpoint = ruleStr(r.endpoint, 64) || id;
  if (!id || !endpoint) return null;

  const matchRaw = r.match;
  if (!matchRaw || typeof matchRaw !== "object") return null;
  const urlContains = ruleStr(matchRaw.urlContains, MAX_PATH_LEN);
  const urlRegex = ruleStr(matchRaw.urlRegex, MAX_REGEX_LEN);
  if (!urlContains && !urlRegex) return null;
  if (urlRegex && !regexOk(urlRegex, matchRaw.flags)) return null;

  const cellRaw = r.cell;
  if (!cellRaw || typeof cellRaw !== "object") return null;
  const paths = Array.isArray(cellRaw.paths)
    ? cellRaw.paths.map((p: unknown) => ruleStr(p, MAX_PATH_LEN)).filter(Boolean)
    : [];
  if (!paths.length) return null;
  const mode: RuleCellMode =
    cellRaw.mode === "shelfOnly" || cellRaw.mode === "cellOnly" || cellRaw.mode === "auto"
      ? cellRaw.mode
      : "auto";
  const transform = Array.isArray(cellRaw.transform)
    ? cellRaw.transform
        .map((t: unknown) => normalizeTransform(t))
        .filter((t: RuleTransform | null): t is RuleTransform => !!t)
    : [];

  let qr: RuleQr | undefined;
  if (r.qr && typeof r.qr === "object") {
    const qrPaths = Array.isArray(r.qr.paths)
      ? r.qr.paths.map((p: unknown) => ruleStr(p, MAX_PATH_LEN)).filter(Boolean)
      : [];
    qr = {
      ...(qrPaths.length ? { paths: qrPaths } : {}),
      ...(r.qr.deepSearch === true ? { deepSearch: true } : {}),
    };
    if (!qr.paths && !qr.deepSearch) qr = undefined;
  }

  const filter = Array.isArray(r.filter)
    ? r.filter.map(normalizeFilter).filter((f: RuleFilter | null): f is RuleFilter => !!f)
    : [];

  const dedupe =
    r.dedupe === "none" || r.dedupe === "consecutive"
      ? (r.dedupe as "none" | "consecutive")
      : undefined;

  return {
    id,
    ...(r.enabled === false ? { enabled: false } : {}),
    endpoint,
    match: {
      ...(urlContains ? { urlContains } : {}),
      ...(urlRegex ? { urlRegex } : {}),
      ...(urlRegex && typeof matchRaw.flags === "string" && matchRaw.flags
        ? { flags: matchRaw.flags.slice(0, 8) }
        : {}),
      ...(typeof matchRaw.method === "string" && matchRaw.method
        ? { method: matchRaw.method.toUpperCase().slice(0, 8) }
        : {}),
    },
    ...(filter.length ? { filter } : {}),
    cell: { paths, mode, ...(transform.length ? { transform } : {}) },
    ...(qr ? { qr } : {}),
    ...(dedupe ? { dedupe } : {}),
  };
}

/**
 * Валидирует и нормализует конфиг правил (из JSON / storage).
 * Битые правила отбрасываются, валидные остаются. `null` — если не осталось
 * ни одного валидного правила.
 */
export function normalizeRulesConfig(value: unknown): OzonRulesConfig | null {
  if (!value || typeof value !== "object") return null;
  const raw = value as any;
  if (!Array.isArray(raw.rules)) return null;

  const rules: OzonRule[] = [];
  for (const item of raw.rules.slice(0, MAX_RULES)) {
    const rule = normalizeRule(item);
    if (rule) rules.push(rule);
  }
  if (!rules.length) return null;

  return {
    schema: typeof raw.schema === "number" ? raw.schema : 1,
    ...(typeof raw.engineMin === "string" ? { engineMin: raw.engineMin.slice(0, 32) } : {}),
    ...(typeof raw.updatedAt === "string" ? { updatedAt: raw.updatedAt.slice(0, 64) } : {}),
    rules,
  };
}

/** Совместимость с прежним названием. */
export function ruleConfigUsable(cfg: unknown): cfg is OzonRulesConfig {
  return normalizeRulesConfig(cfg) !== null;
}

/** Полка: ведущий дефис + 1–4 цифры. */
export const SHELF_CODE_RE = /^-\d{1,4}$/;

/**
 * Подписи-ячейки, которые печатать нельзя: «Возврат-27», «Прямой поток-5».
 * Возвраты и прямой поток — текстовые метки, а не номера ячеек/полок;
 * печатать их (в т.ч. преобразуя «Возврат-27» в «-27») не нужно.
 */
const BLOCKED_LABEL_RE = /^(?:возврат|прямой\s+поток)(?:$|[\s\-\u2010-\u2015\u2212])/i;

export function isBlockedLabel(raw: unknown): boolean {
  return typeof raw === "string" && BLOCKED_LABEL_RE.test(raw.trim());
}

/**
 * `"Ozon Полка-88"` → `-88`, `"Возврат-27"` → `-27`.
 *
 * Дефис поддерживает разные варианты написания: «Полка-88», «Полка 88»,
 * «Полка—88» (типографские тире), «Возврат-27».
 */
export function shelfToCode(raw: unknown): string | null {
  if (typeof raw !== "string") return null;

  const m = /(?:Полка|Возврат)\s*[-\u2010-\u2015\u2212]?\s*(\d{1,4})/i.exec(raw);
  const digits = m?.[1];
  return digits ? `-${digits}` : null;
}

/**
 * Ищет первый штрихкод товара (`ii` + 9–14 цифр) в JSON-ответе Ozon.
 *
 * Поля у Ozon отличаются от сборки к сборке, поэтому не привязываемся к
 * путям: обходим объект в глубину с жёстким бюджетом (глубина ≤ 8,
 * ≤ 50 элементов массива, ≤ 80 ключей объекта, ≤ 2000 узлов всего).
 */
export function findBarcode(value: unknown): string | null {
  let budget = 2000;

  const walk = (node: unknown, depth: number): string | null => {
    if (budget-- <= 0 || depth > 8 || node == null) return null;

    if (typeof node === "string") {
      const trimmed = node.trim();
      return LABEL_BARCODE_RE.test(trimmed) ? trimmed : null;
    }

    if (typeof node !== "object") return null;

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
 * Код для QR товара (совместимый helper для старых вызовов):
 * всегда предпочитаем `label`, потом `barcode`.
 */
export function pickQrCode(obj: Record<string, unknown> | null | undefined): string | null {
  for (const value of [obj?.label, obj?.barcode]) {
    if (typeof value !== "string") continue;
    const code = value.trim();
    if (code && QR_PAYLOAD_RE.test(code)) return code;
  }
  return null;
}

/** Ячейка/полка из строки (auto): полка (Полка) или номер ячейки. */
export function cellOrShelf(raw: unknown): { text: string; kind: "cell" | "shelf" } | null {
  if (typeof raw !== "string") return null;
  if (isBlockedLabel(raw)) return null;

  const shelf = shelfToCode(raw);
  if (shelf) return { text: shelf, kind: "shelf" };

  const text = raw.trim();
  if (!text || !CELL_CODE_RE.test(text)) return null;
  return { text, kind: "cell" };
}

type JsonPathStep = { key?: string; index?: number | null };

/** Простой JSON-path: `a.b[0].c`, `a.b[*].c`, `a.b[].c`. */
export function parseJsonPath(path: string): JsonPathStep[] | null {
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

function matchesRuleUrl(rule: OzonRule, url: string): boolean {
  if (rule.enabled === false) return false;
  const m = rule.match;
  if (!m) return false;
  const hasContains = typeof m.urlContains === "string" && m.urlContains.length > 0;
  const hasRegex = typeof m.urlRegex === "string" && m.urlRegex.length > 0;
  if (!hasContains && !hasRegex) return false;

  if (hasContains && !url.includes(m.urlContains as string)) return false;
  if (hasRegex) {
    try {
      if (!new RegExp(m.urlRegex as string, m.flags || "").test(url)) return false;
    } catch {
      return false;
    }
  }
  return true;
}

function matchesFilters(rule: OzonRule, data: unknown): boolean {
  if (!rule.filter?.length) return true;
  for (const f of rule.filter) {
    const values = extractJsonPath(data, f.path);
    if (!values.length) return false;
    let ok = false;
    for (const v of values) {
      if (f.equals !== undefined && String(v) !== String(f.equals)) continue;
      if (f.contains !== undefined && !String(v).includes(f.contains)) continue;
      if (f.regex !== undefined) {
        try {
          if (!new RegExp(f.regex, f.flags || "").test(String(v))) continue;
        } catch {
          continue;
        }
      }
      ok = true;
      break;
    }
    if (!ok) return false;
  }
  return true;
}

function applyTransforms(value: string, transforms?: RuleTransform[]): string {
  let s = value;
  for (const t of transforms ?? []) {
    try {
      s = s.replace(new RegExp(t.regex, t.flags || ""), t.replace);
    } catch {
      // некорректный регэксп в правиле — пропускаем преобразование
    }
  }
  return s;
}

function extractCell(
  data: unknown,
  cell: RuleCell,
): { text: string; kind: "cell" | "shelf"; raw: string } | null {
  const mode: RuleCellMode = cell.mode ?? "auto";
  for (const path of cell.paths ?? []) {
    for (const value of extractJsonPath(data, path)) {
      if (typeof value !== "string") continue;
      const raw = value.trim();
      const s = applyTransforms(raw, cell.transform);
      if (!s) continue;
      // «Возврат-N» и «Прямой поток-N» не печатаем ни в одном режиме,
      // в том числе если правило преобразовало их в «-N».
      if (isBlockedLabel(raw) || isBlockedLabel(s)) continue;

      if (mode === "shelfOnly") {
        const shelf = shelfToCode(s);
        if (shelf) return { text: shelf, kind: "shelf", raw };
        continue;
      }
      if (mode === "cellOnly") {
        if (SHELF_CODE_RE.test(s)) return { text: s, kind: "shelf", raw };
        if (CELL_CODE_RE.test(s)) return { text: s, kind: "cell", raw };
        continue;
      }
      // auto: полка или ячейка
      const parsed = cellOrShelf(s);
      if (parsed) return { ...parsed, raw };
    }
  }
  return null;
}

function extractQr(data: unknown, qr?: RuleQr): string | null {
  if (!qr) return null;
  for (const path of qr.paths ?? []) {
    for (const value of extractJsonPath(data, path)) {
      if (typeof value !== "string") continue;
      const code = value.trim();
      if (code && QR_PAYLOAD_RE.test(code)) return code;
    }
  }
  if (qr.deepSearch) return findBarcode(data);
  return null;
}

/** Совпадает ли URL хотя бы с одним включённым правилом (быстрый префильтр). */
export function matchesAnyRule(url: string, rules: OzonRule[] = DEFAULT_RULES.rules): boolean {
  return rules.some((rule) => matchesRuleUrl(rule, url));
}

/** Проходит по правилам; возвращает первое сработавшее размещение. */
export function evaluateRules(
  url: string,
  data: unknown,
  rules: OzonRule[] = DEFAULT_RULES.rules,
): RuleCandidate | null {
  for (const rule of rules) {
    if (!matchesRuleUrl(rule, url)) continue;
    if (!matchesFilters(rule, data)) continue;

    const cell = extractCell(data, rule.cell);
    if (!cell) continue;

    const qr = extractQr(data, rule.qr) ?? undefined;

    return {
      text: cell.text,
      kind: cell.kind,
      endpoint: rule.endpoint,
      dedupe: rule.dedupe,
      raw: cell.raw.slice(0, 256),
      ...(qr ? { qr } : {}),
    };
  }
  return null;
}
