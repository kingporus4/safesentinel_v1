# Stops and removes the Safe Sentinel Windows service. By default the data
# directory is preserved; pass -RemoveData to delete events, clips and config.
param(
  [string]$InstallDir = (Join-Path $env:ProgramFiles "SafeSentinel"),
  [string]$DataDir = (Join-Path $env:ProgramData "SafeSentinel"),
  [string]$ServiceName = "SafeSentinel",
  [int]$Port = 8080,
  [switch]$RemoveData,
  [switch]$CloseFirewall
)

$ErrorActionPreference = "Stop"
$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
  throw "Run this script from an elevated (Administrator) PowerShell prompt."
}

& sc.exe query $ServiceName *> $null
if ($LASTEXITCODE -eq 0) {
  & sc.exe stop $ServiceName *> $null
  Start-Sleep -Seconds 2
  & sc.exe delete $ServiceName *> $null
  Write-Host "Service $ServiceName removed."
}

Get-Process -Name "safe-sentinel-desktop" -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue

if ($CloseFirewall) {
  $ruleName = "Safe Sentinel Web UI ($Port)"
  Get-NetFirewallRule -DisplayName $ruleName -ErrorAction SilentlyContinue | Remove-NetFirewallRule -ErrorAction SilentlyContinue
}

[Environment]::SetEnvironmentVariable("SAFE_SENTINEL_SETUP_TOKEN", $null, "Machine")
try {
  $shortcutPath = Join-Path $env:ProgramData "Microsoft\Windows\Start Menu\Programs\Safe Sentinel.lnk"
  if (Test-Path $shortcutPath) { Remove-Item -Path $shortcutPath -Force }
} catch { }

if (Test-Path $InstallDir) {
  Remove-Item -Path $InstallDir -Recurse -Force
  Write-Host "Removed $InstallDir."
}

if ($RemoveData) {
  if (Test-Path $DataDir) {
    Remove-Item -Path $DataDir -Recurse -Force
    Write-Host "Removed data directory $DataDir."
  }
} else {
  Write-Host "Data directory preserved: $DataDir (pass -RemoveData to delete events, clips and config)."
}
