# update-extension.ps1 — скачать архив расширения PrintNum и заменить файлы
# в папке, из которой оно сейчас загружено в браузере.
#
# Запускается локальной службой PrintNum (POST /update/extension) или вручную:
#   powershell -ExecutionPolicy Bypass -File update-extension.ps1 -Version 2.6.0
#
# Что делает:
#   1. Находит текущую распакованную папку расширения по настройкам
#      Chrome/Edge/Supermium/Opera/Chromium (или берёт -ExtensionDir);
#   2. Скачивает printnum-extension-<version>.zip из GitHub Releases;
#   3. Распаковывает во временную папку, проверяет manifest.json;
#   4. Заменяет файлы расширения целиком (старая папка — во временный backup,
#      при ошибке возвращается на место).
#
# Chrome Web Store-версию не трогает: такие расширения обновляет браузер.

param(
    [string]$Version = "",
    [string]$Url = "",
    [string]$ExtensionDir = ""
)

$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
try {
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
} catch { }

$repo = "SergeiKabak/cPrintNum"
$logPath = Join-Path $env:TEMP "printnum-update-extension.log"

function Write-Log([string]$text) {
    $line = ("{0} {1}" -f (Get-Date -Format "yyyy-MM-dd HH:mm:ss"), $text)
    try { Add-Content -Path $logPath -Value $line -Encoding UTF8 } catch { }
}

function Find-ExtensionDirFromBrowsers {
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
                                return $extPath
                            }
                        } catch { }
                    }
                } catch { }
            }
        }
    }
    return $null
}

function Normalize-PathText([string]$p) {
    if (-not $p) { return "" }
    return $p.Trim().TrimEnd('\', '/')
}

try {
    Write-Log "=== update-extension start (version='$Version', url='$Url') ==="

    if (-not $Version -or $Version -notmatch '^[0-9A-Za-z][0-9A-Za-z._-]{0,63}$') {
        throw "Некорректная версия: '$Version'"
    }
    $Version = $Version.Trim()
    if ($Url) {
        $allowedPrefix = "https://github.com/$repo/releases/download/"
        if (-not $Url.StartsWith($allowedPrefix, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Недопустимый URL архива расширения"
        }
        if ($Url -notmatch '^[A-Za-z0-9._~:/?#&=+%-]+$') {
            throw "Недопустимые символы в URL архива расширения"
        }
    } else {
        $Url = "https://github.com/$repo/releases/download/v$Version/printnum-extension-$Version.zip"
    }

    $dest = Normalize-PathText $ExtensionDir
    if (-not $dest -or -not (Test-Path (Join-Path $dest "manifest.json"))) {
        $dest = Find-ExtensionDirFromBrowsers
    }
    if (-not $dest) {
        $candidate = Join-Path $PSScriptRoot "extension"
        if (Test-Path (Join-Path $candidate "manifest.json")) {
            $dest = $candidate
        }
    }
    if (-not $dest) {
        $candidate = Join-Path $env:LOCALAPPDATA "PrintNum\extension"
        if (Test-Path (Join-Path $candidate "manifest.json")) {
            $dest = $candidate
        }
    }
    if (-not $dest -or -not (Test-Path (Join-Path $dest "manifest.json"))) {
        throw "Не найдена папка установленного расширения PrintNum"
    }
    $dest = Normalize-PathText $dest

    # Chrome Web Store кладёт расширение в ...\Extensions\<id>\<version>_0.
    # Его нужно обновлять через браузер, а не заменой файлов.
    if ($dest -match '[\\/]Extensions[\\/]') {
        throw "Расширение установлено из Chrome Web Store — его обновляет браузер"
    }

    Write-Log "Extension dir: $dest"
    Write-Log "Download: $Url"

    $tmpRoot = Join-Path $env:TEMP ("printnum-ext-update-" + [Guid]::NewGuid().ToString("N"))
    $zipPath = Join-Path $tmpRoot "extension.zip"
    $extractDir = Join-Path $tmpRoot "extract"
    $stagingDir = Join-Path (Split-Path $dest -Parent) ("extension.new-" + [Guid]::NewGuid().ToString("N"))
    $backupDir = Join-Path (Split-Path $dest -Parent) ("extension.old-" + [Guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Path $tmpRoot -Force | Out-Null

    try {
        Invoke-WebRequest -UseBasicParsing -Uri $Url -OutFile $zipPath -TimeoutSec 120
        $len = (Get-Item $zipPath).Length
        if ($len -lt 1000) { throw "Скачанный архив слишком маленький ($len байт)" }

        Expand-Archive -Path $zipPath -DestinationPath $extractDir -Force
        $manifestPath = Join-Path $extractDir "manifest.json"
        if (-not (Test-Path $manifestPath)) {
            # Иногда архив может содержать одну вложенную папку — ищем manifest.json.
            $found = Get-ChildItem $extractDir -Recurse -Filter "manifest.json" -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($found -and (Test-Path (Join-Path $found.DirectoryName "manifest.json"))) {
                $extractDir = $found.DirectoryName
                $manifestPath = Join-Path $extractDir "manifest.json"
            }
        }
        if (-not (Test-Path $manifestPath)) { throw "В архиве нет manifest.json" }

        try {
            $m = Get-Content -Raw -Encoding UTF8 $manifestPath | ConvertFrom-Json
            $archiveVersion = ""
            if ($m.version_name) { $archiveVersion = [string]$m.version_name }
            elseif ($m.version) { $archiveVersion = [string]$m.version }
            Write-Log "Archive manifest version: $archiveVersion"
            if ($archiveVersion -and ($archiveVersion -ne $Version)) {
                Write-Log "WARN: requested $Version, archive has $archiveVersion"
            }
        } catch {
            throw "В архиве некорректный manifest.json: $($_.Exception.Message)"
        }

        # Готовим новую папку рядом с текущей (на том же диске).
        New-Item -ItemType Directory -Path $stagingDir -Force | Out-Null
        Copy-Item -Path (Join-Path $extractDir "*") -Destination $stagingDir -Recurse -Force

        # Замена: старую -> backup, новую -> на её место. При сбое откатываем.
        $movedOld = $false
        try {
            Move-Item -Path $dest -Destination $backupDir -Force
            $movedOld = $true
            Move-Item -Path $stagingDir -Destination $dest -Force
            # Если staging на другом диске, Move-Item мог скопировать — чистим.
            if (Test-Path $stagingDir) { Remove-Item $stagingDir -Recurse -Force -ErrorAction SilentlyContinue }
            if ($movedOld) { Remove-Item $backupDir -Recurse -Force -ErrorAction SilentlyContinue }
        } catch {
            if ($movedOld -and -not (Test-Path $dest) -and (Test-Path $backupDir)) {
                try { Move-Item -Path $backupDir -Destination $dest -Force } catch { }
            }
            throw
        }

        Write-Log "OK: extension updated at $dest"
        Write-Host ("PrintNum extension updated: {0} -> {1}" -f $dest, $Version)
        exit 0
    } finally {
        if (Test-Path $tmpRoot) { Remove-Item $tmpRoot -Recurse -Force -ErrorAction SilentlyContinue }
        if (Test-Path $stagingDir) { Remove-Item $stagingDir -Recurse -Force -ErrorAction SilentlyContinue }
    }
} catch {
    $msg = $_.Exception.Message
    Write-Log ("ERROR: " + $msg)
    Write-Host ("ERROR: " + $msg) -ForegroundColor Red
    exit 1
}
