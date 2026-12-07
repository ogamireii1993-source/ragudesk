param(
    [string]$BuildDir = "build-win",
    [string]$Configuration = "Release"
)

$ErrorActionPreference = "Stop"
$RootDir = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$BuildPath = if ([System.IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $RootDir $BuildDir }
$BinDir = if (Test-Path (Join-Path $BuildPath $Configuration)) { Join-Path $BuildPath $Configuration } else { $BuildPath }

Write-Host "=== RaguDesk v2.0 Windows Hardware Smoke Suite ==="
Write-Host "Root   : $RootDir"
Write-Host "BinDir : $BinDir"

$HostExe = Join-Path $BinDir "ragudesk-host.exe"
$ClientExe = Join-Path $BinDir "ragudesk-client.exe"
$RelayExe = Join-Path $BinDir "ragudesk-relay.exe"

if (-not (Test-Path $HostExe)) {
    throw "Missing $HostExe. Run scripts/build_windows.ps1 first."
}

Write-Host "`n[1/4] Running Host Hardware Probe (--probe)..."
& $HostExe --probe
if ($LASTEXITCODE -ne 0) { throw "ragudesk-host --probe failed" }

Write-Host "`n[2/4] Verifying Client & Relay CLI help..."
& $ClientExe --help | Out-Null
if ($LASTEXITCODE -ne 0) { throw "ragudesk-client --help failed" }
if (Test-Path $RelayExe) {
    & $RelayExe --help | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "ragudesk-relay --help failed" }
}

Write-Host "`n[3/4] Running full CTest suite (incl. test_win_smoke & test_v2_relay)..."
if (Test-Path (Join-Path $BuildPath $Configuration)) {
    & ctest --test-dir $BuildPath -C $Configuration --output-on-failure
} else {
    & ctest --test-dir $BuildPath --output-on-failure
}
if ($LASTEXITCODE -ne 0) { throw "CTest suite failed" }

Write-Host "`n[4/4] Manual Real-Hardware Interactive Verification Checklist:"
Write-Host "  [ ] Connect DualSense over USB-C and verify 4ch audio haptics speaker endpoint is detected above."
Write-Host "  [ ] Start RaguDesk session, press Ctrl+Alt+I -> verify Alt+Tab & Win key go to remote host."
Write-Host "  [ ] Press Ctrl+Alt+O -> verify live telemetry sparkline, FPS, RTT & encoder mode render smoothly."
Write-Host "  [ ] Test Virtual Display Driver (IddSampleDriver/MttVDD) resize match with '--res 1440x900'."
Write-Host "`nALL AUTOMATED WINDOWS SMOKE CHECKS PASSED."
