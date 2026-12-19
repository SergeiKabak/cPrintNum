/**
 * Панель «Правила перехвата Ozon» в popup.
 *
 * Показывает активный конфиг (`chrome.storage.local.rulesConfig`), позволяет:
 * - запросить обновление `rules.json` (GitHub Pages / свой rulesUrl);
 * - импортировать JSON правил из файла/вставки (source: "local");
 * - сбросить к встроенным `DEFAULT_RULES`;
 * - проверить URL + JSON ответа через активные правила (песочница).
 */

declare const chrome: any;

import { useEffect, useState } from "preact/hooks";
import {
  CircleAlert,
  CircleCheck,
  FileJson,
  Play,
  RefreshCw,
  RotateCcw,
  Settings2,
} from "lucide-preact";
import {
  DEFAULT_RULES,
  DEFAULT_RULES_URL,
  RULES_CAPTURE_KEY,
  RULES_CAPTURED_KEY,
  RULES_CONFIG_KEY,
  RULES_URL_KEY,
  normalizeRulesConfig,
  type StoredRulesConfig,
} from "@/utils/ozonRules";
import { useStorageValue } from "@/hooks/useStorageValue";
import {
  isInterestingUrl,
  parsePlacement,
  type ReceiveExtractionConfig,
} from "@/utils/ozonPlacements";
import { AUTO_PRINT_KEY, normalizeAutoPrint } from "@/utils/autoPrintSettings";

const SOURCE_LABEL: Record<string, string> = {
  builtin: "встроенные",
  remote: "rules.json (сеть)",
  local: "локальный импорт",
};

export default function RulesPanel() {
  const [stored, setStored] = useState<StoredRulesConfig | null>(null);
  const [customUrl, setCustomUrl] = useState("");
  const [importText, setImportText] = useState("");
  const [message, setMessage] = useState("");
  const [busy, setBusy] = useState(false);

  const [testUrl, setTestUrl] = useState("");
  const [testJson, setTestJson] = useState("");
  const [testResult, setTestResult] = useState("");
  const [captured, setCaptured] = useState<{ url: string; at: number; json: string }[]>([]);
  const [captureEnabled, setCaptureEnabled] = useStorageValue<boolean>(RULES_CAPTURE_KEY, false);

  useEffect(() => {
    const load = () => {
      chrome.storage.local.get([RULES_CONFIG_KEY, RULES_URL_KEY, RULES_CAPTURED_KEY], (r: any) => {
        setStored(r?.[RULES_CONFIG_KEY] ?? null);
        setCustomUrl(typeof r?.[RULES_URL_KEY] === "string" ? r[RULES_URL_KEY] : "");
        setCaptured(Array.isArray(r?.[RULES_CAPTURED_KEY]) ? r[RULES_CAPTURED_KEY] : []);
      });
    };
    load();
    const onChanged = (changes: any, area: string) => {
      if (area !== "local") return;
      if (changes?.[RULES_CONFIG_KEY] || changes?.[RULES_URL_KEY] || changes?.[RULES_CAPTURED_KEY])
        load();
    };
    chrome.storage.onChanged.addListener(onChanged);
    return () => chrome.storage.onChanged.removeListener(onChanged);
  }, []);

  const refresh = (force: boolean) => {
    setBusy(true);
    setMessage("Обновляю…");
    try {
      chrome.runtime.sendMessage({ action: "rulesRefresh", force }, (res: any) => {
        void chrome.runtime.lastError;
        setBusy(false);
        if (!res) {
          setMessage("Нет ответа от background");
          return;
        }
        if (res.error) {
          setMessage(`Ошибка: ${res.error}`);
          return;
        }
        setMessage(`Активных правил: ${res.rules} (${SOURCE_LABEL[res.source] ?? res.source})`);
      });
    } catch (err) {
      setBusy(false);
      setMessage(String(err));
    }
  };

  const applyImport = (text: string) => {
    try {
      const parsed = JSON.parse(text);
      const config = normalizeRulesConfig(parsed);
      if (!config) {
        setMessage("Невалидный JSON правил: нет ни одного корректного правила");
        return;
      }
      chrome.storage.local.set({
        [RULES_CONFIG_KEY]: {
          config,
          source: "local",
          fetchedAt: Date.now(),
        } satisfies StoredRulesConfig,
      });
      setMessage(`Применено локально: ${config.rules.length} правил`);
    } catch (err) {
      setMessage(`JSON: ${err instanceof Error ? err.message : String(err)}`);
    }
  };

  const resetToBuiltin = () => {
    chrome.storage.local.set({
      [RULES_CONFIG_KEY]: {
        config: DEFAULT_RULES,
        source: "builtin",
        fetchedAt: 0,
      } satisfies StoredRulesConfig,
    });
    setMessage("Сброшено к встроенным правилам");
  };

  const saveCustomUrl = (value: string) => {
    setCustomUrl(value);
    chrome.storage.local.set({ [RULES_URL_KEY]: value.trim() });
  };

  const runSandbox = () => {
    let data: unknown;
    try {
      data = JSON.parse(testJson);
    } catch (err) {
      setTestResult(`JSON ошибка: ${err instanceof Error ? err.message : String(err)}`);
      return;
    }

    chrome.storage.local.get([AUTO_PRINT_KEY], (r: any) => {
      const auto = normalizeAutoPrint(r?.[AUTO_PRINT_KEY]);
      const receive: ReceiveExtractionConfig = {
        receiveUrl: auto.receiveUrl,
        receiveAddressPath: auto.receiveAddressPath,
        receiveQrPath: auto.receiveQrPath,
      };
      const rules = stored?.config?.rules ?? DEFAULT_RULES.rules;
      const interesting = isInterestingUrl(testUrl, receive, rules);
      const placement = parsePlacement(testUrl, data, "xhr", receive, rules);
      setTestResult(
        placement
          ? `URL подходит: ${interesting ? "да" : "нет"}\nРаспознано: ${JSON.stringify(placement, null, 2)}`
          : `URL подходит: ${interesting ? "да" : "нет"}\nНе распознано (null)`,
      );
    });
  };

  const rulesCount = stored?.config?.rules?.length ?? DEFAULT_RULES.rules.length;
  const source = stored?.source ?? "builtin";
  const updatedAt = stored?.config?.updatedAt;

  return (
    <div className="w-full rounded-xl border bg-card text-card-foreground shadow-sm overflow-hidden">
      <div className="px-3 py-2.5 bg-muted/30 border-b border-border flex items-center gap-2 select-none">
        <Settings2 class="h-4 w-4 text-sky-600 dark:text-sky-500 shrink-0" />
        <span className="text-sm font-bold tracking-tight flex-1 truncate leading-none">
          Правила перехвата Ozon
        </span>
      </div>

      <div className="p-4 flex flex-col gap-3">
        {/* Статус */}
        <div className="text-[11px] leading-snug text-muted-foreground flex flex-col gap-1">
          <div className="flex items-center gap-2">
            {stored?.error ? (
              <CircleAlert class="h-3.5 w-3.5 text-amber-600 dark:text-amber-400 shrink-0" />
            ) : (
              <CircleCheck class="h-3.5 w-3.5 text-emerald-600 dark:text-emerald-400 shrink-0" />
            )}
            <span>
              Источник: <b>{SOURCE_LABEL[source] ?? source}</b> · правил: <b>{rulesCount}</b>
              {updatedAt ? ` · от ${updatedAt}` : ""}
            </span>
          </div>
          {stored?.fetchedAt ? (
            <span>Обновлено: {new Date(stored.fetchedAt).toLocaleString()}</span>
          ) : null}
          {stored?.error ? (
            <span className="text-amber-700 dark:text-amber-300">Ошибка: {stored.error}</span>
          ) : null}
        </div>

        {/* URL правил */}
        <label className="flex flex-col gap-1">
          <span className="text-[11px] font-medium text-muted-foreground">
            URL rules.json (пусто — {DEFAULT_RULES_URL})
          </span>
          <div className="flex gap-1.5">
            <input
              type="text"
              value={customUrl}
              placeholder={DEFAULT_RULES_URL}
              onInput={(e) => saveCustomUrl((e.target as HTMLInputElement).value)}
              className="h-7 flex-1 rounded-md border border-border bg-background px-2 text-[11px] outline-none focus:ring-2 focus:ring-ring"
            />
            <button
              type="button"
              disabled={busy}
              onClick={() => refresh(true)}
              className="h-7 px-2 rounded-md border border-border bg-background hover:bg-muted text-[11px] flex items-center gap-1 disabled:opacity-50"
            >
              <RefreshCw class="h-3 w-3" />
              Проверить
            </button>
          </div>
        </label>

        {/* Импорт / сброс */}
        <div className="flex flex-col gap-1.5 rounded-lg border border-border bg-muted/20 p-3">
          <span className="text-[11px] font-medium text-muted-foreground flex items-center gap-1">
            <FileJson class="h-3.5 w-3.5" /> Импорт правил (JSON)
          </span>
          <textarea
            value={importText}
            onChange={(e) => setImportText((e.target as HTMLTextAreaElement).value)}
            rows={4}
            placeholder='{"schema":1,"rules":[{...}]}'
            className="w-full rounded-md border border-border bg-background px-2 py-1 text-[10px] font-mono outline-none focus:ring-2 focus:ring-ring resize-y"
          />
          <div className="flex gap-1.5 flex-wrap">
            <input
              type="file"
              accept=".json,application/json"
              onChange={async (e) => {
                const file = (e.target as HTMLInputElement).files?.[0];
                if (!file) return;
                const text = await file.text();
                setImportText(text);
              }}
              className="text-[10px] max-w-full"
            />
            <button
              type="button"
              onClick={() => applyImport(importText)}
              className="h-7 px-2 rounded-md border border-border bg-background hover:bg-muted text-[11px]"
            >
              Применить JSON
            </button>
            <button
              type="button"
              onClick={resetToBuiltin}
              className="h-7 px-2 rounded-md border border-border bg-background hover:bg-muted text-[11px] flex items-center gap-1"
            >
              <RotateCcw class="h-3 w-3" />
              Сбросить к встроенным
            </button>
          </div>
          {message && <span className="text-[10px] text-muted-foreground">{message}</span>}
        </div>

        {/* Песочница */}
        <div className="flex flex-col gap-1.5 rounded-lg border border-border bg-muted/20 p-3">
          <span className="text-[11px] font-medium text-muted-foreground flex items-center gap-1">
            <Play class="h-3.5 w-3.5" /> Проверить разбор ответа
          </span>
          <input
            type="text"
            value={testUrl}
            placeholder="URL ответа Ozon (например https://turbo-pvz.ozon.ru/api2/...)"
            onInput={(e) => setTestUrl((e.target as HTMLInputElement).value)}
            className="h-7 w-full rounded-md border border-border bg-background px-2 text-[11px] outline-none focus:ring-2 focus:ring-ring"
          />
          <textarea
            value={testJson}
            onChange={(e) => setTestJson((e.target as HTMLTextAreaElement).value)}
            rows={4}
            placeholder="JSON ответа Ozon"
            className="w-full rounded-md border border-border bg-background px-2 py-1 text-[10px] font-mono outline-none focus:ring-2 focus:ring-ring resize-y"
          />
          <button
            type="button"
            onClick={runSandbox}
            className="self-start h-7 px-2 rounded-md border border-border bg-background hover:bg-muted text-[11px] flex items-center gap-1"
          >
            <Play class="h-3 w-3" /> Разобрать
          </button>
          {testResult && (
            <pre className="text-[10px] leading-snug whitespace-pre-wrap break-all bg-background border border-border rounded-md p-2 max-h-40 overflow-auto">
              {testResult}
            </pre>
          )}
        </div>

        {/* Захват нераспознанных ответов */}
        <div className="flex flex-col gap-1.5 rounded-lg border border-border bg-muted/20 p-3">
          <label className="flex items-center gap-2 cursor-pointer select-none">
            <input
              type="checkbox"
              checked={captureEnabled}
              onChange={(e) => setCaptureEnabled((e.target as HTMLInputElement).checked)}
              className="h-3.5 w-3.5 rounded border-border accent-sky-600"
            />
            <span className="text-[11px] font-medium text-muted-foreground">
              Захват нераспознанных ответов Ozon
            </span>
          </label>
          <span className="text-[10px] leading-snug text-muted-foreground">
            Сохраняет последние 20 ответов `/api2/` и `/p-api/`, которые не подошли ни под одно
            правило. Пригодится, чтобы прислать JSON для добавления нового правила.
          </span>
          <div className="flex items-center gap-1.5 flex-wrap">
            <span className="text-[10px] text-muted-foreground">Захвачено: {captured.length}</span>
            <button
              type="button"
              disabled={!captured.length}
              onClick={() => {
                const blob = new Blob([JSON.stringify(captured, null, 2)], {
                  type: "application/json",
                });
                const url = URL.createObjectURL(blob);
                const a = document.createElement("a");
                a.href = url;
                a.download = `printnum-captured-${new Date()
                  .toISOString()
                  .replace(/[:.]/g, "-")}.json`;
                a.click();
                setTimeout(() => URL.revokeObjectURL(url), 1000);
              }}
              className="h-7 px-2 rounded-md border border-border bg-background hover:bg-muted text-[11px] disabled:opacity-50"
            >
              Скачать JSON
            </button>
            <button
              type="button"
              disabled={!captured.length}
              onClick={() => chrome.storage.local.set({ [RULES_CAPTURED_KEY]: [] })}
              className="h-7 px-2 rounded-md border border-border bg-background hover:bg-muted text-[11px] disabled:opacity-50"
            >
              Очистить
            </button>
          </div>
          {captured.length > 0 && (
            <div className="max-h-28 overflow-auto text-[10px] text-muted-foreground flex flex-col gap-0.5">
              {captured.slice(0, 20).map((c, i) => (
                <div key={i} className="truncate" title={c.url}>
                  {new Date(c.at).toLocaleTimeString()} ·{" "}
                  {c.url.replace("https://turbo-pvz.ozon.ru", "")}
                </div>
              ))}
            </div>
          )}
        </div>
      </div>
    </div>
  );
}
