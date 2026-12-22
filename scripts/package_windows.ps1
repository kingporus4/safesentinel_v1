# Builds the portable Windows x64 package (zip) from a build directory.
# Usage: pwsh scripts/package_windows.ps1 [-BuildDir build/windows-msvc-release] [-OutDir dist]
param(
  [string]$BuildDir = "build/windows-msvc-release",
  [string]$OutDir = "dist"
)
$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
if (-not [System.IO.Path]::IsPathRooted($BuildDir)) { $BuildDir = Join-Path $root $BuildDir }
if (-not [System.IO.Path]::IsPathRooted($OutDir)) { $OutDir = Join-Path $root $OutDir }
$binDir = Join-Path $BuildDir "bin"

$versionLine = Select-String -Path (Join-Path $root "CMakeLists.txt") -Pattern '^\s*VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)' | Select-Object -First 1
if (-not $versionLine) { throw "cannot determine project version from CMakeLists.txt" }
$version = $versionLine.Matches[0].Groups[1].Value
$gitSha = "unknown"
try { $gitSha = (& git -C $root rev-parse --short=12 HEAD 2>$null); if ($LASTEXITCODE -ne 0) { $gitSha = "unknown" } } catch { }
$name = "safe-sentinel-$version-windows-x64"
$stage = Join-Path $OutDir $name
if (Test-Path $stage) { Remove-Item -Path $stage -Recurse -Force }
New-Item -ItemType Directory -Force -Path $stage | Out-Null

$required = @("safe-sentinel.exe", "sentinel-media-child.exe")
foreach ($file in $required) {
  if (-not (Test-Path (Join-Path $binDir $file))) { throw "missing build output: $(Join-Path $binDir $file)" }
}
$stageBin = Join-Path $stage "bin"
New-Item -ItemType Directory -Force -Path $stageBin | Out-Null
foreach ($file in $required) { Copy-Item (Join-Path $binDir $file) $stageBin }
foreach ($dll in @("avformat-62.dll", "avcodec-62.dll", "avutil-60.dll", "swscale-9.dll", "swresample-6.dll", "onnxruntime.dll")) {
  $path = Join-Path $binDir $dll
  if (Test-Path $path) { Copy-Item $path $stageBin }
}
# Bundle VC++ runtime DLLs when the MSVC redistributable directory is present.
if ($env:VCToolsRedistDir) {
  $crtDir = Join-Path $env:VCToolsRedistDir "x64\Microsoft.VC143.CRT"
  if (Test-Path $crtDir) {
    Get-ChildItem -Path $crtDir -Filter "*.dll" | ForEach-Object { Copy-Item $_.FullName $stageBin }
  }
} else {
  Write-Warning "VCToolsRedistDir not set; VC++ runtime DLLs were not bundled (target needs VC++ Redistributable)."
}

foreach ($dir in @("web", "licenses", "docs", "configs")) {
  $from = Join-Path $root $dir
  if (Test-Path $from) { Copy-Item -Path $from -Destination (Join-Path $stage $dir) -Recurse -Force }
}
New-Item -ItemType Directory -Force -Path (Join-Path $stage "models") | Out-Null
Copy-Item (Join-Path $root "models\manifest.json") (Join-Path $stage "models\manifest.json")
Copy-Item (Join-Path $root "README.md") $stage
Copy-Item (Join-Path $root "THIRD_PARTY_NOTICES.md") $stage
Copy-Item -Path (Join-Path $root "packaging") -Destination (Join-Path $stage "packaging") -Recurse -Force
$share = Join-Path $stage "share"
New-Item -ItemType Directory -Force -Path $share | Out-Null
Set-Content -Path (Join-Path $share "version.txt") -Value ("version={0}`ngit_sha={1}`nbuilt_utc={2}" -f $version, $gitSha, (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")) -Encoding ASCII
$sbom = Join-Path $OutDir "sbom.cdx.json"
if (Test-Path $sbom) { Copy-Item $sbom (Join-Path $stage "sbom.cdx.json") }

$zipPath = Join-Path $OutDir "$name.zip"
if (Test-Path $zipPath) { Remove-Item -Path $zipPath -Force }
Compress-Archive -Path (Join-Path $stage "*") -DestinationPath $zipPath -Force
Remove-Item -Path $stage -Recurse -Force
Write-Host "Packaged: $zipPath"
