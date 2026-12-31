# install.ps1 — установка PrintNum на компьютер оператора ПВЗ.
#
#   Правая кнопка -> «Выполнить с PowerShell»
#   или: powershell -ExecutionPolicy Bypass -File install.ps1
#
# Что делает за один запуск:
#   1. Определяет папку установки (существующее распакованное расширение
#      сохраняется на месте, иначе %LOCALAPPDATA%\PrintNum);
#   2. Скачивает последний релиз с GitHub (версия — из latest.json на GitHub Pages);
#   3. Распаковывает расширение/файлы и ставит TSPL-службу для Windows;
#   4. Находит принтер, записывает %APPDATA%\PrintNum\config.json
#      (принтер, 43*25, QR рядом с номером, модуль 2 px, TSPL raster);
#   5. Запускает службу печати и проверяет http://127.0.0.1:5000;
#   6. Открывает страницу расширений браузера (Chrome/Edge/Supermium/Opera).
#
# С ключом -Service:
#   • устанавливает настоящую службу Windows "PrintNum" (автозагрузка при
#     загрузке компьютера, работает в фоне без входа в систему);
#   • конфиг для службы пишется в %ProgramData%\PrintNum\config.json;
#   • требует прав администратора (скрипт сам перезапустится с повышением).
# Без -Service: запускает exe обычным фоновым процессом (как раньше, без админа).

param(
    [string]$InstallDir = "",
    [ValidateSet("gdi", "tspl")]
    [string]$Engine = "gdi",
    [switch]$NoBrowser,
    [switch]$Service
)

$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
try {
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
} catch {
    # на старых системах TLS 1.2 может быть недоступен — оставляем как есть
}

$repo     = "SergeiKabak/cPrintNum"
$pagesUrl = "https://sergeikabak.github.io/cPrintNum/latest.json"
$selfPath = $MyInvocation.MyCommand.Path
$scriptDir = $PSScriptRoot

function Write-Step([string]$text) {
    Write-Host "  $text"
}

# Если служба Windows уже установлена — обновляем её (нужны права админа).
if (-not $Service) {
    $probeSvc = Get-Service -Name "PrintNum" -ErrorAction SilentlyContinue
    if ($probeSvc) { $Service = $true }
}

# Для установки службы Windows нужны права администратора — перезапускаемся.
if ($Service -and -not ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Write-Host "  Для установки службы Windows нужны права администратора — перезапуск с повышением…" -ForegroundColor Yellow
    $q = { param($s) '"' + ($s -replace '"', '\"') + '"' }
    $parts = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", (& $q $selfPath), "-Service")
    if ($InstallDir) { $parts += @("-InstallDir", (& $q $InstallDir)) }
    if ($Engine)    { $parts += @("-Engine", $Engine) }
    if ($NoBrowser) { $parts += "-NoBrowser" }
    Start-Process -FilePath "powershell.exe" -Verb RunAs -ArgumentList ($parts -join " ")
    exit 0
}

function Find-InstalledExtensionRoot {
    $bases = @(
        (Join-Path $env:LOCALAPPDATA "Supermium\User Data"),
        (Join-Path $env:LOCALAPPDATA "Google\Chrome\User Data"),
        (Join-Path $env:LOCALAPPDATA "Microsoft\Edge\User Data"),
        (Join-Path $env:LOCALAPPDATA "Chromium\User Data"),
        (Join-Path $env:APPDATA "Opera Software\Opera Stable")
    ) | Where-Object { $_ -and (Test-Path $_) }

    foreach ($base in $bases) {
        $dirs = @($base)
        $dirs += @(Get-ChildItem $base -Directory -ErrorAction SilentlyContinue |
            Where-Object { $_.Name -eq "Default" -or $_.Name -like "Profile*" } |
            ForEach-Object { $_.FullName })

        foreach ($dir in $dirs) {
            foreach ($fn in @("Secure Preferences", "Preferences")) {
                $pref = Join-Path $dir $fn
                if (-not (Test-Path $pref)) { continue }
                try {
                    $j = Get-Content -Raw -Encoding UTF8 $pref | ConvertFrom-Json
                    if (-not $j.extensions -or -not $j.extensions.settings) { continue }
                    foreach ($prop in $j.extensions.settings.PSObject.Properties) {
                        $v = $prop.Value
                        if (-not $v -or -not $v.path) { continue }
                        $extPath = [string]$v.path
                        $manifest = Join-Path $extPath "manifest.json"
                        if (-not (Test-Path $manifest)) { continue }
                        try {
                            $m = Get-Content -Raw -Encoding UTF8 $manifest | ConvertFrom-Json
                            if (($m.name -like "*PrintNum*") -or ($extPath -like "*PrintNum*")) {
                                return (Split-Path $extPath -Parent)
                            }
                        } catch { }
                    }
                } catch { }
            }
        }
    }
    return $null
}

function Find-Browser {
    $candidates = @()
    foreach ($name in @("chrome", "msedge", "supermium", "brave", "opera")) {
        try {
            Get-Process -Name $name -ErrorAction SilentlyContinue | ForEach-Object {
                if ($_.Path) { $candidates += $_.Path }
            }
        } catch { }
    }
    $candidates += @(
        "$env:ProgramFiles\Supermium\chrome.exe",
        "${env:ProgramFiles(x86)}\Supermium\chrome.exe",
        "$env:LOCALAPPDATA\Supermium\chrome.exe",
        "$env:ProgramFiles\Google\Chrome\Application\chrome.exe",
        "${env:ProgramFiles(x86)}\Google\Chrome\Application\chrome.exe",
        "$env:LOCALAPPDATA\Google\Chrome\Application\chrome.exe",
        "${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe",
        "$env:ProgramFiles\Microsoft\Edge\Application\msedge.exe",
        "${env:ProgramFiles(x86)}\BraveSoftware\Brave-Browser\Application\brave.exe",
        "$env:ProgramFiles\BraveSoftware\Brave-Browser\Application\brave.exe",
        "$env:LOCALAPPDATA\Programs\Opera\launcher.exe"
    )
    foreach ($p in $candidates) {
        if ($p -and (Test-Path $p)) { return $p }
    }
    return $null
}

function Get-PrinterNames {
    $names = @()
    try {
        $names = @(Get-Printer -ErrorAction Stop | ForEach-Object { $_.Name })
    } catch {
        try {
            $names = @(Get-CimInstance Win32_Printer -ErrorAction Stop | ForEach-Object { $_.Name })
        } catch { }
    }
    return $names
}

function Find-LabelPrinter([string[]]$names) {
    if (-not $names -or $names.Count -eq 0) { return "" }
    $real = @($names | Where-Object {
        $_ -and ($_ -notmatch '(?i)Microsoft Print to PDF|Microsoft XPS|Fax|OneNote|PDF|XPS')
    })
    if ($real.Count -eq 0) { return "" }
    $preferred = @($real | Where-Object {
        $_ -match '(?i)IP-?802|IPRT|TSPL|Label|TSC|Zebra|Godex|Argox|Rongta|HPRT|Xprinter|BarTender'
    })
    if ($preferred.Count -gt 0) { return $preferred[0] }
    return $real[0]
}

function Ensure-Cfg($cfg, [string]$name, $value) {
    $prop = $cfg.PSObject.Properties[$name]
    if (-not $prop) {
        $cfg | Add-Member -NotePropertyName $name -NotePropertyValue $value
        return
    }
    if ($null -eq $prop.Value) {
        $prop.Value = $value
        return
    }
    if (($prop.Value -is [string]) -and [string]::IsNullOrWhiteSpace([string]$prop.Value)) {
        $prop.Value = $value
    }
}

function Copy-DirOverwrite([string]$src, [string]$dst) {
    if (Test-Path $dst) {
        try {
            Remove-Item $dst -Recurse -Force -ErrorAction Stop
            Copy-Item $src -Destination $dst -Recurse -Force
            return
        } catch {
            # файлы могут быть заняты браузером — копируем поверх
        }
    } else {
        Copy-Item $src -Destination $dst -Recurse -Force
        return
    }
    New-Item -ItemType Directory -Path $dst -Force | Out-Null
    Get-ChildItem $src -Recurse -Force | ForEach-Object {
        $rel = $_.FullName.Substring($src.Length).TrimStart('\')
        $target = Join-Path $dst $rel
        if ($_.PSIsContainer) {
            if (-not (Test-Path $target)) { New-Item -ItemType Directory -Path $target -Force | Out-Null }
        } else {
            $parent = Split-Path $target -Parent
            if (-not (Test-Path $parent)) { New-Item -ItemType Directory -Path $parent -Force | Out-Null }
            Copy-Item $_.FullName -Destination $target -Force
        }
    }
}

Write-Host ""
Write-Host "  PrintNum — установка" -ForegroundColor Cyan
Write-Host "  --------------------"
Write-Host ""

# ---------- папка установки ----------
$dest = $InstallDir
if ([string]::IsNullOrWhiteSpace($dest)) {
    $foundRoot = Find-InstalledExtensionRoot
    if ($foundRoot) {
        $dest = $foundRoot
        Write-Step "Найдено установленное расширение: $dest"
    } elseif ($scriptDir -and (Test-Path (Join-Path $scriptDir "extension\manifest.json"))) {
        $dest = $scriptDir
        Write-Step "Обновляю папку рядом со скриптом: $dest"
    } else {
        $dest = Join-Path $env:LOCALAPPDATA "PrintNum"
        Write-Step "Папка установки: $dest"
    }
}
$dest = [string]$dest

# ---------- версия релиза ----------
$version = ""
try {
    $latest = Invoke-RestMethod -UseBasicParsing -Uri ("{0}?ts={1}" -f $pagesUrl, [DateTime]::Now.Ticks) -TimeoutSec 15
    if ($latest -and $latest.version) { $version = ([string]$latest.version).Trim() }
} catch { }
if (-not $version) {
    try {
        $release = Invoke-RestMethod -UseBasicParsing -Uri "https://api.github.com/repos/$repo/releases/latest" -TimeoutSec 15
        if ($release -and $release.tag_name) { $version = ([string]$release.tag_name).Trim() -replace '^v', '' }
    } catch { }
}
if (-not $version) {
    Write-Host "  Не удалось узнать версию релиза (нет доступа к GitHub)." -ForegroundColor Yellow
    Write-Host "  Проверьте интернет или скачайте архив вручную: https://github.com/$repo/releases/latest"
    exit 1
}
$version = $version -replace '^v', ''

$baseAsset = "https://github.com/$repo/releases/download/v$version"
$zipName   = "PrintNum-$version-windows.zip"
$tsplName  = "printnum-tspl-$version-windows.exe"
$tmpDir    = Join-Path $env:TEMP ("printnum-install-" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $tmpDir -Force | Out-Null

Write-Host "  Версия: v$version ($(if ($Engine -eq 'tspl') { 'TSPL' } else { 'GDI драйвер' }))"
Write-Host "  Скачиваю $zipName ..."
$zipPath = Join-Path $tmpDir $zipName
try {
    Invoke-WebRequest -UseBasicParsing -Uri "$baseAsset/$zipName" -OutFile $zipPath -TimeoutSec 180
} catch {
    Write-Host "  Не удалось скачать $zipName : $($_.Exception.Message)" -ForegroundColor Yellow
    Write-Host "  Скачайте вручную: $baseAsset/$zipName"
    Remove-Item $tmpDir -Recurse -Force -ErrorAction SilentlyContinue
    exit 1
}

$tsplPath = Join-Path $tmpDir $tsplName
$tsplOk = $false
if ($Engine -eq "tspl") {
    try {
        Write-Host "  Скачиваю TSPL-службу $tsplName ..."
        Invoke-WebRequest -UseBasicParsing -Uri "$baseAsset/$tsplName" -OutFile $tsplPath -TimeoutSec 180
        if ((Get-Item $tsplPath).Length -gt 50000) { $tsplOk = $true }
    } catch {
        Write-Host "  TSPL-служба не скачалась — оставлю GDI-версию из архива." -ForegroundColor Yellow
    }
}

# ---------- распаковка ----------
$extractDir = Join-Path $tmpDir "extract"
Expand-Archive -Path $zipPath -DestinationPath $extractDir -Force
$srcDir = $extractDir
$inner = Join-Path $extractDir "PrintNum"
if (Test-Path (Join-Path $inner "printnum-win7.exe")) { $srcDir = $inner }

if (-not (Test-Path $dest)) {
    New-Item -ItemType Directory -Path $dest -Force | Out-Null
}

# Останавливаем старую службу/процессы, чтобы освободить exe и порт.
$oldSvc = Get-Service -Name "PrintNum" -ErrorAction SilentlyContinue
if ($oldSvc -and $oldSvc.Status -ne "Stopped") {
    try { Stop-Service -Name "PrintNum" -Force -ErrorAction Stop } catch { }
    Start-Sleep -Milliseconds 800
}
foreach ($procName in @("printnum-win7", "printnum-tspl-windows", "printnum-tspl")) {
    try {
        Get-Process -Name $procName -ErrorAction SilentlyContinue | ForEach-Object {
            Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue
        }
    } catch { }
}
Start-Sleep -Milliseconds 500

Get-ChildItem $srcDir -Force | ForEach-Object {
    $target = Join-Path $dest $_.Name
    if ($_.Name -eq "install.ps1" -and $selfPath -and (Test-Path $target)) {
        try {
            if ((Resolve-Path $target).Path -ieq (Resolve-Path $selfPath).Path) { return }
        } catch { }
    }
    if ($_.PSIsContainer) {
        Copy-DirOverwrite $_.FullName $target
    } else {
        Copy-Item $_.FullName -Destination $target -Force
    }
}

if ($Engine -eq "tspl" -and $tsplOk) {
    Copy-Item $tsplPath -Destination (Join-Path $dest "printnum-win7.exe") -Force
    Write-Step "Установлена TSPL-служба (Windows)."
} else {
    Write-Step "Установлена GDI-служба (печать через драйвер Windows)."
}

# ---------- конфиг службы в %APPDATA%\PrintNum ----------
$cfgTemplate = Join-Path $dest "config.json"
$cfgDir = Join-Path $env:APPDATA "PrintNum"
$cfgPath = Join-Path $cfgDir "config.json"
New-Item -ItemType Directory -Path $cfgDir -Force | Out-Null

$cfg = $null
if (Test-Path $cfgPath) {
    try { $cfg = Get-Content -Raw -Encoding UTF8 $cfgPath | ConvertFrom-Json } catch { }
}
if (-not $cfg -and (Test-Path $cfgTemplate)) {
    try { $cfg = Get-Content -Raw -Encoding UTF8 $cfgTemplate | ConvertFrom-Json } catch { }
}
if (-not $cfg) {
    $cfg = New-Object psobject
}

Ensure-Cfg $cfg "paper" "43*25"
Ensure-Cfg $cfg "printerMode" "gdi"
Ensure-Cfg $cfg "rawTransport" "spooler"
if ($Engine -eq "tspl") { Ensure-Cfg $cfg "tsplFont" "raster" }
Ensure-Cfg $cfg "qrWithNumber" $true
Ensure-Cfg $cfg "qrModulePx" 3
$qrProp = $cfg.PSObject.Properties["qrModulePx"]
if ($qrProp -and ($qrProp.Value -eq 2)) { $qrProp.Value = 3 }
Ensure-Cfg $cfg "checker" $true
Ensure-Cfg $cfg "outline" $true
Ensure-Cfg $cfg "outlineMm" 5
Ensure-Cfg $cfg "running" $true

$printerNames = @(Get-PrinterNames)
$currentPrinter = ""
$printerProp = $cfg.PSObject.Properties["printer"]
if ($printerProp -and $printerProp.Value) { $currentPrinter = ([string]$printerProp.Value).Trim() }
if ([string]::IsNullOrWhiteSpace($currentPrinter) -or ($printerNames.Count -gt 0 -and ($printerNames -notcontains $currentPrinter))) {
    $chosenPrinter = Find-LabelPrinter $printerNames
    if ($chosenPrinter) {
        if ($printerProp) { $printerProp.Value = $chosenPrinter }
        else { $cfg | Add-Member -NotePropertyName "printer" -NotePropertyValue $chosenPrinter }
        Write-Step "Принтер: $chosenPrinter"
    }
} else {
    Write-Step "Принтер: $currentPrinter"
}

$jsonText = $cfg | ConvertTo-Json -Depth 8
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[IO.File]::WriteAllText($cfgPath, $jsonText, $utf8NoBom)
if (Test-Path $cfgTemplate) {
    try { [IO.File]::WriteAllText($cfgTemplate, $jsonText, $utf8NoBom) } catch { }
}
Write-Step "Конфиг записан: $cfgPath"

# ---------- конфиг для службы Windows (ProgramData) ----------
if ($Service) {
    $svcCfgDir = Join-Path $env:ProgramData "PrintNum"
    New-Item -ItemType Directory -Path $svcCfgDir -Force | Out-Null
    $svcCfgPath = Join-Path $svcCfgDir "config.json"
    [IO.File]::WriteAllText($svcCfgPath, $jsonText, $utf8NoBom)
    Write-Step "Конфиг службы записан: $svcCfgPath"

    # Убираем старую автозагрузку через Startup\PrintNum.cmd, если была.
    $legacyStartup = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\Startup\PrintNum.cmd"
    if (Test-Path $legacyStartup) {
        Remove-Item $legacyStartup -Force -ErrorAction SilentlyContinue
    }
}

# ---------- запуск службы ----------
$extDir = Join-Path $dest "extension"
$exe = Join-Path $dest "printnum-win7.exe"
if (Test-Path $exe) {
    if ($Service) {
        # Регистрирует службу Windows "PrintNum" (автозапуск) и стартует её.
        $inst = Start-Process -FilePath $exe -ArgumentList "--install-service" `
            -WorkingDirectory $dest -Wait -PassThru
        if ($inst.ExitCode -ne 0) {
            Write-Host "  Не удалось установить службу Windows (код $($inst.ExitCode))." -ForegroundColor Yellow
            Write-Host "  Лог: $(Join-Path $env:ProgramData 'PrintNum\log.txt')" -ForegroundColor Yellow
        } else {
            Write-Host "  Служба Windows PrintNum установлена (автозапуск при загрузке)." -ForegroundColor Green
        }
    } else {
        Start-Process -FilePath $exe -WorkingDirectory $dest -WindowStyle Hidden
    }
    $ready = $false
    $tries = if ($Service) { 80 } else { 40 }
    for ($i = 0; $i -lt $tries; $i++) {
        try {
            $status = Invoke-RestMethod -UseBasicParsing -Uri "http://127.0.0.1:5000/" -TimeoutSec 2
            if ($status -and $status.status) { $ready = $true; break }
        } catch { }
        Start-Sleep -Milliseconds 250
    }
    if ($ready) {
        Write-Host "  Служба печати запущена: http://127.0.0.1:5000 отвечает" -ForegroundColor Green
        try {
            $ps = Invoke-RestMethod -UseBasicParsing -Uri "http://127.0.0.1:5000/status-printer" -TimeoutSec 3
            if ($ps -and $ps.printerOnline) {
                Write-Host "  Принтер онлайн." -ForegroundColor Green
            } else {
                Write-Host "  Принтер не в сети — проверьте подключение/драйвер." -ForegroundColor Yellow
            }
        } catch { }
    } else {
        Write-Host "  Служба не отвечает на 127.0.0.1:5000." -ForegroundColor Yellow
        if ($Service) {
            Write-Host "  Лог службы: $(Join-Path $env:ProgramData 'PrintNum\log.txt')" -ForegroundColor Yellow
        } else {
            Write-Host "  Лог: $(Join-Path $env:APPDATA 'PrintNum\log.txt')" -ForegroundColor Yellow
        }
    }
}

# ---------- расширение и браузер ----------
Write-Host ""
Write-Host "  Расширение обновлено в: $extDir" -ForegroundColor Cyan
Write-Host "  На странице расширений нажмите «Обновить» у PrintNum и перезагрузите вкладку Ozon (F5)."
Write-Host ""

try { Set-Clipboard -Value $extDir -ErrorAction SilentlyContinue } catch { }

if (-not $NoBrowser) {
    $browser = Find-Browser
    if ($browser) {
        $url = if ($browser -like "*msedge*") {
            "edge://extensions/"
        } elseif ($browser -like "*Opera*" -or $browser -like "*opera*") {
            "opera://extensions/"
        } else {
            "chrome://extensions/"
        }
        Start-Process -FilePath $browser -ArgumentList $url
    } else {
        Write-Host "  Браузер не найден — откройте chrome://extensions вручную." -ForegroundColor Yellow
    }
}

Remove-Item $tmpDir -Recurse -Force -ErrorAction SilentlyContinue

Write-Host "  Готово." -ForegroundColor Green
Write-Host ""
