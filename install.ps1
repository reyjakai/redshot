<#
.SYNOPSIS
    Installs Redshot (Windows x64) into %LOCALAPPDATA%\Programs\Redshot with zero UAC,
    strict fail-closed SHA-256 verification, Start Menu shortcut, Add/Remove Programs
    uninstaller, tray autostart, and PrintScreen key setup.
.EXAMPLE
    irm https://raw.githubusercontent.com/reyjakai/redshot/main/install.ps1 | iex
#>
param(
    [string]$Version = "latest",
    [switch]$KeepSnippingTool,
    [switch]$NoAutostart,
    [switch]$NoLaunch
)

$ErrorActionPreference = "Stop"
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$Repo = "reyjakai/redshot"
$InstallDir = Join-Path $env:LOCALAPPDATA "Programs\Redshot"
$ExePath = Join-Path $InstallDir "redshot.exe"
$UninstallScript = Join-Path $InstallDir "uninstall.ps1"

Write-Host ""
Write-Host "  Redshot Installer (Native Blood Screenshot & Annotation Editor)" -ForegroundColor Red
Write-Host "  ---------------------------------------------------------------" -ForegroundColor DarkGray

# 1. Resolve release metadata
$apiUrl = if ($Version -eq "latest") {
    "https://api.github.com/repos/$Repo/releases/latest"
} else {
    $tag = if ($Version.StartsWith("v")) { $Version } else { "v$Version" }
    "https://api.github.com/repos/$Repo/releases/tags/$tag"
}

Write-Host "[1/5] Fetching release info from GitHub..." -ForegroundColor Cyan
$headers = @{ "User-Agent" = "Redshot-Installer" }
$rel = Invoke-RestMethod -Uri $apiUrl -Headers $headers
$verTag = $rel.tag_name
$verNum = $verTag.TrimStart("v")

$exeAsset = $rel.assets | Where-Object { $_.name -eq "redshot.exe" } | Select-Object -First 1
if (-not $exeAsset) {
    throw "Release $verTag does not contain redshot.exe"
}
$sumsAsset = $rel.assets | Where-Object { $_.name -eq "SHA256SUMS.txt" } | Select-Object -First 1
if (-not $sumsAsset) {
    throw "Release $verTag is missing SHA256SUMS.txt — refusing unverified install"
}

# 2. Download to temp & strictly verify SHA-256 (fail-closed!)
New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null
$tmpExe = Join-Path $InstallDir "redshot.exe.download"

Write-Host "[2/5] Downloading Redshot $verTag ($([Math]::Round($exeAsset.size / 1024, 0)) KiB)..." -ForegroundColor Cyan
Invoke-WebRequest -Uri $exeAsset.browser_download_url -OutFile $tmpExe -UseBasicParsing -Headers $headers

$sumsText = (Invoke-WebRequest -Uri $sumsAsset.browser_download_url -UseBasicParsing -Headers $headers).Content
$expectedLine = ($sumsText -split "`r?`n") | Where-Object { $_.Trim() -match "^[0-9a-fA-F]{64}\s+\*?redshot\.exe$" } | Select-Object -First 1
if (-not $expectedLine) {
    Remove-Item -Force $tmpExe -ErrorAction SilentlyContinue
    throw "SHA256SUMS.txt does not contain a valid checksum entry for redshot.exe"
}
$expectedHash = ($expectedLine.Trim() -split "\s+")[0].ToLower()
$actualHash = (Get-FileHash -Algorithm SHA256 $tmpExe).Hash.ToLower()
if ($actualHash -ne $expectedHash) {
    Remove-Item -Force $tmpExe -ErrorAction SilentlyContinue
    throw "SHA-256 mismatch! Expected $expectedHash, got $actualHash"
}
Write-Host "      SHA-256 verified ($($actualHash.Substring(0, 16))...)" -ForegroundColor Green

# 3. Stop running Redshot cleanly (if upgrading) and place binary
Write-Host "[3/5] Installing to $InstallDir..." -ForegroundColor Cyan
Get-Process -Name "redshot" -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 200
Move-Item -Force $tmpExe $ExePath

# Write clean uninstaller (also removes config and restores Snipping Tool PrintScreen setting)
$configDir = Join-Path $env:LOCALAPPDATA "Redshot"
@"
`$ErrorActionPreference = 'SilentlyContinue'
Get-Process -Name 'redshot' | Stop-Process -Force
Start-Sleep -Milliseconds 200
Remove-ItemProperty -Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run' -Name 'Redshot'
Remove-Item -Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Redshot' -Recurse -Force
Remove-Item -Path (Join-Path `$env:APPDATA 'Microsoft\Windows\Start Menu\Programs\Redshot.lnk') -Force
Set-ItemProperty -Path 'HKCU:\Control Panel\Keyboard' -Name 'PrintScreenKeyForSnippingEnabled' -Value 1 -Type DWord
Remove-Item -Path '$configDir' -Recurse -Force
Set-Location `$env:TEMP
Remove-Item -Path '$InstallDir' -Recurse -Force
Write-Host 'Redshot uninstalled cleanly.' -ForegroundColor Green
"@ | Set-Content -Encoding UTF8 $UninstallScript

# 4. Create Start Menu shortcut, Add/Remove Programs entry, Autostart, and PrintScreen claim
Write-Host "[4/5] Configuring Start Menu, PrintScreen hotkey, and tray autostart..." -ForegroundColor Cyan
$shortcutPath = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\Redshot.lnk"
$wsh = New-Object -ComObject WScript.Shell
$sc = $wsh.CreateShortcut($shortcutPath)
$sc.TargetPath = $ExePath
$sc.WorkingDirectory = $InstallDir
$sc.IconLocation = "$ExePath,0"
$sc.Description = "Redshot - Native Blood Screenshot & Annotation Editor"
$sc.Save()

$uninstReg = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Redshot"
New-Item -Path $uninstReg -Force | Out-Null
$sizeKB = [int][Math]::Ceiling((Get-Item $ExePath).Length / 1024)
Set-ItemProperty -Path $uninstReg -Name "DisplayName" -Value "Redshot"
Set-ItemProperty -Path $uninstReg -Name "DisplayVersion" -Value $verNum
Set-ItemProperty -Path $uninstReg -Name "Publisher" -Value "reyjakai"
Set-ItemProperty -Path $uninstReg -Name "DisplayIcon" -Value "$ExePath,0"
Set-ItemProperty -Path $uninstReg -Name "InstallLocation" -Value $InstallDir
Set-ItemProperty -Path $uninstReg -Name "URLInfoAbout" -Value "https://github.com/$Repo"
Set-ItemProperty -Path $uninstReg -Name "EstimatedSize" -Value $sizeKB -Type DWord
Set-ItemProperty -Path $uninstReg -Name "NoModify" -Value 1 -Type DWord
Set-ItemProperty -Path $uninstReg -Name "NoRepair" -Value 1 -Type DWord
Set-ItemProperty -Path $uninstReg -Name "UninstallString" -Value "powershell.exe -NoProfile -ExecutionPolicy Bypass -File `"$UninstallScript`""

if (-not $NoAutostart) {
    Set-ItemProperty -Path "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run" -Name "Redshot" -Value "`"$ExePath`" --tray"
}

if (-not $KeepSnippingTool) {
    $kbPath = "HKCU:\Control Panel\Keyboard"
    if (-not (Test-Path $kbPath)) { New-Item -Path $kbPath -Force | Out-Null }
    Set-ItemProperty -Path $kbPath -Name "PrintScreenKeyForSnippingEnabled" -Value 0 -Type DWord
    Write-Host "      Disabled Windows 11 Snipping Tool hijack on PrintScreen." -ForegroundColor Green
}

# 5. Launch in tray
if (-not $NoLaunch) {
    Write-Host "[5/5] Launching Redshot in the system tray..." -ForegroundColor Cyan
    Start-Process -FilePath $ExePath -ArgumentList "--tray" -WorkingDirectory $InstallDir
} else {
    Write-Host "[5/5] Install complete (--NoLaunch specified)." -ForegroundColor Cyan
}

Write-Host ""
Write-Host "  Redshot $verTag is installed and running in your system tray!" -ForegroundColor Green
Write-Host "  - Press PrintScreen (or Ctrl+Alt+S) anytime to capture a region" -ForegroundColor White
Write-Host "  - Press Ctrl+Shift+O for instant offline OCR text copy" -ForegroundColor White
Write-Host "  - Right-click the red tray icon for Editor, Settings, or Exit" -ForegroundColor White
Write-Host "  - Uninstall anytime from Windows Settings -> Installed Apps -> Redshot" -ForegroundColor DarkGray
Write-Host ""
