# Installs Safe Sentinel from this package directory as a Windows service.
# Run from an elevated PowerShell prompt:
#   .\packaging\windows\install-service.ps1 [-Port 8080] [-OpenFirewall]
param(
  [string]$InstallDir = (Join-Path $env:ProgramFiles "SafeSentinel"),
  [string]$DataDir = (Join-Path $env:ProgramData "SafeSentinel"),
  [string]$ServiceName = "SafeSentinel",
  [int]$Port = 8080,
  [string]$SourceDir = "",
  [string]$SetupToken = "",
  [switch]$OpenFirewall,
  [switch]$Kiosk,
  [switch]$SkipCopy
)

$ErrorActionPreference = "Stop"
$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
  throw "Run this script from an elevated (Administrator) PowerShell prompt."
}

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
if ([string]::IsNullOrWhiteSpace($SourceDir)) {
  $SourceDir = (Resolve-Path (Join-Path $scriptDir "..\..")).Path
}

if (-not $SkipCopy) {
  $sourceBin = Join-Path $SourceDir "bin"
  if (-not (Test-Path (Join-Path $sourceBin "safe-sentinel.exe"))) {
    throw "Package bin directory not found at $sourceBin (use -SourceDir or -SkipCopy)."
  }
  New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null
  foreach ($item in @("bin", "web", "licenses", "models", "configs")) {
    $from = Join-Path $SourceDir $item
    if (Test-Path $from) {
      Copy-Item -Path $from -Destination $InstallDir -Recurse -Force
    }
  }
  foreach ($file in @("README.md", "THIRD_PARTY_NOTICES.md")) {
    $from = Join-Path $SourceDir $file
    if (Test-Path $from) { Copy-Item -Path $from -Destination $InstallDir -Force }
  }
  $docsFrom = Join-Path $SourceDir "docs"
  if (Test-Path $docsFrom) { Copy-Item -Path $docsFrom -Destination $InstallDir -Recurse -Force }
  $packFrom = Join-Path $SourceDir "packaging"
  if (Test-Path $packFrom) { Copy-Item -Path $packFrom -Destination $InstallDir -Recurse -Force }
}

New-Item -ItemType Directory -Force -Path $DataDir | Out-Null
$configPath = Join-Path $DataDir "sentinel.json"
if (-not (Test-Path $configPath)) {
  $example = Join-Path $InstallDir "configs\sentinel.example.json"
  if (-not (Test-Path $example)) { throw "Example config not found at $example." }
  $configText = Get-Content -Raw -Path $example
  $modelPath = ((Join-Path $InstallDir "models\dfine_nano.onnx") -replace "\\", "/")
  $configText = $configText.Replace('"models/dfine_nano.onnx"', '"' + $modelPath + '"')
  Set-Content -Path $configPath -Value $configText -Encoding UTF8
}

# Allow the LocalService account to read/write the data directory.
& icacls $DataDir /grant "*S-1-5-19:(OI)(CI)M" /T /Q | Out-Null

# First-run setup token: prefer the supplied value, then an existing token file,
# otherwise generate one and expose it to the service via the machine environment.
$tokenFile = Join-Path $DataDir "setup-token.txt"
if ([string]::IsNullOrWhiteSpace($SetupToken)) {
  if (Test-Path $tokenFile) {
    $SetupToken = (Get-Content -Raw -Path $tokenFile).Trim()
  } else {
    $bytes = New-Object byte[] 24
    [Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($bytes)
    $SetupToken = ([BitConverter]::ToString($bytes) -replace "-", "").ToLowerInvariant()
    Set-Content -Path $tokenFile -Value $SetupToken -Encoding ASCII
    & icacls $tokenFile /inheritance:r /grant:r "*S-1-5-18:F" "*S-1-5-32-544:F" | Out-Null
  }
}
[Environment]::SetEnvironmentVariable("SAFE_SENTINEL_SETUP_TOKEN", $SetupToken, "Machine")

$binary = Join-Path $InstallDir "bin\safe-sentinel.exe"
if (-not (Test-Path $binary)) { throw "Installed binary not found at $binary." }
$binPath = '"{0}" --config "{1}" --data-dir "{2}" --bind 0.0.0.0 --port {3}' -f $binary, $configPath, $DataDir, $Port

& sc.exe query $ServiceName *> $null
if ($LASTEXITCODE -eq 0) {
  & sc.exe stop $ServiceName *> $null
  Start-Sleep -Seconds 2
  & sc.exe config $ServiceName binPath= $binPath start= auto obj= "NT AUTHORITY\LocalService" DisplayName= "Safe Sentinel" | Out-Null
} else {
  & sc.exe create $ServiceName binPath= $binPath start= auto obj= "NT AUTHORITY\LocalService" DisplayName= "Safe Sentinel" | Out-Null
  if ($LASTEXITCODE -ne 0) { throw "Failed to create service $ServiceName." }
}
& sc.exe description $ServiceName "Safe Sentinel CCTV anomaly detection node" | Out-Null

if ($OpenFirewall) {
  $ruleName = "Safe Sentinel Web UI ($Port)"
  $existing = Get-NetFirewallRule -DisplayName $ruleName -ErrorAction SilentlyContinue
  if (-not $existing) {
    New-NetFirewallRule -DisplayName $ruleName -Direction Inbound -Protocol TCP -LocalPort $Port -Profile Private -Action Allow | Out-Null
  }
}

# Start Menu shortcut to the native desktop app attached to the local service.
# When the desktop executable is absent, fall back to opening the web UI URL.
try {
  $shortcutPath = Join-Path $env:ProgramData "Microsoft\Windows\Start Menu\Programs\Safe Sentinel.lnk"
  $shell = New-Object -ComObject WScript.Shell
  $shortcut = $shell.CreateShortcut($shortcutPath)
  $desktopExe = Join-Path $InstallDir "bin\safe-sentinel-desktop.exe"
  if (Test-Path $desktopExe) {
    $shortcut.TargetPath = $desktopExe
    $shortcut.Arguments = '--attach "http://127.0.0.1:{0}/"' -f $Port
    if ($Kiosk) { $shortcut.Arguments += " --kiosk" }
    $shortcut.WorkingDirectory = $InstallDir
    $shortcut.IconLocation = "$desktopExe,0"
    $shortcut.Description = "Safe Sentinel desktop app"
  } else {
    if ($Kiosk) { Write-Warning "Kiosk mode needs bin\safe-sentinel-desktop.exe; shortcut opens the web UI instead." }
    $shortcut.TargetPath = "http://127.0.0.1:$Port/"
    $shortcut.Description = "Safe Sentinel Web UI"
  }
  $shortcut.Save()
} catch {
  Write-Warning "Could not create Start Menu shortcut: $_"
}

& sc.exe start $ServiceName | Out-Null
Start-Sleep -Seconds 2
Write-Host ""
Write-Host "Safe Sentinel installed."
Write-Host "  Service : $ServiceName (runs as NT AUTHORITY\LocalService)"
Write-Host "  Install : $InstallDir"
Write-Host "  Data    : $DataDir"
Write-Host "  Config  : $configPath"
Write-Host "  Web UI  : http://localhost:$Port/ (private firewall rule only if -OpenFirewall was used)"
Write-Host "  Desktop : `"$InstallDir\bin\safe-sentinel-desktop.exe`" --attach http://127.0.0.1:$Port/ (Start Menu shortcut)"
Write-Host "  Setup token (first run only): $SetupToken"
Write-Host "  1. Place the detector model at $InstallDir\models\dfine_nano.onnx and verify its SHA-256."
Write-Host "  2. Edit $configPath and set camera/alert environment variables (Machine scope) or use the encrypted secret store."
Write-Host "  3. Restart the service after config/model changes: Restart-Service $ServiceName"
