import { useEffect } from "preact/hooks";

import UpdateBanner from "./UpdateBanner";
import StatusPrinting from "./statusPrinting";
import PrintSettingsPanel from "./PrintSettingsPanel";
import AutoPrintPanel from "./AutoPrintPanel";
import RulesPanel from "./RulesPanel";
import BarcodeGenerator from "./BarcodeGenerator";
import DebtorsPanel from "./DebtorsPanel";
import WasmPanel from "./WasmPanel";

function App() {
  useEffect(() => {
    const body = document.documentElement;
    const isDark = window.matchMedia("(prefers-color-scheme: dark)").matches;
    body.classList.toggle("dark", isDark);
  }, []);

  return (
    <div className="flex flex-col w-full p-3 items-stretch gap-3">
      <UpdateBanner />

      <StatusPrinting />

      <PrintSettingsPanel />

      <AutoPrintPanel />

      <RulesPanel />

      <DebtorsPanel />

      <BarcodeGenerator />

      {/* research/wasm-browser-tspl */}
      <WasmPanel />
    </div>
  );
}

export default App;
