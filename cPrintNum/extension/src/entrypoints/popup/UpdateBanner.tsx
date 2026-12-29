/**
 * Баннер новой версии расширения + ручная проверка обновлений.
 *
 * Автообновление выполняется через локальную службу PrintNum: она скачивает
 * printnum-extension-*.zip и заменяет файлы текущего распакованного расширения
 * (через helper update-extension.ps1). Для Chrome Web Store обновление ставит
 * сам браузер; там автообновление через службу не используется.
 */

declare const chrome: any;

import { useEffect, useState } from "preact/hooks";
import { Download, RefreshCw } from "lucide-preact";
import { UPDATE_INFO_KEY, type UpdateInfo } from "@/utils/updateCheck";

const FALLBACK_RELEASE_URL = "https://github.com/SergeiKabak/cPrintNum/releases/latest";

export default function UpdateBanner() {
  const [info, setInfo] = useState<UpdateInfo | null>(null);
  const [checking, setChecking] = useState(false);
  const [justChecked, setJustChecked] = useState(false);
  const [applying, setApplying] = useState(false);
  const [applied, setApplied] = useState(false);
  const [applyError, setApplyError] = useState<string | null>(null);

  useEffect(() => {
    let alive = true;

    try {
      chrome.storage.local.get([UPDATE_INFO_KEY], (result: any) => {
        if (alive && result?.[UPDATE_INFO_KEY]) setInfo(result[UPDATE_INFO_KEY]);
      });
    } catch {
      // storage недоступен
    }

    const onChanged = (changes: any, area: string) => {
      if (area !== "local" || !changes?.[UPDATE_INFO_KEY]) return;
      setInfo(changes[UPDATE_INFO_KEY].newValue ?? null);
    };
    try {
      chrome.storage.onChanged.addListener(onChanged);
    } catch {
      // ignore
    }

    // При открытии popup проверяем через фон (TTL не даст дёргать сеть часто).
    try {
      chrome.runtime.sendMessage({ action: "checkUpdate", force: false }, (response: any) => {
        void chrome.runtime.lastError;
        if (alive && response?.info) setInfo(response.info);
      });
    } catch {
      // ignore
    }

    return () => {
      alive = false;
      try {
        chrome.storage.onChanged.removeListener(onChanged);
      } catch {
        // ignore
      }
    };
  }, []);

  const requestCheck = (force: boolean) => {
    setChecking(true);
    try {
      chrome.runtime.sendMessage({ action: "checkUpdate", force }, (response: any) => {
        void chrome.runtime.lastError;
        setChecking(false);
        if (force) setJustChecked(true);
        if (response?.info) setInfo(response.info);
      });
    } catch {
      setChecking(false);
    }
  };

  const openDownload = () => {
    const url = info?.downloadUrl || info?.releaseUrl || FALLBACK_RELEASE_URL;
    try {
      chrome.tabs.create({ url });
    } catch {
      window.open(url, "_blank", "noopener,noreferrer");
    }
  };

  const applyUpdate = () => {
    setApplying(true);
    setApplyError(null);
    setApplied(false);
    try {
      chrome.runtime.sendMessage({ action: "applyUpdate" }, (response: any) => {
        void chrome.runtime.lastError;
        setApplying(false);
        if (response?.ok) {
          setApplied(true);
        } else {
          setApplyError(response?.error || "Не удалось обновить расширение");
        }
      });
    } catch (err) {
      setApplying(false);
      setApplyError(String(err));
    }
  };

  if (info?.available) {
    return (
      <div className="flex flex-col gap-2 rounded-xl border border-amber-500/30 bg-amber-500/10 p-3">
        <div className="flex items-start gap-2">
          <Download class="h-4 w-4 text-amber-600 dark:text-amber-400 shrink-0 mt-0.5" />
          <div className="flex flex-col gap-0.5 min-w-0">
            <span className="text-sm font-bold tracking-tight text-amber-700 dark:text-amber-300">
              Доступна версия {info.latest}
            </span>
            <span className="text-[10px] leading-snug text-amber-700/80 dark:text-amber-300/80">
              Установлена {info.current}
              {info.notes ? ` · ${info.notes}` : ""}
            </span>
          </div>
        </div>
        <div className="flex items-center gap-2">
          <button
            type="button"
            onClick={applyUpdate}
            disabled={applying || applied}
            className="h-8 flex-1 rounded-md bg-amber-600 px-3 text-xs font-semibold text-white hover:bg-amber-700 disabled:opacity-60 focus:outline-none focus:ring-2 focus:ring-ring"
          >
            {applying
              ? "Обновляю файлы…"
              : applied
                ? "Готово, перезагружаю…"
                : "Обновить автоматически"}
          </button>
          <button
            type="button"
            onClick={openDownload}
            className="h-8 rounded-md border border-amber-500/40 px-2.5 text-xs text-amber-700 dark:text-amber-300 hover:bg-amber-500/10"
            title="Скачать архив или установщик вручную"
          >
            Вручную
          </button>
          <button
            type="button"
            onClick={() => requestCheck(true)}
            disabled={checking || applying}
            className="h-8 rounded-md border border-amber-500/40 px-2.5 text-xs text-amber-700 dark:text-amber-300 hover:bg-amber-500/10 disabled:opacity-50"
          >
            {checking ? "…" : "Проверить"}
          </button>
        </div>
        {(applyError || info.applyError) && (
          <div className="text-[10px] leading-snug text-red-700 dark:text-red-400">
            Автообновление не удалось: {applyError || info.applyError}. Скачайте архив вручную или
            обновите через планировщик/службу.
          </div>
        )}
      </div>
    );
  }

  const current = info?.current || "";
  return (
    <div className="flex items-center justify-between gap-2 px-1 text-[10px] text-muted-foreground select-none">
      <span>
        Версия {current || "…"}
        {info?.error
          ? " · сервер обновлений недоступен"
          : justChecked && !checking
            ? " · обновлений нет"
            : ""}
      </span>
      <button
        type="button"
        onClick={() => requestCheck(true)}
        disabled={checking}
        className="inline-flex items-center gap-1 underline hover:text-foreground disabled:opacity-50"
      >
        <RefreshCw class={`h-3 w-3 ${checking ? "animate-spin" : ""}`} />
        {checking ? "Проверяю…" : "Проверить обновления"}
      </button>
    </div>
  );
}
