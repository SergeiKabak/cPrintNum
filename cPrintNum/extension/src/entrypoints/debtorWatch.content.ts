/**
 * Проверка должников при выдаче.
 *
 * 1. `pageHook` (MAIN) перехватывает `/api2/giveout/Sessions` и присылает
 *    сюда пары «clientId → номер отправления».
 * 2. На скане отправления (ответ резолвера) приходит код отправления.
 * 3. Если `clientId` этого отправления есть в локальной базе должников
 *    (`chrome.storage.local.debtors`), показываем красную плашку:
 *    «Не оплачено: отправление …».
 *
 * База редактируется в popup (панель «Должники»), здесь только чтение.
 */

declare const chrome: any;

import { AUTO_PRINT_KEY, normalizeAutoPrint } from "@/utils/autoPrintSettings";
import {
  DEFAULT_RULES,
  RULES_CAPTURE_KEY,
  RULES_CAPTURED_KEY,
  RULES_CONFIG_KEY,
  normalizeRulesConfig,
} from "@/utils/ozonRules";
import { readDebtors, type Debtor } from "@/utils/debtors";
import { applyGiveoutGuard } from "@/utils/giveoutGuard";
import { codeMatches } from "@/utils/ozonSessions";
import { removeToast, showToast } from "@/utils/toast";

const MAX_ENTRIES = 3000;
const STATS_KEY = "debtorStats";
const BLOCK_KEY = "debtorBlockGiveout";
/** Блокировать запросы со ШК, которых нет на выдаче (по умолчанию выкл). */
const SCAN_GUARD_KEY = "scanGuard";
/** «Перехват засыла»: блокировать приёмку чужих и печатать QR на приёмке. */
const FOREIGN_GUARD_KEY = "foreignGuard";
const TOAST_MS = 8000;

export default defineContentScript({
  matches: ["https://turbo-pvz.ozon.ru/*"],

  // document_start: bridge из MAIN-мира должен быть готов до запросов страницы.
  runAt: "document_start",

  main(ctx) {
    /** Пары из ответов Ozon: какие отправления относятся к какому клиенту. */
    let sessionOrders: { clientId: string; code: string; clientName?: string }[] = [];
    /** `clientId → clientShortName` из `/giveout/Sessions` (там нет отправлений). */
    const clientNames = new Map<string, string>();
    let debtors: Debtor[] = [];
    /** Блокировать ли кнопку «Выдать», когда клиент сессии в долгу. */
    let blockGiveout = true;
    /** «Перехват засыла» (приёмка): включён по умолчанию. */
    let foreignGuard = true;
    /** Сессия, по которой уже показали предупреждение (чтобы не спамить). */
    let warnedSession = "";
    /** Последний клиент-должник: нужен, чтобы вернуть блокировку после
     *  выключения и включения галки в popup. */
    let lastDebtor: { clientId: string; name?: string } | null = null;

    const loadDebtors = () => {
      readDebtors().then((list) => {
        debtors = list;
      });
    };

    loadDebtors();

    /** Сообщает pageHook текущие настройки (у него нет доступа к chrome.storage). */
    const pushSettings = () => {
      chrome.storage.local.get(
        [
          SCAN_GUARD_KEY,
          FOREIGN_GUARD_KEY,
          AUTO_PRINT_KEY,
          RULES_CONFIG_KEY,
          RULES_CAPTURE_KEY,
        ],
        (stored: any) => {
          foreignGuard = stored?.[FOREIGN_GUARD_KEY] !== false;
          const auto = normalizeAutoPrint(stored?.[AUTO_PRINT_KEY]);
          const rulesConfig =
            normalizeRulesConfig(stored?.[RULES_CONFIG_KEY]?.config) ?? DEFAULT_RULES;
          window.postMessage(
            {
              source: "PrintNum",
              type: "SETTINGS",
              payload: {
                scanGuard: stored?.[SCAN_GUARD_KEY] === true,
                foreignGuard,
                receiveUrl: auto.receiveUrl,
                receiveAddressPath: auto.receiveAddressPath,
                receiveQrPath: auto.receiveQrPath,
                rules: rulesConfig.rules,
                capture: stored?.[RULES_CAPTURE_KEY] === true,
              },
            },
            location.origin,
          );
        },
      );
    };

    // Попросить background обновить правила (если кэш устарел — сходит в сеть).
    // Хранилище изменится → onStorageChanged → pushSettings → pageHook.
    const requestRulesRefresh = () => {
      try {
        if (!chrome?.runtime?.id) return;
        chrome.runtime.sendMessage({ action: "rulesRefresh" }, () => {
          void chrome.runtime.lastError;
        });
      } catch {
        // контекст расширения невалиден
      }
    };

    chrome.storage.local.get([BLOCK_KEY], (stored: any) => {
      if (typeof stored?.[BLOCK_KEY] === "boolean") blockGiveout = stored[BLOCK_KEY];
      else blockGiveout = true;
      pushSettings();
      requestRulesRefresh();
    });

    const onStorageChanged = (changes: any, area: string) => {
      if (area !== "local") return;
      if (changes?.debtors) loadDebtors();
      if (
        changes?.[SCAN_GUARD_KEY] ||
        changes?.[FOREIGN_GUARD_KEY] ||
        changes?.[AUTO_PRINT_KEY] ||
        changes?.[RULES_CONFIG_KEY] ||
        changes?.[RULES_CAPTURE_KEY]
      ) {
        pushSettings();
      }
      if (changes?.[BLOCK_KEY] && typeof changes[BLOCK_KEY].newValue === "boolean") {
        blockGiveout = changes[BLOCK_KEY].newValue;
        if (!blockGiveout) {
          applyGiveoutGuard(null);
        } else if (lastDebtor) {
          // Галку вернули, а предметы уже выбраны — блокируем снова.
          applyGiveoutGuard(lastDebtor);
        }
      }
    };

    chrome.storage.onChanged.addListener(onStorageChanged);
    ctx.onInvalidated(() => {
      try {
        chrome.storage.onChanged.removeListener(onStorageChanged);
      } catch {
        // контекст уже невалиден
      }
    });

    const rememberSessions = (
      pairs: { clientId: string; code: string; clientName?: string }[],
      clients: { clientId: string; clientName?: string }[] = [],
    ) => {
      for (const c of clients) {
        if (c.clientName) clientNames.set(c.clientId, c.clientName);
      }

      if (pairs.length) sessionOrders = pairs.slice(-MAX_ENTRIES);

      // Диагностика для popup: сколько связок «клиент ↔ отправление» поймали.
      try {
        chrome.storage.local.set({
          [STATS_KEY]: {
            pairs: sessionOrders.length,
            clients: clientNames.size,
            at: Date.now(),
          },
        });
      } catch {
        // storage может быть недоступен при выгрузке расширения
      }

      if (!pairs.length) return;

      const byClient = new Map<string, number>();
      for (const { clientId } of sessionOrders) {
        byClient.set(clientId, (byClient.get(clientId) ?? 0) + 1);
      }

      const hits = debtors.filter((d) => byClient.has(d.clientId));
      if (hits.length) {
        console.info(
          `[PrintNum:debt] в сессиях выдачи должники: ${hits.map((d) => d.clientId).join(", ")}`,
        );
      }
    };

    /** Проверка скана: находим clientId по номеру отправления. */
    const checkScan = (code: string) => {
      if (!code) return;

      const matchedClients = new Set<string>();
      for (const entry of sessionOrders) {
        if (codeMatches(code, entry.code)) matchedClients.add(entry.clientId);
      }

      if (!matchedClients.size) return;

      const debtor = debtors.find((d) => matchedClients.has(d.clientId));
      if (!debtor) return;

      const display = debtor.name || clientNames.get(debtor.clientId) || "";
      const who = display ? `${display} (${debtor.clientId})` : debtor.clientId;
      showToast(`Не оплачено!\n${who}\nОтправление: ${code}`, "err", TOAST_MS);
      console.info(`[PrintNum:debt] должник ${who}, отправление ${code}`);
    };

    /**
     * Решение по клиенту сессии выдачи: должник → блокируем кнопку «Выдать»
     * и показываем плашку с именем из Ozon (`shortName`).
     */
    const evaluateGiveout = (input: {
      clientId: string;
      sessionId?: string;
      clientName?: string;
      /** Снимать блокировку, если клиент не должник (только явный ввод кода). */
      allowClear?: boolean;
    }) => {
      const { clientId } = input;
      if (!clientId) return;

      const debtor = debtors.find((d) => d.clientId === clientId);
      if (!debtor) {
        // Блокировку снимаем только по явному вводу кода другого клиента:
        // фоновые ответы API не должны «разблокировать» должника случайно.
        if (input.allowClear) {
          lastDebtor = null;
          applyGiveoutGuard(null);
          warnedSession = "";
        }
        return;
      }

      const ozonName = input.clientName?.trim() || clientNames.get(clientId) || debtor.name || "";
      const who = ozonName ? `${ozonName} (${clientId})` : clientId;
      const clientKey = input.sessionId || clientId;

      lastDebtor = { clientId, name: ozonName || clientId };
      if (blockGiveout) applyGiveoutGuard(lastDebtor);

      if (warnedSession !== clientKey) {
        warnedSession = clientKey;
        // Висит, пока оператор не закроет крестиком (ms = 0).
        showToast(
          `Не оплачено!\nКлиент: ${who}\nВыдача заблокирована — закройте плашку крестиком, когда разберётесь`,
          "err",
          0,
        );
        console.info(`[PrintNum:debt] должник ${who}, сессия ${input.sessionId || "—"}`);
      }
    };

    /**
     * Код выдачи Ozon — `<clientId>*<NNNN>` (например, `89367626*0328`).
     * Проверяем прямо в поле сканера: блокировка включается до ответа API.
     */
    const GIVEOUT_CODE_RE = /^(\d{3,})\s*\*\s*\d{1,6}$/;

    const onScanInput = (event: Event) => {
      const el = event.target as HTMLInputElement | null;
      if (!el || el.tagName !== "INPUT") return;
      const value = (el.value || "").trim();
      if (!value.includes("*")) return;
      const m = value.match(GIVEOUT_CODE_RE);
      if (!m?.[1]) return;
      evaluateGiveout({ clientId: m[1], allowClear: true });
    };

    document.addEventListener("input", onScanInput, true);
    ctx.onInvalidated(() => document.removeEventListener("input", onScanInput, true));

    // ---- сообщения из pageHook (MAIN world) ----
    ctx.addEventListener(window, "message", (event: MessageEvent) => {
      if (event.source !== window) return;
      if (event.origin !== location.origin) return;

      const data = event.data;
      if (!data || data.source !== "PrintNum") return;

      if (data.type === "SETTINGS_REQUEST") {
        pushSettings();
        return;
      }

      if (data.type === "SESSIONS") {
        const pairs = Array.isArray(data.payload?.orders) ? data.payload.orders : [];
        const clients = Array.isArray(data.payload?.clients) ? data.payload.clients : [];

        rememberSessions(
          pairs.filter(
            (p: any) => p && typeof p.clientId === "string" && typeof p.code === "string",
          ),
          clients.filter((c: any) => c && typeof c.clientId === "string"),
        );
        return;
      }

      if (data.type === "GIVEOUT") {
        const payload = data.payload ?? {};
        evaluateGiveout({
          clientId: typeof payload.clientId === "string" ? payload.clientId : "",
          sessionId: typeof payload.sessionId === "string" ? payload.sessionId : "",
          clientName: typeof payload.clientName === "string" ? payload.clientName : "",
        });
        return;
      }

      if (data.type === "FOREIGN_OK") {
        // Проверка пройдена — снимаем плашку предыдущего заблокированного скана.
        const el = document.getElementById("__printnum_toast");
        if (el?.textContent?.includes("Перехват засыла")) removeToast();
        return;
      }

      if (data.type === "FOREIGN_BLOCKED") {
        const destination =
          typeof data.payload?.destination === "string" ? data.payload.destination : "другой ПВЗ";
        const own = typeof data.payload?.pvz === "string" ? data.payload.pvz : "";
        showToast(
          `Перехват засыла\nОтправление предназначено для: ${destination}` +
            (own ? `\nВаш ПВЗ: ${own}` : "") +
            `\nЗапрос в Ozon не отправлен`,
          "err",
          0,
        );
        console.info(`[PrintNum:foreign] перехват засыла: назначение ${destination}`);
        return;
      }

      if (data.type === "SCAN_BLOCKED") {
        const code = typeof data.payload?.code === "string" ? data.payload.code : "";
        if (!code) return;
        showToast(`ШК не найден на выдаче\nКод: ${code}\nЗапрос в Ozon не отправлен`, "warn", 0);
        console.info(`[PrintNum:scan] заблокирован запрос со ШК ${code}`);
        return;
      }

      if (data.type === "CAPTURE") {
        const p = data.payload;
        if (!p || typeof p.url !== "string" || typeof p.json !== "string") return;
        try {
          const item = {
            url: p.url.slice(0, 512),
            at: typeof p.at === "number" ? p.at : Date.now(),
            json: p.json.slice(0, 60000),
          };
          chrome.storage.local.get([RULES_CAPTURED_KEY], (stored: any) => {
            const list = Array.isArray(stored?.[RULES_CAPTURED_KEY])
              ? stored[RULES_CAPTURED_KEY]
              : [];
            const next = [
              item,
              ...list.filter((x: any) => !(x?.url === item.url && x?.json === item.json)),
            ].slice(0, 20);
            chrome.storage.local.set({ [RULES_CAPTURED_KEY]: next });
          });
        } catch {
          // ignore
        }
        return;
      }

      if (data.type === "ORDER") {
        const code = data.payload?.code;
        if (typeof code === "string") checkScan(code.trim());
      }
    });
  },
});
