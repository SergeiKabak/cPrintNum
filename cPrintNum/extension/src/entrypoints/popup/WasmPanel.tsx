/**
 * Исследовательская панель «TSPL-движок (WASM)».
 *
 * Ветка `research/wasm-browser-tspl`: этикетка целиком строится в браузере
 * (WASM-модуль из того же C-кода, что и служба) — раскладка, QR, TSPL-байты
 * и PBM-превью. Служба при этом не нужна: `.tspl` и `.pbm` можно скачать
 * файлами. Если служба запущена, готовый поток отправляется в неё через
 * `POST /print-raw` — она лишь транспорт до принтера.
 *
 * В обычной печати и настройках панель ничего не меняет.
 */

import { useEffect, useRef, useState } from "preact/hooks";
import { Bluetooth, Cpu, Download, Send } from "lucide-preact";
import { Button } from "@/components/preact/button";
import {
  downloadPbmFile,
  downloadTsplFile,
  parsePbm,
  sendRawTspl,
  validateCellText,
  validateQrText,
  type PbmImage,
} from "@/utils/printTransport";
import { isSerialSupported, printOverSerial } from "@/utils/serialTransport";

/** Размеры бумаги, доступные в исследовательской панели. */
const PAPERS = ["43*25", "30*20", "58*40", "100*150"];
const DEFAULT_PAPER = "43*25";

/** Размер модуля QR в пикселях (как `qrModulePx` в конфиге службы). */
const QR_MODULE_PX = [2, 3, 4];

/** Шрифт TSPL: `raster` — битмап, `7` — нативный OCR-B. */
const TSPL_FONTS = ["raster", "7"];
const DEFAULT_TSPL_FONT = "raster";

/** Стрелка у `<select>` — та же, что в остальных панелях popup. */
const SELECT_STYLE = {
  backgroundImage: `url("data:image/svg+xml,%3csvg xmlns='http://www.w3.org/2000/svg' fill='none' viewBox='0 0 20 20'%3e%3cpath stroke='%236b7280' stroke-linecap='round' stroke-linejoin='round' stroke-width='1.5' d='M6 8l4 4 4-4'/%3e%3c/svg%3e")`,
  backgroundPosition: "right 8px center",
  backgroundRepeat: "no-repeat",
  backgroundSize: "16px 16px",
};

type Status = { kind: "idle" } | { kind: "ok"; msg: string } | { kind: "err"; msg: string };

type Phase = "idle" | "engine" | "build" | "send" | "serial";

type Generated = {
  tspl: Uint8Array;
  pbm: Uint8Array;
  width: number;
  height: number;
  image: PbmImage;
};

/** Рисует PBM-превью на canvas: бит 1 — чёрный пиксель, 0 — белый. */
function drawPbm(canvas: HTMLCanvasElement, image: PbmImage): void {
  const ctx = canvas.getContext("2d");
  if (!ctx) return;

  const { width, height, data } = image;
  const stride = (width + 7) >> 3;

  canvas.width = width;
  canvas.height = height;

  const pixels = ctx.createImageData(width, height);
  for (let y = 0; y < height; y++) {
    for (let x = 0; x < width; x++) {
      const byte = data[y * stride + (x >> 3)] ?? 0;
      const bit = (byte >> (7 - (x & 7))) & 1;
      const value = bit ? 0 : 255;
      const offset = (y * width + x) * 4;
      pixels.data[offset] = value;
      pixels.data[offset + 1] = value;
      pixels.data[offset + 2] = value;
      pixels.data[offset + 3] = 255;
    }
  }
  ctx.putImageData(pixels, 0, 0);
}

/** Безопасное имя файла из текста ячейки: `label_163-1`. */
function fileBaseName(text: string): string {
  const safe = text.replace(/[^0-9A-Za-z_-]+/g, "_").replace(/^_+|_+$/g, "");
  return `label_${safe || "cell"}`;
}

export default function WasmPanel() {
  const [text, setText] = useState("");
  const [qr, setQr] = useState("");
  const [paper, setPaper] = useState(DEFAULT_PAPER);
  const [qrWithNumber, setQrWithNumber] = useState(true);
  const [checker, setChecker] = useState(true);
  const [outline, setOutline] = useState(true);
  const [qrModulePx, setQrModulePx] = useState(3);
  const [tsplFont, setTsplFont] = useState(DEFAULT_TSPL_FONT);

  const [phase, setPhase] = useState<Phase>("idle");
  const [result, setResult] = useState<Generated | null>(null);
  const [status, setStatus] = useState<Status>({ kind: "idle" });
  const [serialOk] = useState(() => isSerialSupported());

  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const busy = phase !== "idle";

  // Превью перерисовывается при каждом новом результате генерации.
  useEffect(() => {
    const canvas = canvasRef.current;
    if (canvas && result) drawPbm(canvas, result.image);
  }, [result]);

  /** Строит этикетку в WASM-движке: TSPL + PBM-превью. */
  const generate = async () => {
    const trimmed = text.trim();
    if (!trimmed) {
      setResult(null);
      setStatus({ kind: "err", msg: "Введите текст ячейки" });
      return;
    }

    // Формат ввода проверяем теми же правилами, что и служба (`/print-number`):
    // движок раскладки формат не валидирует.
    const cell = validateCellText(trimmed);
    if (!cell.ok) {
      setResult(null);
      setStatus({ kind: "err", msg: cell.error });
      return;
    }
    const qrCheck = validateQrText(qr);
    if (!qrCheck.ok) {
      setResult(null);
      setStatus({ kind: "err", msg: qrCheck.error });
      return;
    }

    setPhase("engine");
    setStatus({ kind: "idle" });
    try {
      // Движок грузится лениво: без нажатия «Сгенерировать» wasm не качается.
      const engine = await import("@/engine/engine");
      await engine.initEngine();

      setPhase("build");
      const built = engine.buildLabel(
        {
          paper,
          text: cell.clean,
          qr: qrCheck.qr,
          qrWithNumber,
          checker,
          outline,
          qrModulePx,
          tsplFont,
        },
        { pbm: true },
      );
      if (!built.pbm || built.pbm.length === 0) {
        throw new Error("Движок не вернул PBM-превью");
      }

      const image = parsePbm(built.pbm);
      setResult({
        tspl: built.tspl,
        pbm: built.pbm,
        width: built.width,
        height: built.height,
        image,
      });
      setStatus({
        kind: "ok",
        msg: `Готово: ${built.width}×${built.height} px, TSPL ${built.tspl.length} Б, PBM ${built.pbm.length} Б`,
      });
    } catch (e) {
      setResult(null);
      setStatus({ kind: "err", msg: e instanceof Error ? e.message : String(e) });
    } finally {
      setPhase("idle");
    }
  };

  /** Сохраняет готовый `.tspl` (работает и при выключенной службе). */
  const downloadTspl = () => {
    if (!result) return;
    const name = `${fileBaseName(text)}.tspl`;
    setStatus(
      downloadTsplFile(result.tspl, name)
        ? { kind: "ok", msg: `Сохранено: ${name}` }
        : { kind: "err", msg: "Скачивание файлов недоступно в этом окружении" },
    );
  };

  /** Сохраняет готовый `.pbm` для просмотра/сверки. */
  const downloadPbm = () => {
    if (!result) return;
    const name = `${fileBaseName(text)}.pbm`;
    setStatus(
      downloadPbmFile(result.pbm, name)
        ? { kind: "ok", msg: `Сохранено: ${name}` }
        : { kind: "err", msg: "Скачивание файлов недоступно в этом окружении" },
    );
  };

  /** Отправляет готовые байты в службу (`POST /print-raw`). */
  const sendToService = async () => {
    if (!result) return;
    setPhase("send");
    setStatus({ kind: "idle" });
    try {
      const res = await sendRawTspl(result.tspl);
      setStatus(
        res.ok
          ? { kind: "ok", msg: "Отправлено в службу (/print-raw)" }
          : { kind: "err", msg: res.error || "Служба отклонила запрос" },
      );
    } finally {
      setPhase("idle");
    }
  };

  /** Печать по BT SPP / COM-порту через Web Serial (виртуальный COM-порт ОС). */
  const printSerial = async () => {
    if (!result) return;
    setPhase("serial");
    setStatus({ kind: "ok", msg: "Выберите COM-порт принтера в диалоге…" });
    try {
      const res = await printOverSerial(result.tspl, {
        onProgress: ({ sent, total }) =>
          setStatus({
            kind: "ok",
            msg: `COM/BT: отправлено ${sent}/${total} Б (${Math.round((sent / total) * 100)}%)`,
          }),
      });
      setStatus(
        res.ok
          ? { kind: "ok", msg: `Отправлено по COM/BT (${result.tspl.length} Б)` }
          : { kind: "err", msg: res.error || "Ошибка Web Serial" },
      );
    } catch (e) {
      setStatus({ kind: "err", msg: e instanceof Error ? e.message : String(e) });
    } finally {
      setPhase("idle");
    }
  };

  const generateLabel =
    phase === "engine" ? "Загрузка движка…" : phase === "build" ? "Генерация…" : "Сгенерировать";

  return (
    <div className="w-full rounded-xl border bg-card text-card-foreground shadow-sm overflow-hidden">
      {/* Шапка */}
      <div className="px-3 py-2.5 bg-muted/30 border-b border-border flex items-center gap-2 select-none">
        <Cpu class="h-4 w-4 text-amber-600 dark:text-amber-400 shrink-0" />
        <span className="text-sm font-bold tracking-tight flex-1 truncate leading-none">
          TSPL-движок (WASM, исследование)
        </span>
        <span className="text-[10px] text-muted-foreground shrink-0">experiment</span>
      </div>

      <div className="p-3 flex flex-col gap-3">
        <span className="text-[10px] text-muted-foreground leading-tight">
          Этикетка строится в браузере тем же C-кодом, что и в службе. Служба не нужна для
          скачивания файлов; для печати готовые байты уходят в <b>POST /print-raw</b>.
        </span>

        {/* Текст и QR */}
        <label className="flex flex-col gap-1">
          <span className="text-[11px] font-medium text-muted-foreground">Текст ячейки *</span>
          <input
            type="text"
            value={text}
            onInput={(e) => {
              setText((e.target as HTMLInputElement).value);
              setStatus({ kind: "idle" });
            }}
            placeholder="например, 163-1"
            className="h-8 w-full rounded-md border border-border bg-background px-2 text-xs outline-none focus:ring-2 focus:ring-ring"
          />
        </label>

        <label className="flex flex-col gap-1">
          <span className="text-[11px] font-medium text-muted-foreground">QR (необязательно)</span>
          <input
            type="text"
            value={qr}
            onInput={(e) => {
              setQr((e.target as HTMLInputElement).value);
              setStatus({ kind: "idle" });
            }}
            placeholder="например, ii19382868529"
            className="h-8 w-full rounded-md border border-border bg-background px-2 text-xs outline-none focus:ring-2 focus:ring-ring"
          />
        </label>

        {/* Бумага и шрифт */}
        <div className="grid grid-cols-2 gap-2">
          <label className="flex flex-col gap-1">
            <span className="text-[11px] font-medium text-muted-foreground">Этикетка (мм)</span>
            <select
              value={paper}
              onChange={(e) => setPaper((e.target as HTMLSelectElement).value)}
              className="h-8 w-full rounded-md border border-border bg-background px-2 text-xs outline-none focus:ring-2 focus:ring-ring appearance-none"
              style={SELECT_STYLE}
            >
              {PAPERS.map((p) => (
                <option key={p} value={p}>
                  {p}
                </option>
              ))}
            </select>
          </label>

          <label className="flex flex-col gap-1">
            <span className="text-[11px] font-medium text-muted-foreground">Шрифт TSPL</span>
            <select
              value={tsplFont}
              onChange={(e) => setTsplFont((e.target as HTMLSelectElement).value)}
              className="h-8 w-full rounded-md border border-border bg-background px-2 text-xs outline-none focus:ring-2 focus:ring-ring appearance-none"
              style={SELECT_STYLE}
            >
              {TSPL_FONTS.map((f) => (
                <option key={f} value={f}>
                  {f}
                </option>
              ))}
            </select>
          </label>
        </div>

        {/* Модуль QR */}
        <label className="flex flex-col gap-1">
          <span className="text-[11px] font-medium text-muted-foreground">Модуль QR (px)</span>
          <select
            value={qrModulePx}
            onChange={(e) => setQrModulePx(Number((e.target as HTMLSelectElement).value))}
            className="h-8 w-full rounded-md border border-border bg-background px-2 text-xs outline-none focus:ring-2 focus:ring-ring appearance-none"
            style={SELECT_STYLE}
          >
            {QR_MODULE_PX.map((px) => (
              <option key={px} value={px}>
                {px}
              </option>
            ))}
          </select>
        </label>

        {/* Флажки раскладки */}
        <div className="flex flex-wrap gap-x-4 gap-y-1.5">
          <CheckboxRow label="QR с номером" checked={qrWithNumber} onChange={setQrWithNumber} />
          <CheckboxRow label="Шахматка" checked={checker} onChange={setChecker} />
          <CheckboxRow label="Обводка" checked={outline} onChange={setOutline} />
        </div>

        {/* Генерация */}
        <Button variant="default" size="sm" className="w-full" disabled={busy} onClick={generate}>
          <Cpu class="h-4 w-4 shrink-0" />
          <span>{generateLabel}</span>
        </Button>

        {/* Превью */}
        <div className="relative flex items-center justify-center rounded-lg border border-dashed border-border bg-white p-2 min-h-16 overflow-hidden">
          {result ? (
            <canvas
              ref={canvasRef}
              class="block max-w-full h-auto"
              style={{ imageRendering: "pixelated" }}
            />
          ) : (
            <span className="text-[11px] text-muted-foreground">
              {phase === "engine" ? "Загрузка движка…" : "Нажмите «Сгенерировать»"}
            </span>
          )}
        </div>

        {/* Размеры результата */}
        {result && (
          <span className="text-[10px] text-muted-foreground">
            {result.width}×{result.height} px · TSPL {result.tspl.length} Б · PBM{" "}
            {result.pbm.length} Б
          </span>
        )}

        {/* Действия с результатом */}
        <div className="flex flex-col gap-1.5">
          <Button
            variant="outline"
            size="sm"
            className="w-full"
            disabled={busy || !result}
            onClick={downloadTspl}
          >
            <Download class="h-4 w-4 shrink-0" />
            <span>Скачать .tspl</span>
          </Button>

          <Button
            variant="outline"
            size="sm"
            className="w-full"
            disabled={busy || !result}
            onClick={downloadPbm}
          >
            <Download class="h-4 w-4 shrink-0" />
            <span>Скачать .pbm</span>
          </Button>

          <Button
            variant="secondary"
            size="sm"
            className="w-full"
            disabled={busy || !result}
            onClick={sendToService}
          >
            <Send class="h-4 w-4 shrink-0" />
            <span>{phase === "send" ? "Отправка…" : "Отправить в службу (/print-raw)"}</span>
          </Button>

          <Button
            variant="outline"
            size="sm"
            className="w-full"
            disabled={busy || !result || !serialOk}
            onClick={printSerial}
            title={
              serialOk
                ? "Bluetooth SPP (виртуальный COM-порт ОС) или USB-COM через Web Serial. Выбор порта — в системном диалоге"
                : "Web Serial недоступен: нужен Chrome/Edge/Opera 89+ и попап расширения (secure context)"
            }
          >
            <Bluetooth class="h-4 w-4 shrink-0" />
            <span>{phase === "serial" ? "Отправка по COM…" : "Печать по BT/COM (Web Serial)"}</span>
          </Button>
        </div>

        {serialOk && (
          <span className="text-[10px] text-muted-foreground leading-tight">
            BT SPP / COM через Web Serial: принтер должен быть спарен в системе и виден как COM-порт
            (Windows: «Standard Serial over Bluetooth link (COMx)»). Не закрывайте popup до конца
            отправки (~1–3 с на этикетку 43×25).
          </span>
        )}

        {/* Статус */}
        {status.kind !== "idle" && (
          <span
            className={`text-[11px] ${
              status.kind === "ok"
                ? "text-emerald-600 dark:text-emerald-400"
                : "text-red-600 dark:text-red-400"
            }`}
          >
            {status.msg}
          </span>
        )}
      </div>
    </div>
  );
}

function CheckboxRow({
  label,
  checked,
  onChange,
}: {
  label: string;
  checked: boolean;
  onChange: (checked: boolean) => void;
}) {
  return (
    <label className="flex items-center gap-2 cursor-pointer select-none">
      <input
        type="checkbox"
        checked={checked}
        onChange={(e) => onChange((e.target as HTMLInputElement).checked)}
        className="h-3.5 w-3.5 rounded border-border accent-sky-600"
      />
      <span className="text-[11px] text-foreground">{label}</span>
    </label>
  );
}
