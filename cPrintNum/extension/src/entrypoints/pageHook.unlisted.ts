/**
 * MAIN-world hook: перехват запросов и ответов Ozon.
 *
 * Запускается не как обычный content script, а через
 * `chrome.scripting.executeScript({ world: "MAIN" })` из background.
 * Это нужно для Chrome 109 (Windows 7): manifest-ключ
 * `content_scripts[].world` поддерживается только с Chrome 111.
 *
 * # Откуда что берём
 *
 * - **номер ячейки/полки** — из ОТВЕТА (`article.address` в
 *   `Resolver/GetResolveEntity`, `transferSuccess.cell`, `success.cell`);
 * - **штрихкод товара** — из того же ответа резолвера (`article.barcode`),
 *   а если его там нет (полки) — из ТЕЛА ЗАПРОСА (`ii…` уходит в запросе
 *   вместе с размещением).
 *
 * Найденное размещение отправляется в isolated content script через
 * `window.postMessage`, а тот — в background.
 */

import {
  DEFAULT_RECEIVE_EXTRACTION,
  findBarcode,
  isInterestingUrl,
  parsePlacement,
  type Placement,
  type ReceiveExtractionConfig,
} from "@/utils/ozonPlacements";
import { DEFAULT_RULES, normalizeRulesConfig, type OzonRule } from "@/utils/ozonRules";
import {
  POSTINGS_ENDPOINT,
  SEARCH_ENDPOINT,
  SESSIONS_ENDPOINT,
  clientIdFromSearchBody,
  codesInText,
  extractGiveoutCodes,
  extractOrderCodes,
  extractSearchHit,
  extractSessionClients,
  extractSessionOrders,
  extractSessionOrdersFromText,
  extractSessions,
  isOrderCode,
  losesPrecision,
} from "@/utils/ozonSessions";

/** Guard от повторной инъекции (SPA-переходы, повторный executeScript). */
const HOOK_KEY = "__printNumHookV1";

function readJson(xhr: XMLHttpRequest): unknown {
  if (xhr.responseType === "json") return xhr.response;

  if (xhr.responseType === "" || xhr.responseType === "text") {
    return xhr.responseText ? JSON.parse(xhr.responseText) : null;
  }

  // blob/arraybuffer не парсим.
  return null;
}

function requestUrl(input: unknown): string {
  if (typeof input === "string") return input;
  if (input instanceof URL) return input.href;
  if (input && typeof (input as any).url === "string") return (input as any).url;
  return "";
}

/** Тело запроса → строка (для поиска ШК). Нестроковые тела игнорируем. */
function bodyText(body: unknown): string {
  if (typeof body === "string") return body;
  if (body instanceof URLSearchParams) return body.toString();
  return "";
}

/**
 * ШК из тела запроса.
 *
 * Тело — обычно JSON (`{"barcode":"ii…"}`), но может быть и form-urlencoded,
 * поэтому сначала пробуем разобрать JSON, затем — регулярку по строке.
 */
function barcodeFromBody(body: string): string | null {
  if (!body) return null;

  try {
    const found = findBarcode(JSON.parse(body));
    if (found) return found;
  } catch {
    // не JSON — ниже проверка регуляркой
  }

  const m = /ii\d{9,14}/.exec(body);
  return m ? m[0] : null;
}

/**
 * Эмуляция сканера: «печатает» символы в сфокусированное поле и жмёт Enter.
 *
 * Живёт в MAIN world (этот файл инжектится туда), поэтому вызывается из
 * консоли страницы без переключения контекста:
 *
 * ```js
 * PrintNumScan.pick("78060603-0180-1");
 * PrintNumScan.pickList(["ii20391124108", "ii20391124404"], 1500);
 * ```
 *
 * Дальше всё идёт обычным путём Ozon: страница отправляет свой запрос,
 * `pageHook` ловит ответ резолвера и печатает этикетку. То есть это проверка
 * настоящей цепочки, а не подмена HTTP.
 *
 * Если ничего не сфокусировано, события уходят в `document.body` — Ozon такой
 * ввод проигнорирует, поэтому сначала кликните в поле сканирования.
 */
function dispatchKey(target: EventTarget, key: string): void {
  target.dispatchEvent(new KeyboardEvent("keydown", { key, bubbles: true, cancelable: true }));
  target.dispatchEvent(new KeyboardEvent("keyup", { key, bubbles: true, cancelable: true }));
}

/**
 * Синтетические keydown/keyup НЕ вставляют текст в поле (это делает браузер
 * только для доверенных событий). Поэтому для input/textarea дополнительно
 * пишем значение через нативный сеттер и шлём `input` — так это видит React
 * и любой onInput-обработчик Ozon.
 */
function typeIntoField(el: Element | null, text: string): void {
  if (!el) return;

  const isInput = el instanceof HTMLInputElement;
  const isArea = el instanceof HTMLTextAreaElement;
  if (!isInput && !isArea) return;

  const proto = isArea ? HTMLTextAreaElement.prototype : HTMLInputElement.prototype;
  const setter = Object.getOwnPropertyDescriptor(proto, "value")?.set;
  if (!setter) return;

  setter.call(el, (el as HTMLInputElement).value + text);
  el.dispatchEvent(new Event("input", { bubbles: true }));
}

function scanTarget(): EventTarget {
  const active = document.activeElement;
  return active && active !== document.body ? active : document.body;
}

/** Один «скан»: посимвольно + Enter. */
function pick(barcode: string): void {
  if (!barcode) return;

  const target = scanTarget();
  console.info(`[PrintNum:scan] сканирую: ${barcode}`);

  for (const char of barcode) {
    dispatchKey(target, char);
    typeIntoField(document.activeElement, char);
  }

  // Enter — так же, как сканер завершает ввод.
  target.dispatchEvent(
    new KeyboardEvent("keydown", {
      key: "Enter",
      keyCode: 13,
      which: 13,
      bubbles: true,
      cancelable: true,
    }),
  );
  target.dispatchEvent(new KeyboardEvent("keyup", { key: "Enter", bubbles: true }));
}

/** Серия «сканов» с паузой между ними. */
async function pickList(barcodes: string[], delayMs = 1500): Promise<void> {
  for (const code of barcodes) {
    pick(code);
    await new Promise((resolve) => setTimeout(resolve, delayMs));
  }
  console.info(`[PrintNum:scan] отправлено: ${barcodes.length}`);
}

export default defineUnlistedScript({
  main() {
    const w = window as any;
    if (w[HOOK_KEY]) return;
    w[HOOK_KEY] = true;

    const post = (placement: Placement) => {
      window.postMessage(
        { source: "PrintNum", type: "PLACEMENT", payload: placement },
        location.origin,
      );
    };

    /**
     * Отправляет в content script пары «clientId ↔ отправление» и список
     * клиентов (для имени в предупреждении).
     *
     * `/giveout/Sessions` отдаёт только сессии (clientId + clientShortName),
     * без отправлений — поэтому пары ищем в любых ответах giveout/inbound.
     */
    const postSessions = (data: unknown, rawText?: string) => {
      let orders = extractSessionOrders(data);
      const clients = extractSessionClients(data);

      // `clientId` — длинное число: JSON.parse округляет его (2^53).
      // Если точность потеряна, разбираем сырой текст ответа.
      if (rawText && orders.some((o) => losesPrecision(o.clientId))) {
        const precise = extractSessionOrdersFromText(rawText);
        if (precise.length) orders = precise;
      }

      // sessionId → clientId: связка для Postings
      for (const info of extractSessions(data)) {
        sessionClients.set(info.sessionId, {
          clientId: info.clientId,
          ...(info.clientName ? { clientName: info.clientName } : {}),
        });

        const pending = pendingBySession.get(info.sessionId);
        if (pending) {
          pendingBySession.delete(info.sessionId);
          postSessionPairs(info.sessionId, pending);
        }
      }

      if (!orders.length && !clients.length) return;

      window.postMessage(
        { source: "PrintNum", type: "SESSIONS", payload: { orders, clients } },
        location.origin,
      );
    };

    /**
     * `sessionId → clientId` из `/giveout/Sessions`.
     *
     * Самые важные данные для должников: `Sessions` знает клиента сессии,
     * `Postings?sessionId=…` — отправления этой сессии.
     */
    const sessionClients = new Map<string, { clientId: string; clientName?: string }>();
    /** Отправления, пришедшие раньше, чем клиент сессии. */
    const pendingBySession = new Map<string, string[]>();

    /**
     * `sessionId → коды, доступные к выдаче` (Postings с pvzState=ReadyToGiveout).
     * По этому списку блокируются запросы со ШК, которого нет на выдаче.
     */
    const giveoutCodes = new Map<string, Set<string>>();

    /**
     * Блокировать ли запросы со ШК, которых нет на выдаче. По умолчанию ВЫКЛ:
     * резолвер — это же путь печати этикеток, и блокировка ломала печать
     * товаров не «на выдаче» (InRoute/хранение). Включается галкой в popup.
     */
    let scanGuardEnabled = false;

    /**
     * Блокировка приёмки чужих отправлений: перед запросом приёмки
     * (ReceiveByScan/ReceiveByScanV2) узнаём `destinationPlaceName`
     * (Entity/Find → full-info) и сравниваем с названием текущего ПВЗ
     * (`/api2/stores/current` → store.name).
     */
    let foreignGuardEnabled = true;
    /** Название ПВЗ, напр. «МИНСК_89» (из stores/current). */
    let pvzName = "";
    /** Последний увиденный Bearer-токен: свои запросы к API делаем с ним. */
    let authToken = "";
    /** Тело последнего select-v2 (нужно, чтобы самим обновить токен при 401). */
    let selectBody = "";

    /**
     * `ШК → номер отправления` (entity.name из Entity/Find). Нужен как
     * fallback для QR на приёмке, если в самом ответе ReceiveByScan(V2)
     * нет `label`/`barcode`.
     */
    const scanNames = new Map<string, string>();

    /** Настраиваемые URL приёмки и JSON-пути к номеру/QR (см. popup). */
    const receiveConfig: ReceiveExtractionConfig = { ...DEFAULT_RECEIVE_EXTRACTION };
    /** Активные правила разбора (встроенные или из rules.json). */
    let activeRules: OzonRule[] = DEFAULT_RULES.rules;
    /** Захватывать ли нераспознанные ответы Ozon (диагностика/новые правила). */
    let captureEnabled = false;
    const isReceiveUrl = (url: string) =>
      !!receiveConfig.receiveUrl && url.includes(receiveConfig.receiveUrl);
    const STORES_CURRENT = "/api2/stores/current";
    const ENTITY_FIND = "/p-api/article-tracking/Entity/Find";
    const ENTITY_FULL_INFO = "/api2/article-tracking/Entity/full-info";
    /** POST /api2/stores/select-v2 — обновление Bearer-токена (в ответе `token`). */
    const STORES_SELECT = "/api2/stores/select-v2";
    const FOREIGN_TIMEOUT_MS = 1500;

    /** Запоминает Authorization из исходящих запросов приложения. */
    const rememberAuth = (headers: unknown) => {
      try {
        if (!headers) return;
        if (headers instanceof Headers) {
          const v = headers.get("Authorization");
          if (v) authToken = v;
          return;
        }
        if (Array.isArray(headers)) {
          for (const pair of headers) {
            if (Array.isArray(pair) && String(pair[0]).toLowerCase() === "authorization") {
              authToken = String(pair[1]);
            }
          }
          return;
        }
        const rec = headers as Record<string, unknown>;
        for (const key in rec) {
          if (key.toLowerCase() === "authorization" && typeof rec[key] === "string") {
            authToken = rec[key] as string;
          }
        }
      } catch {
        // заголовки могут быть любого вида — молча пропускаем
      }
    };

    /** Штрихкод из тела запроса приёмки. */
    const receiveBarcode = (body?: string): string => {
      if (!body) return "";
      try {
        const parsed = JSON.parse(body) as { barcode?: unknown };
        return typeof parsed?.barcode === "string" ? parsed.barcode : "";
      } catch {
        return "";
      }
    };

    /**
     * Проверяет, для этого ли ПВЗ отправление. Возвращает название чужого ПВЗ,
     * если отправление чужое, иначе null. Любая ошибка/таймаут → null (fail-open),
     * приёмка не должна вставать из-за нас.
     */
    const foreignDestination = async (barcode: string): Promise<string | null> => {
      const code = barcode.trim();
      if (!foreignGuardEnabled || !pvzName || !authToken || !code) return null;

      /** Обновляет токен через select-v2 (если знаем тело запроса). */
      const refreshAuth = async (): Promise<boolean> => {
        if (!selectBody) return false;
        try {
          const r = await fetch(STORES_SELECT, {
            method: "POST",
            credentials: "include",
            headers: { "Content-Type": "application/json" },
            body: selectBody,
          });
          if (!r.ok) return false;
          const data = (await r.json()) as { token?: string };
          if (!data?.token) return false;
          authToken = `Bearer ${data.token}`;
          return true;
        } catch {
          return false;
        }
      };

      const work = async (): Promise<string | null> => {
        const findRes = await fetch(ENTITY_FIND, {
          method: "POST",
          credentials: "include",
          headers: { "Content-Type": "application/json", Authorization: authToken },
          body: JSON.stringify({
            name: code,
            entityType: "GRPC_ENTITY_TYPE_ARTICLE",
            isManualInput: false,
          }),
        });
        if (findRes.status === 401 && (await refreshAuth())) return work();
        if (!findRes.ok) return null;
        const found = (await findRes.json()) as { entity?: { id?: string; name?: string } };
        const id = found?.entity?.id;
        if (!id) return null;

        // Номер отправления — источник QR для приёмки.
        const name = found?.entity?.name;
        if (typeof name === "string" && name.trim()) {
          if (scanNames.size > 100) scanNames.clear();
          scanNames.set(code, name.trim());
        }

        // Точный запрос, как его делает Ozon:
        // entityId + entitySubType=ArticlePosting + entityType=Article + imageSize=800.
        const infoRes = await fetch(
          `${ENTITY_FULL_INFO}?entityId=${encodeURIComponent(id)}&entitySubType=ArticlePosting&entityType=Article&imageSize=800`,
          { headers: { Authorization: authToken }, credentials: "include" },
        );
        if (infoRes.status === 401 && (await refreshAuth())) return work();
        if (!infoRes.ok) return null;
        const info = (await infoRes.json()) as {
          article?: { destinationPlaceName?: string; currentPlaceName?: string };
        };
        const dest = info?.article?.destinationPlaceName?.trim();
        if (!dest) return null;

        return dest === pvzName.trim() ? null : dest;
      };

      try {
        return await Promise.race([
          work(),
          new Promise<null>((resolve) => setTimeout(() => resolve(null), FOREIGN_TIMEOUT_MS)),
        ]);
      } catch {
        return null;
      }
    };

    /** Сообщает content script, что проверка пройдена (снять старую плашку). */
    const postForeignOk = () => {
      window.postMessage({ source: "PrintNum", type: "FOREIGN_OK" }, location.origin);
    };

    /** Сообщает content script, что приёмка чужого отправления заблокирована. */
    const postForeignBlocked = (destination: string) => {
      window.postMessage(
        { source: "PrintNum", type: "FOREIGN_BLOCKED", payload: { destination, pvz: pvzName } },
        location.origin,
      );
    };

    /**
     * Эндпоинты, несущие отсканированный ШК. Проверяем их до отправки:
     * если кода нет среди товаров «на выдаче» — запрос не уходит в Ozon.
     */
    const SCAN_URL_RE = /\/Resolver\/|\/barcode|\/scan|order-condition\/Session\/search/i;

    /** ШК из запроса, которого нет в списке «на выдаче» (или null — можно). */
    const blockedScanCode = (url: string, body?: string): string | null => {
      if (!scanGuardEnabled) return null;
      if (!SCAN_URL_RE.test(url)) return null;
      if (url.includes(POSTINGS_ENDPOINT) || url.includes(SESSIONS_ENDPOINT)) return null;

      const sessionId = currentSessionId();
      // Не экран выдачи (приёмка, полки, список заказов) — не вмешиваемся.
      if (!sessionId) return null;

      const allowed = giveoutCodes.get(sessionId);
      // Список ещё не загружен — не мешаем работать.
      if (!allowed || !allowed.size) return null;

      const codes = codesInText(`${url} ${body ?? ""}`);
      for (const code of codes) {
        if (!allowed.has(code)) return code;
      }
      return null;
    };

    /** Сообщает content script, что запрос со ШК заблокирован. */
    const postBlockedScan = (code: string) => {
      window.postMessage(
        { source: "PrintNum", type: "SCAN_BLOCKED", payload: { code } },
        location.origin,
      );
    };

    /**
     * Сессия выдачи — только если мы реально на экране выдачи Ozon
     * (`/orders/session(-new)/<id>`). На приёмке, полках, списке заказов
     * проверка ШК не должна вмешиваться: там свои сценарии сканирования.
     */
    const currentSessionId = (): string => {
      const m = location.pathname.match(/^\/orders\/session(?:-new)?\/(\d{3,})/);
      if (m?.[1]) return m[1];
      // Ozon иногда передаёт sessionId в query на том же экране выдачи —
      // принимаем его только вместе с путём /orders/…
      if (location.pathname.startsWith("/orders")) {
        const fromQuery = urlSessionId(location.href);
        if (fromQuery) return fromQuery;
      }
      return "";
    };

    /** `?sessionId=…` из URL ответа Postings. */
    const urlSessionId = (url: string): string => {
      try {
        return new URL(url, location.href).searchParams.get("sessionId") ?? "";
      } catch {
        return "";
      }
    };

    /** Отправляет пары «clientId ↔ отправление» для указанной сессии. */
    const postSessionPairs = (sessionId: string, codes: string[]) => {
      const client = sessionClients.get(sessionId);
      if (!client || !codes.length) return;

      const orders = codes.map((code) => ({
        clientId: client.clientId,
        code,
        ...(client.clientName ? { clientName: client.clientName } : {}),
      }));

      window.postMessage(
        { source: "PrintNum", type: "SESSIONS", payload: { orders, clients: [] } },
        location.origin,
      );

      // Сессия выдачи целиком: по ней content script решает, блокировать ли
      // кнопку «Выдать» (должник определяется по clientId сессии).
      window.postMessage(
        {
          source: "PrintNum",
          type: "GIVEOUT",
          payload: {
            sessionId,
            clientId: client.clientId,
            ...(client.clientName ? { clientName: client.clientName } : {}),
            codes: codes.slice(0, 200),
          },
        },
        location.origin,
      );
    };

    /** Скан отправления (для проверки должников) — код из `article.*`. */
    const postOrder = (code: unknown) => {
      if (typeof code !== "string" || !isOrderCode(code)) return;
      window.postMessage(
        { source: "PrintNum", type: "ORDER", payload: { code: code.trim() } },
        location.origin,
      );
    };

    /**
     * Собирает размещение: номер из ответа + ШК из тела запроса.
     * ШК из ответа (если он там вдруг есть) приоритетнее.
     */
    // Ответы выдачи/резолвера тоже могут содержать clientId рядом с
    // отправлением — из них и получается связка «кто этот заказ».
    const isGiveoutUrl = (url: string) =>
      url.includes("/giveout/") || url.includes("/inbound/") || url.includes("/Resolver/");

    /**
     * Что вообще передаём в `handle`.
     *
     * `isInterestingUrl` знает только про размещения, а для должников нужны
     * ещё `Sessions` и `Postings` — иначе fetch/XHR-обёртки их отбрасывали.
     */
    const shouldHandle = (url: string) =>
      isInterestingUrl(url, receiveConfig, activeRules) ||
      url.includes(SESSIONS_ENDPOINT) ||
      url.includes(POSTINGS_ENDPOINT) ||
      url.includes(SEARCH_ENDPOINT) ||
      url.includes(STORES_CURRENT) ||
      url.includes(STORES_SELECT) ||
      isGiveoutUrl(url);

    const handle = (url: string, data: unknown, body?: string, rawText?: string) => {
      // select-v2 обновляет Bearer-токен — забираем его из ответа.
      if (url.includes(STORES_SELECT)) {
        const token = (data as { token?: unknown })?.token;
        if (typeof token === "string" && token) authToken = `Bearer ${token}`;
        return;
      }

      // Название ПВЗ нужно стражу «чужое отправление».
      if (url.includes(STORES_CURRENT)) {
        const name = (data as { store?: { name?: unknown } })?.store?.name;
        if (typeof name === "string" && name.trim()) pvzName = name.trim();
        return;
      }

      // Код выдачи (clientId*NNNN): клиент известен сразу — до кнопки «Выдать».
      if (url.includes(SEARCH_ENDPOINT)) {
        const hit = extractSearchHit(data) ?? {};
        const clientId = hit.clientId || clientIdFromSearchBody(body);
        if (!clientId) return;

        if (hit.sessionId && hit.clientName) {
          sessionClients.set(hit.sessionId, {
            clientId: hit.clientId || clientId,
            clientName: hit.clientName,
          });
        }

        window.postMessage(
          {
            source: "PrintNum",
            type: "GIVEOUT",
            payload: {
              ...(hit.sessionId ? { sessionId: hit.sessionId } : {}),
              clientId,
              ...(hit.clientName ? { clientName: hit.clientName } : {}),
              codes: [],
            },
          },
          location.origin,
        );
        return;
      }

      if (url.includes(POSTINGS_ENDPOINT)) {
        const sessionId = urlSessionId(url) || currentSessionId();
        const allowed = extractGiveoutCodes(data);
        if (sessionId && allowed.length) giveoutCodes.set(sessionId, new Set(allowed));
        const codes = extractOrderCodes(data);
        if (!sessionId || !codes.length) return;

        if (sessionClients.has(sessionId)) {
          postSessionPairs(sessionId, codes);
        } else {
          // Клиент сессии ещё не пришёл — запомним и дошлём после Sessions.
          pendingBySession.set(sessionId, codes.slice(0, 200));
        }
        return;
      }

      if (url.includes(SESSIONS_ENDPOINT) || isGiveoutUrl(url)) {
        postSessions(data, rawText);
        if (!isInterestingUrl(url, receiveConfig, activeRules)) return;
      }

      if (!isInterestingUrl(url, receiveConfig, activeRules)) return;

      const placement = parsePlacement(url, data, "xhr", receiveConfig, activeRules);
      if (!placement) return;

      // Приёмка: QR сначала из самого ответа (ReceiveByScanV2 отдаёт label),
      // иначе fallback из Entity/Find. При выключенном «Перехвате засыла»
      // печатаем только ячейку, без QR.
      if (placement.endpoint === "receiveByScan") {
        const scanned = receiveBarcode(body);
        const known = scanned ? scanNames.get(scanned) : undefined;
        placement.qr = foreignGuardEnabled ? (placement.qr ?? known) : undefined;
      }

      if (!placement.qr && body) {
        const fromRequest = barcodeFromBody(body);
        if (fromRequest) placement.qr = fromRequest;
      }

      post(placement);

      // Тот же код отправления — для проверки по базе должников.
      if (placement.endpoint === "resolve") postOrder(placement.qr);
    };

    /**
     * Захват нераспознанных ответов Ozon (для диагностики/новых правил).
     * Пишем только API-ответы, которые НЕ относятся к известным правилам и
     * служебным контурам (сессии/выдачи). Полезная нагрузка отправляется в
     * isolated content script, он кладёт её в chrome.storage.local.
     */
    const maybeCapture = (url: string, data: unknown) => {
      if (!captureEnabled) return;
      if (!/\/(api2|p-api)\//.test(url)) return;
      if (
        url.includes(SESSIONS_ENDPOINT) ||
        url.includes(POSTINGS_ENDPOINT) ||
        url.includes(SEARCH_ENDPOINT) ||
        url.includes(STORES_CURRENT) ||
        url.includes(STORES_SELECT)
      ) {
        return;
      }
      // Известные эндпоинты (даже если ответ не дал размещение) не захватываем.
      if (isInterestingUrl(url, receiveConfig, activeRules)) return;

      let json = "";
      try {
        json = JSON.stringify(data);
      } catch {
        return;
      }
      if (!json) return;
      if (json.length > 60000) json = json.slice(0, 60000);

      window.postMessage(
        { source: "PrintNum", type: "CAPTURE", payload: { url, at: Date.now(), json } },
        location.origin,
      );
    };

    // Настройка из popup (chrome.storage доступен только в isolated world).
    window.addEventListener("message", (event: MessageEvent) => {
      if (event.source !== window) return;
      const data = event.data;
      if (data?.source !== "PrintNum" || data.type !== "SETTINGS") return;
      const p = data.payload;
      if (typeof p?.scanGuard === "boolean") {
        scanGuardEnabled = p.scanGuard;
      }
      if (typeof p?.foreignGuard === "boolean") {
        foreignGuardEnabled = p.foreignGuard;
      }
      if (typeof p?.capture === "boolean") {
        captureEnabled = p.capture;
      }
      if (typeof p?.receiveUrl === "string") {
        receiveConfig.receiveUrl = p.receiveUrl.trim().slice(0, 256);
      }
      if (typeof p?.receiveAddressPath === "string") {
        receiveConfig.receiveAddressPath = p.receiveAddressPath.trim().slice(0, 256);
      }
      if (typeof p?.receiveQrPath === "string") {
        receiveConfig.receiveQrPath = p.receiveQrPath.trim().slice(0, 256);
      }
      if (Array.isArray(p?.rules)) {
        const cfg = normalizeRulesConfig({ schema: 1, rules: p.rules });
        if (cfg) {
          activeRules = cfg.rules;
          if (import.meta.env.DEV) {
            console.info(`[PrintNum:hook] правил перехвата: ${activeRules.length}`);
          }
        }
      }
    });

    // Content script стартует раньше нас и мог отправить SETTINGS до инъекции —
    // поэтому просим настройки ещё раз (он ответит SETTINGS).
    window.postMessage({ source: "PrintNum", type: "SETTINGS_REQUEST" }, location.origin);

    // ---- XHR ----
    const xhrUrls = new WeakMap<XMLHttpRequest, string>();
    const xhrBodies = new WeakMap<XMLHttpRequest, string>();

    const originalOpen = XMLHttpRequest.prototype.open;
    (XMLHttpRequest.prototype as any).open = function (
      this: XMLHttpRequest,
      method: string,
      url: string | URL,
      ...rest: any[]
    ) {
      try {
        xhrUrls.set(this, String(url));
      } catch {
        // ignore
      }
      return (originalOpen as any).apply(this, [method, url, ...rest]);
    };

    const originalSetHeader = XMLHttpRequest.prototype.setRequestHeader;
    (XMLHttpRequest.prototype as any).setRequestHeader = function (
      this: XMLHttpRequest,
      name: string,
      value: string,
    ) {
      try {
        if (String(name).toLowerCase() === "authorization") authToken = String(value);
      } catch {
        // ignore
      }
      return (originalSetHeader as any).apply(this, [name, value]);
    };

    const originalSend = XMLHttpRequest.prototype.send;
    (XMLHttpRequest.prototype as any).send = function (this: XMLHttpRequest, ...args: any[]) {
      let body = "";
      try {
        body = bodyText(args[0]);
        if (body) xhrBodies.set(this, body);
      } catch {
        // ignore
      }

      // Не отправляем запрос, если ШК нет среди товаров «на выдаче».
      try {
        const blocked = blockedScanCode(xhrUrls.get(this) || "", body);
        if (blocked) {
          postBlockedScan(blocked);
          this.dispatchEvent(new ProgressEvent("loadend"));
          return;
        }
      } catch {
        // проверка не должна ломать сканирование
      }

      this.addEventListener("load", () => {
        try {
          if (this.status < 200 || this.status >= 300) return;

          const url = this.responseURL || xhrUrls.get(this) || "";
          const isText = this.responseType === "" || this.responseType === "text";
          const parsed = readJson(this);
          if (shouldHandle(url)) {
            handle(url, parsed, xhrBodies.get(this), isText ? this.responseText : undefined);
          }
          maybeCapture(url, parsed);
        } catch {
          // Ошибка разбора не должна ломать страницу Ozon.
        }
      });

      // Чужое отправление: проверяем destinationPlaceName ДО отправки.
      const xurl = xhrUrls.get(this) || "";
      if (xurl.includes(STORES_SELECT) && body) selectBody = body;
      if (isReceiveUrl(xurl)) {
        const self = this as any;
        foreignDestination(receiveBarcode(body))
          .then((dest) => {
            if (dest) {
              postForeignBlocked(dest);
              self.dispatchEvent(new ProgressEvent("error"));
              self.dispatchEvent(new ProgressEvent("loadend"));
              return;
            }
            postForeignOk();
            (originalSend as any).apply(self, args);
          })
          .catch(() => (originalSend as any).apply(self, args));
        return;
      }

      return (originalSend as any).apply(this, args);
    };

    // ---- fetch (на случай, если Ozon перейдёт на него) ----
    const originalFetch = window.fetch;
    if (typeof originalFetch === "function") {
      window.fetch = function (this: any, ...args: any[]) {
        const url = requestUrl(args[0]);
        const body = bodyText(args[1]?.body);
        rememberAuth(args[1]?.headers);
        if (url.includes(STORES_SELECT) && body) selectBody = body;

        if (isReceiveUrl(url)) {
          return foreignDestination(receiveBarcode(body)).then((dest) => {
            if (dest) {
              postForeignBlocked(dest);
              return new Response(
                JSON.stringify({ message: `Отправление предназначено для ${dest}` }),
                { status: 409, headers: { "Content-Type": "application/json" } },
              );
            }
            postForeignOk();
            return (originalFetch as any).apply(this, args);
          });
        }

        // Запрос со ШК, которого нет на выдаче, не уходит в Ozon.
        try {
          const blocked = blockedScanCode(url, body);
          if (blocked) {
            postBlockedScan(blocked);
            return Promise.resolve(
              new Response(
                JSON.stringify({ result: "NotFound", message: "ШК не найден на выдаче" }),
                {
                  status: 404,
                  headers: { "Content-Type": "application/json" },
                },
              ),
            );
          }
        } catch {
          // проверка не должна ломать сканирование
        }

        return (originalFetch as any).apply(this, args).then(async (response: Response) => {
          try {
            if (response.ok) {
              const parsed = await response.clone().json();
              if (shouldHandle(url)) {
                handle(url, parsed, body);
              }
              maybeCapture(url, parsed);
            }
          } catch {
            // ignore
          }
          return response;
        });
      } as typeof window.fetch;
    }

    // Публичный хелпер: доступен из консоли страницы (MAIN world).
    w.PrintNumScan = { pick, pickList };

    if (import.meta.env.DEV) {
      w.PrintNumHook = {
        emit: post,
        parsePlacement,
        isInterestingUrl,
        findBarcode,
      };
      console.info("[PrintNum:hook] перехват установлен");
    }
  },
});
