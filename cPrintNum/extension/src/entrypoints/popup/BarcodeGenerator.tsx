/**
 * Превью и печать комбинированной QR-этикетки PrintNum.
 *
 * Этикетка строится прямо в браузере WASM-движком PrintNum (тот же C-код
 * `src/qr.c + canvas.c + tspl.c + label.c`, собранный в wasm32, без импортов):
 *   [QR]  ii1938286  [QR]
 *           8529
 * Превью — точный PBM-растр из движка (как напечатает принтер).
 *
 * Печать:
 * - «Печать через PrintNum» — готовые TSPL-байты уходят в службу
 *   (`POST /print-raw`); служба — только транспорт (USB/спулер/CUPS);
 * - «Печать из браузера» — тот же растр через `window.print()`.
 */

declare const chrome: any;

import { useEffect, useRef, useState } from "preact/hooks";
import { Barcode, MonitorUp, Printer } from "lucide-preact";
import { Button } from "@/components/preact/button";
import { getSettings } from "@/utils/api";
import { LAST_LABEL_KEY } from "@/entrypoints/labelCopy.content";
import { parsePbm, sendRawTspl, validateQrText, type PbmImage } from "@/utils/printTransport";

/** Пример, который показываем, пока поле пустое. */
const SAMPLE_TEXT = "ii19382868529";
const DEFAULT_PAPER = "43*25";

type Status = { kind: "idle" } | { kind: "ok"; msg: string } | { kind: "err"; msg: string };

type Generated = {
  tspl: Uint8Array;
  pbm: Uint8Array;
  width: number;
  height: number;
  image: PbmImage;
};

/** Размеры этикетки в мм из строки `paper` («43*25»): для шапки панели. */
function paperMm(paper: string): { widthMm: number; heightMm: number } {
  const m = /^(\d+)\s*[*xх×]\s*(\d+)$/i.exec(paper.trim());
  if (!m) return { widthMm: 43, heightMm: 25 };
  return { widthMm: Number(m[1]), heightMm: Number(m[2]) };
}

/** Рисует PBM-растр на canvas: бит 1 — чёрный пиксель, 0 — белый. */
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
      const v = bit ? 0 : 255;
      const o = (y * width + x) * 4;
      pixels.data[o] = v;
      pixels.data[o + 1] = v;
      pixels.data[o + 2] = v;
      pixels.data[o + 3] = 255;
    }
  }
  ctx.putImageData(pixels, 0, 0);
}

/** PBM → PNG data URL (для окна печати браузера). */
function pbmToDataUrl(image: PbmImage): string {
  const canvas = document.createElement("canvas");
  drawPbm(canvas, image);
  return canvas.toDataURL("image/png");
}

export default function BarcodeGenerator() {
  const [text, setText] = useState("");
  const [status, setStatus] = useState<Status>({ kind: "idle" });
  const [paper, setPaper] = useState(DEFAULT_PAPER);
  const [result, setResult] = useState<Generated | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [busy, setBusy] = useState(false);
  const canvasRef = useRef<HTMLCanvasElement | null>(null);

  // Размер этикетки берём из настроек службы; без неё — 43×25 мм.
  useEffect(() => {
    let alive = true;
    getSettings().then((settings) => {
      if (alive && settings?.paper) setPaper(settings.paper);
    });
    return () => {
      alive = false;
    };
  }, []);

  // Подхват штрихкода из кнопки «копировать» на странице Ozon.
  //
  // Значение кладёт content-script (labelCopy.content.ts) в
  // chrome.storage.local — окно расширения в момент клика обычно закрыто,
  // поэтому передача идёт через хранилище, а не напрямую.
  useEffect(() => {
    chrome.storage.local.get([LAST_LABEL_KEY], (res: any) => {
      const value = res?.[LAST_LABEL_KEY];
      // Подставляем, только если пользователь ничего не вводил сам.
      if (typeof value === "string" && value) {
        setText((prev) => (prev ? prev : value));
      }
    });

    // …и следим за новыми копированиями, пока окно открыто.
    const onChanged = (changes: any, area: string) => {
      if (area !== "local") return;
      const value = changes?.[LAST_LABEL_KEY]?.newValue;
      if (typeof value === "string" && value) {
        setText(value);
        setStatus({ kind: "idle" });
      }
    };

    chrome.storage.onChanged.addListener(onChanged);
    return () => chrome.storage.onChanged.removeListener(onChanged);
  }, []);

  const trimmed = text.trim();
  const isSample = !trimmed;
  const previewText = trimmed || SAMPLE_TEXT;
  const mm = paperMm(paper);

  // Генерация в WASM при вводе (с небольшой задержкой), как только движок загружен.
  useEffect(() => {
    let cancelled = false;
    const check = validateQrText(previewText);
    if (!check.ok || !check.qr) {
      setResult(null);
      setError(check.ok ? "Введите текст" : check.error);
      setBusy(false);
      return;
    }
    const qrValue = check.qr;
    setError(null);
    setBusy(true);
    const timer = setTimeout(async () => {
      try {
        // Движок грузится лениво: wasm не качается, пока панель не понадобилась.
        const engine = await import("@/engine/engine");
        await engine.initEngine();
        if (cancelled) return;
        const built = engine.buildBarcode({ paper, text: qrValue }, { pbm: true });
        if (cancelled) return;
        if (!built.pbm || built.pbm.length === 0) {
          throw new Error("Движок не вернул PBM-превью");
        }
        setResult({
          tspl: built.tspl,
          pbm: built.pbm,
          width: built.width,
          height: built.height,
          image: parsePbm(built.pbm),
        });
      } catch (e) {
        if (!cancelled) {
          setResult(null);
          setError(e instanceof Error ? e.message : String(e));
        }
      } finally {
        if (!cancelled) setBusy(false);
      }
    }, 180);
    return () => {
      cancelled = true;
      clearTimeout(timer);
    };
  }, [previewText, paper]);

  // Превью перерисовывается при каждом новом результате генерации.
  useEffect(() => {
    const canvas = canvasRef.current;
    if (canvas && result) drawPbm(canvas, result.image);
  }, [result]);

  const canPrint = !!result && !error && !isSample && !busy;

  /** Печать из браузера: окно с тем же растром + window.print(). */
  const printInBrowser = () => {
    if (!result || !canPrint) return;

    const w = window.open("", "_blank", "width=480,height=320");
    if (!w) {
      setStatus({ kind: "err", msg: "Браузер заблокировал окно печати" });
      return;
    }

    const dataUrl = pbmToDataUrl(result.image);
    w.document.write(
      `<!doctype html><html><head><meta charset="utf-8"><title>QR-этикетка</title>` +
        `<style>@page{size:${mm.widthMm}mm ${mm.heightMm}mm;margin:0}` +
        `html,body{margin:0;padding:0;background:#fff}` +
        `img{display:block;width:${mm.widthMm}mm;height:${mm.heightMm}mm;image-rendering:pixelated}</style>` +
        `</head><body><img src="${dataUrl}"><script>window.onload=()=>{window.print();}` +
        `window.onafterprint=()=>window.close();<\/script></body></html>`,
    );
    w.document.close();
    setStatus({ kind: "ok", msg: "Открыто окно печати браузера" });
  };

  /** Печать через PrintNum: готовые TSPL-байты уходят в службу (`POST /print-raw`). */
  const printViaPrintNum = async () => {
    if (!result || !canPrint) return;
    setStatus({ kind: "idle" });

    const res = await sendRawTspl(result.tspl);
    if (res.ok) {
      setStatus({ kind: "ok", msg: `Отправлено в PrintNum (${result.tspl.length} Б TSPL)` });
      return;
    }
    if (res.status === 404 || res.status === 501) {
      setStatus({
        kind: "err",
        msg: `Служба не поддерживает /print-raw (HTTP ${res.status}). Нужна TSPL-сборка службы (printnum-tspl-*).`,
      });
      return;
    }
    setStatus({ kind: "err", msg: res.error || "Ошибка отправки в PrintNum" });
  };

  return (
    <div className="w-full rounded-xl border bg-card text-card-foreground shadow-sm overflow-hidden">
      {/* Шапка */}
      <div className="px-3 py-2.5 bg-muted/30 border-b border-border flex items-center gap-2 select-none">
        <Barcode class="h-4 w-4 text-emerald-600 dark:text-emerald-500 shrink-0" />
        <span className="text-sm font-bold tracking-tight flex-1 truncate leading-none">
          QR-этикетка ii
        </span>
        <span className="text-[10px] text-muted-foreground shrink-0">
          {mm.widthMm}×{mm.heightMm} мм · WASM
        </span>
      </div>

      <div className="p-4 flex flex-col gap-3">
        {/* Ввод текста */}
        <label className="flex flex-col gap-1">
          <span className="text-[11px] font-medium text-muted-foreground">Текст штрихкода</span>
          <input
            type="text"
            value={text}
            onInput={(e) => {
              setText((e.target as HTMLInputElement).value);
              setStatus({ kind: "idle" });
            }}
            placeholder="например, ii18725308927"
            className="h-8 w-full rounded-md border border-border bg-background px-2 text-xs outline-none focus:ring-2 focus:ring-ring"
          />
        </label>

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
              {error ? `Ошибка: ${error}` : busy ? "Генерация…" : "Введите текст"}
            </span>
          )}

          {isSample && result && (
            <span className="absolute right-2 top-2 rounded bg-black/5 px-1.5 py-0.5 text-[9px] text-muted-foreground">
              пример
            </span>
          )}
        </div>

        {result && (
          <span className="text-[10px] text-muted-foreground">
            {result.width}×{result.height} px · TSPL {result.tspl.length} Б · PBM{" "}
            {result.pbm.length} Б
          </span>
        )}

        <span className="text-[10px] text-muted-foreground">
          QR слева и справа, последние 4 цифры — жирным. Этикетка строится в браузере (WASM), в
          службу уходят готовые TSPL-байты.
        </span>

        {/* Кнопки печати */}
        <div className="flex flex-col gap-1.5">
          <Button
            variant="default"
            size="sm"
            className="w-full"
            disabled={!canPrint}
            onClick={printViaPrintNum}
          >
            <Printer class="h-4 w-4 shrink-0" />
            <span>Печать через PrintNum</span>
          </Button>

          <Button
            variant="outline"
            size="sm"
            className="w-full"
            disabled={!canPrint}
            onClick={printInBrowser}
          >
            <MonitorUp class="h-4 w-4 shrink-0" />
            <span>Печать из браузера</span>
          </Button>
        </div>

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
