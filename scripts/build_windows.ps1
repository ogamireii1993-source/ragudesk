param(
    [string]$Version = "1.3.0",
    [string]$Configuration = "Release",
    [string]$BuildDir = "build-win",
    [switch]$SkipTests,
    [switch]$Installer
)

$ErrorActionPreference = "Stop"

$RootDir = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$BuildPath = if ([System.IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $RootDir $BuildDir }
$DistDir = Join-Path $RootDir "dist"
$StageDir = Join-Path $DistDir "win-stage"

function Select-CMakeGenerator {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $ver = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationVersion 2>$null
        if ($LASTEXITCODE -eq 0 -and $ver) {
            $major = ($ver.Trim().Split('.')[0])
            switch ($major) {
                "17" { return @{ Generator = "Visual Studio 17 2022"; Arch = "x64"; MultiConfig = $true } }
                "18" { return @{ Generator = "Visual Studio 18 2026"; Arch = "x64"; MultiConfig = $true } }
                "16" { return @{ Generator = "Visual Studio 16 2019"; Arch = "x64"; MultiConfig = $true } }
            }
        }
    }

    $ninja = Get-Command ninja.exe -ErrorAction SilentlyContinue
    $cl = Get-Command cl.exe -ErrorAction SilentlyContinue
    if ($ninja -and $cl) {
        return @{ Generator = "Ninja"; Arch = ""; MultiConfig = $false }
    }

    return @{ Generator = "Visual Studio 17 2022"; Arch = "x64"; MultiConfig = $true }
}

function Find-Iscc {
    $cmd = Get-Command iscc.exe -ErrorAction SilentlyContinue
    if (-not $cmd) { $cmd = Get-Command iscc -ErrorAction SilentlyContinue }
    if ($cmd) { return $cmd.Source }

    $candidates = @(
        (Join-Path ${env:ProgramFiles(x86)} "Inno Setup 6\ISCC.exe"),
        (Join-Path $env:ProgramFiles "Inno Setup 6\ISCC.exe"),
        (Join-Path $env:LOCALAPPDATA "Programs\Inno Setup 6\ISCC.exe")
    )
    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path $candidate)) {
            return $candidate
        }
    }
    throw "Inno Setup 6 compiler (ISCC.exe) not found in PATH or standard Program Files locations."
}

Push-Location $RootDir
try {
    $gen = Select-CMakeGenerator
    Write-Host "==> Configuring RaguDesk $Version ($Configuration) using $($gen.Generator)..."

    $cmakeArgs = @("-S", $RootDir, "-B", $BuildPath, "-G", $gen.Generator)
    if ($gen.Arch) {
        $cmakeArgs += @("-A", $gen.Arch)
    } else {
        $cmakeArgs += "-DCMAKE_BUILD_TYPE=$Configuration"
    }
    & cmake @cmakeArgs
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed with exit code $LASTEXITCODE" }

    Write-Host "==> Building targets..."
    & cmake --build $BuildPath --config $Configuration --parallel
    if ($LASTEXITCODE -ne 0) { throw "CMake build failed with exit code $LASTEXITCODE" }

    if (-not $SkipTests) {
        Write-Host "==> Running CTest suite..."
        if ($gen.MultiConfig) {
            & ctest --test-dir $BuildPath -C $Configuration --output-on-failure
        } else {
            & ctest --test-dir $BuildPath --output-on-failure
        }
        if ($LASTEXITCODE -ne 0) { throw "CTest failed with exit code $LASTEXITCODE" }
    }

    $binDir = if ($gen.MultiConfig) { Join-Path $BuildPath $Configuration } else { $BuildPath }
    if (-not (Test-Path (Join-Path $binDir "RaguDesk.exe"))) {
        throw "Expected binary not found at $(Join-Path $binDir 'RaguDesk.exe')"
    }

    Write-Host "==> Staging Windows artifacts to $StageDir..."
    if (Test-Path $StageDir) {
        Remove-Item -Recurse -Force $StageDir
    }
    New-Item -ItemType Directory -Force -Path $StageDir | Out-Null

    foreach ($exe in @("RaguDesk.exe", "ragudesk-host.exe", "ragudesk-client.exe")) {
        $src = Join-Path $binDir $exe
        if (-not (Test-Path $src)) {
            throw "Missing built executable: $src"
        }
        Copy-Item -Force $src (Join-Path $StageDir $exe)
    }

    $assetsSrc = Join-Path $RootDir "assets"
    if (Test-Path $assetsSrc) {
        Copy-Item -Recurse -Force $assetsSrc (Join-Path $StageDir "assets")
    }

    if ($Installer) {
        $iscc = Find-Iscc
        New-Item -ItemType Directory -Force -Path $DistDir | Out-Null
        $issPath = Join-Path $RootDir "scripts\windows\ragudesk.iss"

        Write-Host "==> Building Inno Setup installer via $iscc..."
        & $iscc "/DMyAppVersion=$Version" "/DStageDir=$StageDir" "/DOutputDir=$DistDir" $issPath
        if ($LASTEXITCODE -ne 0) { throw "ISCC failed with exit code $LASTEXITCODE" }

        $installerName = "RaguDesk-$Version-Windows-x64-Setup.exe"
        $installerPath = Join-Path $DistDir $installerName
        if (-not (Test-Path $installerPath)) {
            throw "Installer output not found: $installerPath"
        }

        $hash = (Get-FileHash -Algorithm SHA256 $installerPath).Hash.ToLowerInvariant()
        $shaFile = "$installerPath.sha256"
        [System.IO.File]::WriteAllText($shaFile, "$hash  $installerName`n", (New-Object System.Text.UTF8Encoding($false)))
        Write-Host "==> Installer ready: $installerPath"
        Write-Host "==> SHA-256 ($shaFile): $hash"
    }
} finally {
    Pop-Location
}
