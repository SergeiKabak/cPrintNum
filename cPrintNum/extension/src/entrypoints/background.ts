declare const chrome: any;

import { API_BASE } from "@/utils/api";
import { AUTO_PRINT_KEY, DEFAULT_AUTO_PRINT } from "@/utils/autoPrintSettings";
import { handleAutoPrint } from "@/utils/autoPrint";
import { refreshRules } from "@/utils/rulesStore";
import {
  UPDATE_INFO_KEY,
  applyUpdateBadge,
  checkForUpdate,
  getUpdateInfo,
  type UpdateInfo,
} from "@/utils/updateCheck";

export default defineBackground({
  async main() {
    /** Автоустановка обновления через локальную службу PrintNum. */
    const applyExtensionUpdate = async (
      info: UpdateInfo,
    ): Promise<{ ok: boolean; error?: string }> => {
      try {
        const res = await fetch(`${API_BASE}/update/extension`, {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify({
            version: info.latest,
            ...(info.extensionZipUrl ? { url: info.extensionZipUrl } : {}),
          }),
        });
        const data = await res.json().catch(() => null);
        if (!res.ok || !data?.ok) {
          return {
            ok: false,
            error: (typeof data?.error === "string" ? data.error : `HTTP ${res.status}`).slice(
              0,
              200,
            ),
          };
        }
        return { ok: true };
      } catch (err) {
        return { ok: false, error: String(err).slice(0, 200) };
      }
    };

    /**
     * Проверка новой версии, бейдж NEW и (если есть локальная служба с
     * update-extension.ps1) автоматическая замена файлов расширения.
     */
    const runUpdateCheck = async (
      force: boolean,
      autoApply = true,
    ): Promise<UpdateInfo> => {
      const info = await checkForUpdate(force);
      applyUpdateBadge(info);

      if (autoApply && info.available && !info.applyError && info.appliedVersion !== info.latest) {
        const result = await applyExtensionUpdate(info);
        if (result.ok) {
          // Помечаем версию применённой, чтобы до перезагрузки расширения
          // не запустить установку повторно по тому же stored updateInfo.
          try {
            const done: UpdateInfo = {
              ...info,
              available: false,
              appliedVersion: info.latest,
            };
            delete done.applyError;
            await chrome.storage.local.set({ [UPDATE_INFO_KEY]: done });
          } catch {
            // ignore
          }
          // Даём ответу дойти до popup, затем перезагружаем расширение,
          // чтобы Chrome подхватил новые файлы с диска.
          setTimeout(() => {
            try {
              chrome.runtime.reload();
            } catch {
              // ignore
            }
          }, 800);
        } else {
          const failed: UpdateInfo = {
            ...info,
            applyError: result.error || "не удалось обновить расширение",
          };
          try {
            await chrome.storage.local.set({ [UPDATE_INFO_KEY]: failed });
          } catch {
            // ignore
          }
          return failed;
        }
      }

      return info;
    };

    // Показать бейдж сразу по сохранённому состоянию (без ожидания сети).
    void getUpdateInfo().then((info) => applyUpdateBadge(info));
    // ========================================================
    // Автопечать: миграция настроек.
    //
    // Существующие пользователи (update) остаются на привычном DOM-
    // режиме, новые установки получают перехват ответов Ozon.
    // Если пользователь уже менял настройки — не трогаем.
    // ========================================================
    chrome.runtime.onInstalled.addListener(async ({ reason }: any) => {
      try {
        const stored = await chrome.storage.local.get(AUTO_PRINT_KEY);
        if (!stored?.[AUTO_PRINT_KEY]) {
          await chrome.storage.local.set({
            [AUTO_PRINT_KEY]: {
              ...DEFAULT_AUTO_PRINT,
              mode: reason === "install" ? "xhr" : "dom",
            },
          });
        }
      } catch (err) {
        console.error(`PrintNum: autoPrint init: ${err}`);
      }
      // Правила перехвата: подтянуть с GitHub Pages (если есть сеть).
      void refreshRules(true);
      // Проверить новую версию расширения.
      void runUpdateCheck(true);
    });

    // При старте браузера — обновить правила, если кэш устарел.
    if (chrome.runtime.onStartup) {
      chrome.runtime.onStartup.addListener(() => {
        void refreshRules(false);
        void runUpdateCheck(false);
      });
    }

    // ========================================================
    // Автопечать: очередь и сообщения от content scripts.
    //
    // Очередь нужна, потому что C-служба печатает синхронно и
    // однопоточно: так этикетки уходят в порядке событий.
    // ========================================================
    let printChain: Promise<unknown> = Promise.resolve();

    chrome.runtime.onMessage.addListener((message: any, sender: any, sendResponse: any) => {
      if (message?.action === "injectPageHook") {
        if (sender?.tab?.id == null || typeof chrome.scripting?.executeScript !== "function") {
          sendResponse?.({ ok: false, error: "scripting unavailable" });
          return;
        }

        chrome.scripting.executeScript(
          {
            target: {
              tabId: sender.tab.id,
              frameIds: [sender.frameId ?? 0],
            },
            // Chrome 95+: MAIN-world инъекция без manifest-ключа
            // `world` (его поддерживает только Chrome 111+, а на
            // Windows 7 максимум Chrome 109).
            world: "MAIN",
            files: ["pageHook.js"],
          },
          () => {
            const err = chrome.runtime.lastError;
            if (err) {
              console.warn(`PrintNum: pageHook injection: ${err.message}`);
            }
            sendResponse?.({
              ok: !err,
              ...(err ? { error: err.message } : {}),
            });
          },
        );

        // Ответ асинхронный — ждём результата executeScript.
        return true;
      }

      if (message?.action === "rulesRefresh") {
        refreshRules(message.force === true)
          .then((state) =>
            sendResponse?.({
              ok: true,
              source: state.source,
              rules: state.config.rules.length,
              ...(state.error ? { error: state.error } : {}),
            }),
          )
          .catch((err) => sendResponse?.({ ok: false, error: String(err) }));
        return true;
      }

      if (message?.action === "checkUpdate") {
        runUpdateCheck(message.force === true)
          .then((info) => sendResponse?.({ ok: true, info }))
          .catch((err) => sendResponse?.({ ok: false, error: String(err) }));
        return true;
      }

      if (message?.action === "applyUpdate") {
        (async () => {
          const info = await getUpdateInfo();
          if (!info?.available) {
            sendResponse?.({ ok: false, error: "Обновление не требуется" });
            return;
          }
          const result = await applyExtensionUpdate(info);
          if (!result.ok) {
            const failed: UpdateInfo = {
              ...info,
              applyError: result.error || "не удалось обновить расширение",
            };
            try {
              await chrome.storage.local.set({ [UPDATE_INFO_KEY]: failed });
            } catch {
              // ignore
            }
            sendResponse?.({ ok: false, error: failed.applyError });
            return;
          }
          try {
            const cleared: UpdateInfo = {
              ...info,
              available: false,
              appliedVersion: info.latest,
            };
            delete cleared.applyError;
            await chrome.storage.local.set({ [UPDATE_INFO_KEY]: cleared });
          } catch {
            // ignore
          }
          sendResponse?.({ ok: true, version: info.latest });
          setTimeout(() => {
            try {
              chrome.runtime.reload();
            } catch {
              // ignore
            }
          }, 800);
        })().catch((err) => sendResponse?.({ ok: false, error: String(err) }));
        return true;
      }

      if (message?.action === "printAuto") {
        printChain = printChain
          .then(() => handleAutoPrint(message.payload))
          .catch((err) => {
            console.error(`PrintNum: autoPrint: ${err}`);
          });

        sendResponse?.({ ok: true, queued: true });
        return;
      }
    });
  },
});
