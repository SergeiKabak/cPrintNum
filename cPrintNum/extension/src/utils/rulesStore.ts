/**
 * Хранилище рантайм-правил перехвата Ozon.
 *
 * Правила (`rules.json`) можно обновлять без пересборки расширения:
 * - remote: GitHub Pages (`DEFAULT_RULES_URL`) или свой `rulesUrl` в storage;
 * - кэш в `chrome.storage.local` (`RULES_CONFIG_KEY`) с TTL;
 * - при ошибке/битом JSON используется последний хороший конфиг, а если его
 *   нет — встроенные `DEFAULT_RULES`.
 *
 * Используется только в background (service worker).
 */

declare const chrome: any;

import {
  DEFAULT_RULES,
  DEFAULT_RULES_URL,
  RULES_CONFIG_KEY,
  RULES_TTL_MS,
  RULES_URL_KEY,
  normalizeRulesConfig,
  type OzonRulesConfig,
  type StoredRulesConfig,
} from "@/utils/ozonRules";

const FETCH_TIMEOUT_MS = 5000;

/** Встроенный конфиг: fetchedAt=0 → первая же попытка обновления сходит в сеть. */
export function builtinStoredRules(): StoredRulesConfig {
  return { config: DEFAULT_RULES, source: "builtin", fetchedAt: 0 };
}

/** Читает активный конфиг из storage (с валидацией) или возвращает встроенный. */
export async function getRulesState(): Promise<StoredRulesConfig> {
  try {
    const stored = await chrome.storage.local.get([RULES_CONFIG_KEY]);
    const raw = stored?.[RULES_CONFIG_KEY] as StoredRulesConfig | undefined;
    if (raw?.config) {
      const config = normalizeRulesConfig(raw.config);
      if (config) return { ...raw, config };
    }
  } catch {
    // storage недоступен — работаем на встроенных
  }
  return builtinStoredRules();
}

async function getRulesUrl(): Promise<string> {
  try {
    const stored = await chrome.storage.local.get([RULES_URL_KEY]);
    const custom = stored?.[RULES_URL_KEY];
    if (typeof custom === "string" && custom.trim()) return custom.trim();
  } catch {
    // ignore
  }
  return DEFAULT_RULES_URL;
}

let inFlight: Promise<StoredRulesConfig> | null = null;

/**
 * Обновляет правила с удалённого URL, если кэш устарел (или force=true).
 * Возвращает актуальное состояние (при ошибке — предыдущее + error).
 */
export function refreshRules(force = false): Promise<StoredRulesConfig> {
  if (inFlight) return inFlight;
  inFlight = doRefresh(force).finally(() => {
    inFlight = null;
  });
  return inFlight;
}

async function doRefresh(force: boolean): Promise<StoredRulesConfig> {
  const current = await getRulesState();
  const now = Date.now();
  // Локально импортированные правила не перетираем авто-обновлением
  // (только явной кнопкой «Проверить обновления» / force=true).
  if (!force && current.source === "local") return current;
  if (!force && current.fetchedAt && now - current.fetchedAt < RULES_TTL_MS) {
    return current;
  }

  const url = await getRulesUrl();
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), FETCH_TIMEOUT_MS);

  try {
    const headers: Record<string, string> = {};
    if (current.source === "remote" && current.etag && current.url === url) {
      headers["If-None-Match"] = current.etag;
    }

    const res = await fetch(url, {
      headers,
      cache: "no-store",
      signal: controller.signal,
    });

    if (res.status === 304 && current.source === "remote") {
      const updated: StoredRulesConfig = { ...current, fetchedAt: now };
      delete updated.error;
      await chrome.storage.local.set({ [RULES_CONFIG_KEY]: updated });
      return updated;
    }

    if (!res.ok) throw new Error(`HTTP ${res.status}`);

    const json = await res.json();
    const config = normalizeRulesConfig(json);
    if (!config) throw new Error("невалидный конфиг правил");

    const etag = res.headers.get("etag");
    const stored: StoredRulesConfig = {
      config,
      source: "remote",
      url,
      fetchedAt: now,
      ...(etag ? { etag } : {}),
    };
    await chrome.storage.local.set({ [RULES_CONFIG_KEY]: stored });
    console.info(
      `[PrintNum:rules] загружено правил: ${config.rules.length} (${url}, ${config.updatedAt ?? "без даты"})`,
    );
    return stored;
  } catch (err) {
    const message = err instanceof Error ? err.message : String(err);
    console.warn(
      `[PrintNum:rules] не удалось обновить правила (${url}): ${message}; используем предыдущие`,
    );
    const fallback: StoredRulesConfig = { ...current, fetchedAt: now, error: message };
    try {
      await chrome.storage.local.set({ [RULES_CONFIG_KEY]: fallback });
    } catch {
      // ignore
    }
    return fallback;
  } finally {
    clearTimeout(timer);
  }
}
