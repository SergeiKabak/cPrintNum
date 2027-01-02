/**
 * Печать готовых TSPL-байтов через последовательный порт (Web Serial API).
 *
 * Работает для:
 *  - Bluetooth SPP-принтера, спаренного ОС как виртуальный COM-порт
 *    (Windows: «Standard Serial over Bluetooth link (COM5)», macOS: /dev/cu.BT-…,
 *    Linux: rfcomm-порт);
 *  - USB-CDC/COM-принтера и обычного COM-порта.
 *
 * Требования: Chromium 89+ (Chrome/Edge/Opera) и secure context — попап
 * расширения (chrome-extension://) подходит. Выбор порта (`requestPort`)
 * обязан вызываться из жеста пользователя (нажатие кнопки).
 *
 * Модуль не использует DOM/TS-специфику и легко тестируется в Node с
 * подменённым `navigator.serial`.
 */

export type TransportProgress = { sent: number; total: number };
export type TransportResult = { ok: boolean; error?: string };

/** Минимальная форма SerialPort, которой достаточно транспорту (для моков). */
export type SerialPortLike = {
  open(options: {
    baudRate: number;
    dataBits?: number;
    stopBits?: number;
    parity?: "none" | "even" | "odd";
    bufferSize?: number;
    flowControl?: "none" | "hardware";
  }): Promise<void>;
  close(): Promise<void>;
  readonly writable: WritableStream<Uint8Array> | null;
  getInfo?(): { usbVendorId?: number; usbProductId?: number };
};

type SerialApiLike = {
  requestPort(options?: unknown): Promise<SerialPortLike>;
  getPorts(): Promise<SerialPortLike[]>;
};

/** `navigator.serial`, если Web Serial доступен в этом окружении. */
export function serialApi(): SerialApiLike | null {
  const nav = (globalThis as { navigator?: { serial?: SerialApiLike } }).navigator;
  return nav && nav.serial ? nav.serial : null;
}

export function isSerialSupported(): boolean {
  return serialApi() !== null;
}

/** Список уже разрешённых портов (без диалога выбора). */
export async function getGrantedSerialPorts(): Promise<SerialPortLike[]> {
  const api = serialApi();
  if (!api) return [];
  try {
    return await api.getPorts();
  } catch {
    return [];
  }
}

export type SerialWriteOptions = {
  /** Скорость порта. Для виртуального BT-COM обычно игнорируется стеком. */
  baudRate?: number;
  /** Размер чанка записи, байт (по умолчанию 1024). */
  chunkSize?: number;
  /** Общий таймаут печати, мс (по умолчанию 60 000). */
  timeoutMs?: number;
  onProgress?: (p: TransportProgress) => void;
};

export const DEFAULT_SERIAL_BAUD = 115200;

function errorText(e: unknown): string {
  if (e && typeof e === "object") {
    const err = e as { name?: string; message?: string };
    const name = err.name ?? "";
    const msg = err.message ?? "";
    if (name === "NotFoundError") return "Порт не выбран";
    if (name === "NetworkError")
      return "Порт недоступен (занят другим приложением или принтер выключен)";
    if (name === "InvalidStateError") return "Порт уже открыт";
    if (name === "TimeoutError") return msg || "Принтер не принимает данные (таймаут)";
    return msg || name || String(e);
  }
  return String(e);
}

function withTimeout<T>(promise: Promise<T>, ms: number, message: string): Promise<T> {
  return new Promise<T>((resolve, reject) => {
    const timer = setTimeout(
      () => reject(Object.assign(new Error(message), { name: "TimeoutError" })),
      ms,
    );
    promise.then(
      (v) => {
        clearTimeout(timer);
        resolve(v);
      },
      (e) => {
        clearTimeout(timer);
        reject(e);
      },
    );
  });
}

/**
 * Открывает порт, пишет байты чанками (с ожиданием backpressure через
 * `writer.write`), закрывает писатель и порт. Ошибки не бросает —
 * возвращает `{ ok: false, error }`.
 */
export async function writeToSerialPort(
  port: SerialPortLike,
  bytes: Uint8Array,
  options: SerialWriteOptions = {},
): Promise<TransportResult> {
  const baudRate = options.baudRate ?? DEFAULT_SERIAL_BAUD;
  const chunkSize = Math.max(1, options.chunkSize ?? 1024);
  const timeoutMs = options.timeoutMs ?? 60_000;
  const total = bytes.length;

  if (total === 0) return { ok: false, error: "Нет данных для печати" };

  let opened = false;
  let writer: WritableStreamDefaultWriter<Uint8Array> | null = null;
  try {
    await port.open({
      baudRate,
      dataBits: 8,
      stopBits: 1,
      parity: "none",
      bufferSize: 4096,
      flowControl: "none",
    });
    opened = true;
    if (!port.writable) throw new Error("Порт не открыт на запись");
    writer = port.writable.getWriter();

    let sent = 0;
    while (sent < total) {
      const end = Math.min(total, sent + chunkSize);
      const chunk = bytes.subarray(sent, end);
      await withTimeout(writer.write(chunk), timeoutMs, `Таймаут записи на ${sent} Б`);
      sent = end;
      options.onProgress?.({ sent, total });
    }
    options.onProgress?.({ sent: total, total });
    return { ok: true };
  } catch (e) {
    return { ok: false, error: errorText(e) };
  } finally {
    if (writer) {
      try {
        await writer.close();
      } catch {
        /* порт мог быть уже закрыт */
      }
    }
    if (opened) {
      try {
        await port.close();
      } catch {
        /* ignore */
      }
    }
  }
}

export type SerialPrintOptions = SerialWriteOptions & {
  /** Готовый порт (например, из getGrantedSerialPorts) — тогда без диалога. */
  port?: SerialPortLike;
};

/**
 * Печать по COM-порту: выбор порта (системный диалог, нужен жест пользователя)
 * и запись байтов. Возвращает `{ ok, error }`.
 */
export async function printOverSerial(
  bytes: Uint8Array,
  options: SerialPrintOptions = {},
): Promise<TransportResult> {
  const api = serialApi();
  if (!api) {
    return {
      ok: false,
      error: "Web Serial недоступен: нужен Chrome/Edge/Opera 89+ (попап расширения подходит)",
    };
  }
  let port = options.port;
  if (!port) {
    try {
      port = await api.requestPort();
    } catch (e) {
      return { ok: false, error: errorText(e) };
    }
  }
  return writeToSerialPort(port, bytes, options);
}
