/**
 * Тонкий транспорт WASM-движка (QR-этикетка → `POST /print-raw`).
 *
 * Задача транспорта — донести уже готовые байты, не зная про раскладку
 * этикетки:
 * - `sendRawTspl` отправляет TSPL-поток в службу (`POST /print-raw`), а она
 *   отдаёт его принтеру или пишет в `previewDir`;
 * - `downloadTsplFile` / `downloadPbmFile` сохраняют файлы силами браузера —
 *   это работает и при выключенной службе;
 * - `parsePbm` разбирает PBM (P4) для превью на canvas;
 * - `validateCellText`/`validateQrText` — те же правила ввода, что у службы.
 */

import { API_BASE } from "@/utils/api";

/** Таймаут запроса к `/print-raw`: служба локальная и отвечает быстро. */
const RAW_TIMEOUT_MS = 5000;

export type RawSendResult = { ok: boolean; error?: string; status?: number };

/**
 * Отправляет готовые TSPL-байты в службу (`POST /print-raw`).
 *
 * Тело — сырые байты (`application/octet-stream`), а не JSON: служба
 * передаёт их транспорту как есть. Исключений не бросает — таймаут,
 * недоступная служба и HTTP-ошибка возвращаются как `{ ok: false, error }`.
 */
export async function sendRawTspl(bytes: Uint8Array): Promise<RawSendResult> {
  const abort = new AbortController();
  const timer = setTimeout(() => abort.abort(), RAW_TIMEOUT_MS);

  try {
    const res = await fetch(`${API_BASE}/print-raw`, {
      method: "POST",
      headers: { "Content-Type": "application/octet-stream" },
      body: bytes,
      signal: abort.signal,
    });

    if (res.ok) return { ok: true };

    // Служба отвечает коротким текстом (`stopped`, `too large`, …).
    const detail = await res.text().catch(() => "");
    return {
      ok: false,
      status: res.status,
      error: detail.trim() || `Ошибка ${res.status}`,
    };
  } catch (e) {
    if (e instanceof Error && e.name === "AbortError") {
      return { ok: false, error: `Служба не ответила за ${RAW_TIMEOUT_MS / 1000} с` };
    }
    return { ok: false, error: "Приложение PrintNum не запущено" };
  } finally {
    clearTimeout(timer);
  }
}

/**
 * Сохраняет байты как файл средствами браузера.
 *
 * В Node (тесты, SSR) `document` нет — функция ничего не делает и
 * возвращает `false`, чтобы импорт модуля не падал в не-браузерном окружении.
 */
export function downloadBinary(
  bytes: Uint8Array,
  filename: string,
  mime = "application/octet-stream",
): boolean {
  if (typeof document === "undefined") return false;

  const blob = new Blob([bytes], { type: mime });
  const url = URL.createObjectURL(blob);
  const link = document.createElement("a");
  link.href = url;
  link.download = filename;
  link.style.display = "none";

  document.body.appendChild(link);
  link.click();
  link.remove();

  // Отзыв ссылки отложен: часть браузеров начинает скачивание асинхронно.
  setTimeout(() => URL.revokeObjectURL(url), 0);
  return true;
}

/** Сохраняет поток TSPL (`name` — имя файла с расширением `.tspl`). */
export function downloadTsplFile(bytes: Uint8Array, name: string): boolean {
  return downloadBinary(bytes, name, "application/octet-stream");
}

/** Сохраняет превью PBM (`name` — имя файла с расширением `.pbm`). */
export function downloadPbmFile(bytes: Uint8Array, name: string): boolean {
  return downloadBinary(bytes, name, "image/x-portable-bitmap");
}

export type PbmImage = { width: number; height: number; data: Uint8Array };

const PBM_WHITESPACE = new Set([0x20, 0x09, 0x0a, 0x0d]);

/**
 * Разбирает PBM формата P4: `P4\n<w> <h>\n` + упакованные битовые строки.
 *
 * Байты идут строками, старший бит первый; 1 — чёрный пиксель. В `data`
 * возвращаются именно упакованные строки (длина строки — `ceil(w / 8)`),
 * такой формат и хранит движок, а распаковка в пиксели — на стороне превью.
 */
export function parsePbm(bytes: Uint8Array): PbmImage {
  let pos = 0;

  /** Читает токен заголовка, пропуская пробелы и комментарии `#…`. */
  const nextToken = (): string => {
    for (;;) {
      while (pos < bytes.length && PBM_WHITESPACE.has(bytes[pos] as number)) pos++;
      if (pos < bytes.length && bytes[pos] === 0x23 /* # */) {
        while (pos < bytes.length && bytes[pos] !== 0x0a) pos++;
        continue;
      }
      break;
    }

    const start = pos;
    while (pos < bytes.length && !PBM_WHITESPACE.has(bytes[pos] as number) && bytes[pos] !== 0x23) {
      pos++;
    }
    return String.fromCharCode(...bytes.subarray(start, pos));
  };

  const magic = nextToken();
  if (magic !== "P4") {
    throw new Error(`Ожидался PBM формата P4, получено «${magic.slice(0, 8)}»`);
  }

  const width = Number.parseInt(nextToken(), 10);
  const height = Number.parseInt(nextToken(), 10);
  if (!Number.isInteger(width) || width <= 0 || !Number.isInteger(height) || height <= 0) {
    throw new Error("Некорректный заголовок PBM: ширина/высота");
  }

  // После высоты по спецификации идёт ровно один пробельный символ — дальше растр.
  pos++;
  const stride = (width + 7) >> 3;
  const needed = stride * height;
  if (bytes.length - pos < needed) {
    throw new Error(
      `PBM обрезан: ожидалось ${needed} байт растра, есть ${Math.max(0, bytes.length - pos)}`,
    );
  }

  return { width, height, data: bytes.slice(pos, pos + needed) };
}

export type CellTextResult = { ok: true; clean: string } | { ok: false; error: string };

/**
 * Проверка и очистка номера ячейки — те же правила, что у `POST /print-number`
 * (`src/main.c`): допустимы цифры, «-» и пробел, минимум одна цифра; после
 * удаления пробелов — `-?` + 1–4 цифры, опционально `-` и ещё 1–4 цифры.
 *
 * Движок (`pn_label_build`) формат не проверяет, поэтому исследовательская
 * панель валидирует ввод сама — иначе она строила бы этикетку из текста,
 * который штатная служба отклоняет (`not a cell number`, `cell digits 1..4`).
 */
export function validateCellText(raw: string): CellTextResult {
  let hasDigit = false;
  let okChars = raw.length > 0;
  for (const ch of raw) {
    if (ch >= "0" && ch <= "9") hasDigit = true;
    else if (ch !== "-" && ch !== " ") okChars = false;
  }
  if (!okChars || !hasDigit) {
    return { ok: false, error: "Не номер ячейки: допустимы цифры, «-» и пробел" };
  }

  const clean = raw.replace(/[^0-9-]/g, "");
  if (!/^-?\d{1,4}(-\d{1,4})?$/.test(clean)) {
    return { ok: false, error: "Номер ячейки: 1–4 цифры в каждой части (например 163-1 или -88)" };
  }
  return { ok: true, clean };
}

export type QrTextResult = { ok: true; qr: string | null } | { ok: false; error: string };

/** Проверка QR-строки: пусто — допустимо (`null`), иначе только ASCII 32–126. */
export function validateQrText(raw: string): QrTextResult {
  const value = raw.trim();
  if (!value) return { ok: true, qr: null };
  for (const ch of value) {
    const code = ch.codePointAt(0) ?? 0;
    if (code < 32 || code >= 127) {
      return { ok: false, error: "QR: только ASCII-символы (32–126)" };
    }
  }
  return { ok: true, qr: value };
}
