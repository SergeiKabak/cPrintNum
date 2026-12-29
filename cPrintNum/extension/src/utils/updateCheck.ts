/**
 * Проверка обновлений расширения через статический latest.json на GitHub Pages.
 *
 * Расширение, установленное распаковкой (не из Chrome Web Store), не может
 * обновить само себя. Поэтому фон проверяет `latest.json`, кладёт результат
 * в storage, ставит бейдж на иконку, а popup показывает баннер с кнопкой
 * скачивания/открытия релиза.
 *
 * Модуль используется в background и popup (chrome API).
 */

declare const chrome: any;

export const UPDATE_INFO_KEY = "updateInfo";
export const UPDATE_URL_KEY = "updateUrl";
export const DEFAULT_UPDATE_URL = "https://sergeikabak.github.io/cPrintNum/latest.json";
/** Как часто перепроверять latest.json (мс). */
export const UPDATE_CHECK_TTL_MS = 6 * 60 * 60 * 1000;

const FETCH_TIMEOUT_MS = 5000;

export type UpdateInfo = {
  current: string;
  latest: string;
  available: boolean;
  releaseUrl?: string;
  downloadUrl?: string;
  /** Прямая ссылка на printnum-extension-<ver>.zip (manifest.json в корне). */
  extensionZipUrl?: string;
  notes?: string;
  checkedAt: number;
  error?: string;
  /** Ошибка последней попытки автоустановки (если она была). */
  applyError?: string;
  /** Версия, файлы которой уже успешно заменены (защита от повторного цикла). */
  appliedVersion?: string;
};

function cleanUrl(value: unknown): string | undefined {
  if (typeof value !== "string") return undefined;
  const url = value.trim();
  return /^https?:\/\//i.test(url) ? url.slice(0, 512) : undefined;
}

function cleanText(value: unknown, max = 500): string | undefined {
  if (typeof value !== "string") return undefined;
  const text = value.trim();
  return text ? text.slice(0, max) : undefined;
}

/** Сравнивает версии `1.2.3` и `1.2.3-exp.1` (semver-подобно). */
export function compareVersions(a: string, b: string): number {
  const parse = (v: string) => {
    const m = /^v?(\d+)(?:\.(\d+))?(?:\.(\d+))?(?:[-._]?(.*))?$/i.exec(v.trim());
    const nums = m ? [Number(m[1]), Number(m[2] ?? 0), Number(m[3] ?? 0)] : [0, 0, 0];
    const preText = (m?.[4] ?? "").trim();
    const pre = preText ? preText.split(/[.-]/).filter(Boolean) : [];
    return { nums, pre };
  };

  const pa = parse(a);
  const pb = parse(b);
  for (let i = 0; i < 3; i++) {
    const diff = (pa.nums[i] ?? 0) - (pb.nums[i] ?? 0);
    if (diff !== 0) return diff > 0 ? 1 : -1;
  }

  // 1.2.3 > 1.2.3-exp.1; обе версии без суффикса равны.
  if (pa.pre.length === 0 && pb.pre.length === 0) return 0;
  if (pa.pre.length === 0) return 1;
  if (pb.pre.length === 0) return -1;

  const len = Math.max(pa.pre.length, pb.pre.length);
  for (let i = 0; i < len; i++) {
    const x = pa.pre[i];
    const y = pb.pre[i];
    if (x === undefined) return -1;
    if (y === undefined) return 1;
    const nx = /^\d+$/.test(x) ? Number(x) : NaN;
    const ny = /^\d+$/.test(y) ? Number(y) : NaN;
    if (!Number.isNaN(nx) && !Number.isNaN(ny)) {
      if (nx !== ny) return nx > ny ? 1 : -1;
    } else if (!Number.isNaN(nx)) {
      return -1; // числовой идентификатор ниже буквенного
    } else if (!Number.isNaN(ny)) {
      return 1;
    } else if (x !== y) {
      return x > y ? 1 : -1;
    }
  }
  return 0;
}

export function isNewerVersion(latest: string, current: string): boolean {
  return compareVersions(latest, current) > 0;
}

export function getCurrentVersion(): string {
  try {
    const manifest = chrome?.runtime?.getManifest?.();
    return String(manifest?.version_name || manifest?.version || "0.0.0");
  } catch {
    return "0.0.0";
  }
}

export async function getUpdateInfo(): Promise<UpdateInfo | null> {
  try {
    const stored = await chrome.storage.local.get([UPDATE_INFO_KEY]);
    const info = stored?.[UPDATE_INFO_KEY] as UpdateInfo | undefined;
    if (info && typeof info === "object" && typeof info.current === "string") return info;
  } catch {
    // storage недоступен — считаем, что сведений нет
  }
  return null;
}

async function getUpdateUrl(): Promise<string> {
  try {
    const stored = await chrome.storage.local.get([UPDATE_URL_KEY]);
    const custom = stored?.[UPDATE_URL_KEY];
    if (typeof custom === "string" && /^https?:\/\//i.test(custom.trim())) {
      return custom.trim().slice(0, 512);
    }
  } catch {
    // ignore
  }
  return DEFAULT_UPDATE_URL;
}

/**
 * Проверяет latest.json. Без `force` не чаще раза в TTL.
 * При ошибке сети возвращает прошлое состояние (чтобы баннер не пропал).
 */
export async function checkForUpdate(force = false): Promise<UpdateInfo> {
  const current = getCurrentVersion();
  const stored = await getUpdateInfo();
  const now = Date.now();

  if (
    !force &&
    stored &&
    stored.current === current &&
    now - stored.checkedAt < UPDATE_CHECK_TTL_MS
  ) {
    return stored;
  }

  const url = await getUpdateUrl();
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), FETCH_TIMEOUT_MS);

  try {
    const res = await fetch(url, {
      headers: { "Cache-Control": "no-cache" },
      cache: "no-store",
      signal: controller.signal,
    });
    if (!res.ok) throw new Error(`HTTP ${res.status}`);

    const json = (await res.json()) as Record<string, unknown>;
    const latest = cleanText(json?.version, 32)?.replace(/^v/i, "");
    if (!latest || !/^\d+(?:\.\d+){1,2}/.test(latest)) {
      throw new Error("некорректный latest.json");
    }

    const safeLatest = /^[0-9A-Za-z][0-9A-Za-z._-]{0,63}$/.test(latest);
    const derivedZip = safeLatest
      ? `https://github.com/SergeiKabak/cPrintNum/releases/download/v${latest}/printnum-extension-${latest}.zip`
      : undefined;
    const extensionZipUrl = cleanUrl(json?.extensionZipUrl) || derivedZip;

    // Если файлы этой версии уже успешно заменены (appliedVersion), не
    // предлагаем и не запускаем установку повторно до появления новой версии.
    const alreadyApplied = stored?.appliedVersion === latest ? latest : undefined;
    const available = isNewerVersion(latest, current) && !alreadyApplied;
    const info: UpdateInfo = {
      current,
      latest,
      available,
      ...(cleanUrl(json?.releaseUrl) ? { releaseUrl: cleanUrl(json?.releaseUrl) } : {}),
      ...(cleanUrl(json?.downloadUrl) ? { downloadUrl: cleanUrl(json?.downloadUrl) } : {}),
      ...(extensionZipUrl ? { extensionZipUrl } : {}),
      ...(cleanText(json?.notes) ? { notes: cleanText(json?.notes) } : {}),
      ...(alreadyApplied ? { appliedVersion: alreadyApplied } : {}),
      checkedAt: now,
    };
    await chrome.storage.local.set({ [UPDATE_INFO_KEY]: info });
    return info;
  } catch (error) {
    const message = error instanceof Error ? error.message : String(error);
    // Не сохраняем ошибку поверх удачной проверки бессрочно: TTL всё равно
    // заставит перепроверить позже, но само уведомление об обновлении не теряем.
    const info: UpdateInfo = {
      ...(stored ?? {}),
      current,
      latest: stored?.latest ?? current,
      available: stored?.current === current ? !!stored?.available : false,
      checkedAt: now,
      error: message.slice(0, 200),
    };
    await chrome.storage.local.set({ [UPDATE_INFO_KEY]: info });
    return info;
  } finally {
    clearTimeout(timer);
  }
}

/** Бейдж «NEW» на иконке расширения, если есть обновление. */
export function applyUpdateBadge(info: UpdateInfo | null): void {
  try {
    chrome.action?.setBadgeText?.({ text: info?.available ? "NEW" : "" });
    if (info?.available) {
      chrome.action?.setBadgeBackgroundColor?.({ color: "#d97706" });
      chrome.action?.setBadgeTextColor?.({ color: "#ffffff" });
    }
  } catch {
    // бейдж не критичен
  }
}
