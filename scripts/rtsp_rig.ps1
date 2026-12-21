#requires -Version 5.1
<#
.SYNOPSIS
Local RTSP loop rig for Phase 1 media ingest (Windows): MediaMTX + FFmpeg publisher.

.DESCRIPTION
Starts a pinned MediaMTX RTSP server (v1.22.1, checksum verified) and a looped
FFmpeg publisher that pushes tests/fixtures/video/sample_160x90_10fps.mp4 to
rtsp://127.0.0.1:<Port>/live. By default reads require viewer:viewpass so the
auth-failure path can be exercised with -Action auth-fail-probe. Pass -NoAuth
for an anonymous rig (use -NoAuth consistently for start/probe).

.EXAMPLE
  pwsh scripts/rtsp_rig.ps1 start
  pwsh scripts/rtsp_rig.ps1 probe
  pwsh scripts/rtsp_rig.ps1 auth-fail-probe
  pwsh scripts/rtsp_rig.ps1 stop
#>
param(
  [ValidateSet('start', 'stop', 'status', 'probe', 'auth-fail-probe')]
  [string]$Action = 'start',
  [int]$Port = 8554,
  [switch]$NoAuth,
  [string]$BuildDir = '',
  [int]$Frames = 10,
  [int]$TimeoutSec = 20,
  [string]$Fixture = ''
)

$ErrorActionPreference = 'Stop'

$RepoRoot = Split-Path -Parent $PSScriptRoot
$RigRoot = Join-Path $RepoRoot '.tools\rig'
$MtxVersion = 'v1.22.1'
$MtxUrl = "https://github.com/bluenviron/mediamtx/releases/download/$MtxVersion/mediamtx_v1.22.1_windows_amd64.zip"
$MtxSha = '6e089bab90e6bc95ac1493665935c27c6f0c317df085785f14ed704c366b80a2'
$MtxDir = Join-Path $RigRoot 'mediamtx-v1.22.1'
$MtxExe = Join-Path $MtxDir 'mediamtx.exe'
$ConfigPath = Join-Path $RigRoot 'mediamtx.generated.yml'
$MtxPidFile = Join-Path $RigRoot 'mediamtx.pid'
$FfmpegPidFile = Join-Path $RigRoot 'ffmpeg.pid'

function Ensure-MediaMtx {
  if (Test-Path -LiteralPath $MtxExe) { return }
  New-Item -ItemType Directory -Force -Path $RigRoot, $MtxDir, (Join-Path $RigRoot 'downloads') | Out-Null
  $zip = Join-Path $RigRoot 'downloads\mediamtx_v1.22.1_windows_amd64.zip'
  if (-not (Test-Path -LiteralPath $zip)) {
    Write-Host "Downloading MediaMTX $MtxVersion ..."
    Invoke-WebRequest -Uri $MtxUrl -OutFile $zip -UseBasicParsing
  }
  $hash = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant()
  if ($hash -ne $MtxSha) { throw "MediaMTX checksum mismatch: $hash" }
  $extract = Join-Path $RigRoot 'mediamtx-extract'
  if (Test-Path -LiteralPath $extract) { Remove-Item -LiteralPath $extract -Recurse -Force }
  Expand-Archive -LiteralPath $zip -DestinationPath $extract -Force
  $found = Get-ChildItem -LiteralPath $extract -Recurse -Filter 'mediamtx*.exe' | Select-Object -First 1
  if (-not $found) { throw 'mediamtx.exe was not found in the downloaded archive' }
  Copy-Item -LiteralPath $found.FullName -Destination $MtxExe -Force
}

function Write-RigConfig {
  New-Item -ItemType Directory -Force -Path $RigRoot | Out-Null
  if ($NoAuth) {
    $users = @"
authInternalUsers:
  - user: any
    pass:
    ips: []
    permissions:
      - action: publish
      - action: read
"@
  } else {
    $users = @"
authInternalUsers:
  - user: any
    pass:
    ips: []
    permissions:
      - action: publish
  - user: viewer
    pass: viewpass
    ips: []
    permissions:
      - action: read
"@
  }
  $content = @"
logLevel: warn
rtspAddress: 127.0.0.1:$Port
rtmp: false
hls: false
webrtc: false
srt: false
api: false
metrics: false
pprof: false
playback: false
authMethod: internal
$users
paths:
  all_others:
"@
  Set-Content -LiteralPath $ConfigPath -Value $content -Encoding ASCII
}

function Stop-FromPidFile([string]$File) {
  if (-not (Test-Path -LiteralPath $File)) { return }
  $procId = Get-Content -LiteralPath $File -ErrorAction SilentlyContinue | Select-Object -First 1
  if ($procId) {
    Stop-Process -Id ([int]$procId) -Force -ErrorAction SilentlyContinue
  }
  Remove-Item -LiteralPath $File -Force -ErrorAction SilentlyContinue
}

function Test-PidFile([string]$File) {
  if (-not (Test-Path -LiteralPath $File)) { return $null }
  $procId = Get-Content -LiteralPath $File -ErrorAction SilentlyContinue | Select-Object -First 1
  if (-not $procId) { return $null }
  $proc = Get-Process -Id ([int]$procId) -ErrorAction SilentlyContinue
  if ($proc) { return $proc }
  return $null
}

function Wait-Port([int]$PortNumber, [int]$TimeoutMs) {
  $deadline = (Get-Date).AddMilliseconds($TimeoutMs)
  while ((Get-Date) -lt $deadline) {
    $client = New-Object System.Net.Sockets.TcpClient
    try {
      $iar = $client.BeginConnect('127.0.0.1', $PortNumber, $null, $null)
      if ($iar.AsyncWaitHandle.WaitOne(200) -and $client.Connected) { return $true }
    } catch {
    } finally {
      $client.Close()
    }
    Start-Sleep -Milliseconds 100
  }
  return $false
}

function Resolve-Probe {
  if ($BuildDir) {
    $candidate = Join-Path $BuildDir 'bin\sentinel-rig-probe.exe'
    if (Test-Path -LiteralPath $candidate) { return $candidate }
  }
  $found = Get-ChildItem -Path (Join-Path $RepoRoot 'build') -Recurse -Filter 'sentinel-rig-probe.exe' -ErrorAction SilentlyContinue
  $first = $found | Select-Object -First 1
  if ($first) { return $first.FullName }
  throw 'sentinel-rig-probe.exe not found. Build it first: cmake --build --preset windows-mingw-release --target sentinel-rig-probe'
}

function Get-RigUrl([bool]$Broken) {
  if ($NoAuth) {
    if ($Broken) { throw '-Action auth-fail-probe requires auth; do not pass -NoAuth' }
    return "rtsp://127.0.0.1:$Port/live"
  }
  if ($Broken) { return "rtsp://viewer:wrongpass@127.0.0.1:$Port/live" }
  return "rtsp://viewer:viewpass@127.0.0.1:$Port/live"
}

switch ($Action) {
  'start' {
    $ffmpegCommand = Get-Command ffmpeg -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $ffmpegCommand) { throw 'ffmpeg CLI not found on PATH (needed as the rig publisher)' }
    if (-not $Fixture) { $Fixture = Join-Path $RepoRoot 'tests\fixtures\video\sample_160x90_10fps.mp4' }
    if (-not (Test-Path -LiteralPath $Fixture)) { throw "Fixture not found: $Fixture" }

    Stop-FromPidFile $FfmpegPidFile
    Stop-FromPidFile $MtxPidFile
    Ensure-MediaMtx
    Write-RigConfig

    $mtx = Start-Process -FilePath $MtxExe -ArgumentList @("`"$ConfigPath`"") -WindowStyle Hidden -WorkingDirectory $RigRoot -PassThru `
      -RedirectStandardOutput (Join-Path $RigRoot 'mediamtx.out.log') `
      -RedirectStandardError (Join-Path $RigRoot 'mediamtx.err.log')
    Set-Content -LiteralPath $MtxPidFile -Value $mtx.Id
    if (-not (Wait-Port $Port 5000)) { throw "MediaMTX did not start listening on port $Port (see $RigRoot\mediamtx.err.log)" }

    $publisherArgs = @('-hide_banner', '-loglevel', 'warning', '-re', '-stream_loop', '-1', '-i', "`"$Fixture`"",
      '-c', 'copy', '-rtsp_transport', 'tcp', '-f', 'rtsp', "rtsp://127.0.0.1:$Port/live")
    $publisher = Start-Process -FilePath $ffmpegCommand.Source -ArgumentList $publisherArgs -WindowStyle Hidden -WorkingDirectory $RigRoot -PassThru `
      -RedirectStandardOutput (Join-Path $RigRoot 'ffmpeg.out.log') `
      -RedirectStandardError (Join-Path $RigRoot 'ffmpeg.err.log')
    Set-Content -LiteralPath $FfmpegPidFile -Value $publisher.Id
    Start-Sleep -Milliseconds 800

    Write-Host "RTSP rig started (MediaMTX $MtxVersion, publisher PID $($publisher.Id))."
    Write-Host "  good URL: $(Get-RigUrl $false)"
    if (-not $NoAuth) { Write-Host "  bad-auth URL: $(Get-RigUrl $true)" }
    Write-Host "Logs: $RigRoot"
  }
  'stop' {
    Stop-FromPidFile $FfmpegPidFile
    Stop-FromPidFile $MtxPidFile
    Write-Host 'RTSP rig stopped.'
  }
  'status' {
    $mtx = Test-PidFile $MtxPidFile
    $pub = Test-PidFile $FfmpegPidFile
    if ($mtx) { Write-Host "mediamtx: running (PID $($mtx.Id))" } else { Write-Host 'mediamtx: stopped' }
    if ($pub) { Write-Host "publisher: running (PID $($pub.Id))" } else { Write-Host 'publisher: stopped' }
    Write-Host "  good URL: $(Get-RigUrl $false)"
  }
  'probe' {
    $probe = Resolve-Probe
    & $probe --url (Get-RigUrl $false) --frames $Frames --timeout-ms ($TimeoutSec * 1000)
    exit $LASTEXITCODE
  }
  'auth-fail-probe' {
    $probe = Resolve-Probe
    & $probe --url (Get-RigUrl $true) --expect-auth-fail --timeout-ms ($TimeoutSec * 1000)
    exit $LASTEXITCODE
  }
}
