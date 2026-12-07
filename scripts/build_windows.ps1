param(
    [string]$Version = "2.0.0",
    [string]$Configuration = "Release",
    [string]$BuildDir = "build-win",
    [switch]$SkipTests,
    [switch]$SkipDrivers,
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

function Download-VerifiedFile {
    param(
        [Parameter(Mandatory = $true)][string]$Url,
        [Parameter(Mandatory = $true)][string]$DestPath,
        [Parameter(Mandatory = $true)][string]$ExpectedSha256
    )

    $expected = $ExpectedSha256.ToLowerInvariant()
    if (Test-Path $DestPath) {
        $existingHash = (Get-FileHash -Algorithm SHA256 $DestPath).Hash.ToLowerInvariant()
        if ($existingHash -eq $expected) {
            Write-Host "==> Reusing verified cache: $(Split-Path -Leaf $DestPath)"
            return
        }
        Remove-Item -Force $DestPath
    }

    $parent = Split-Path -Parent $DestPath
    if ($parent -and -not (Test-Path $parent)) {
        New-Item -ItemType Directory -Force -Path $parent | Out-Null
    }

    $prevProgress = $ProgressPreference
    $ProgressPreference = "SilentlyContinue"
    try {
        for ($attempt = 1; $attempt -le 3; $attempt++) {
            try {
                Write-Host "==> Downloading $(Split-Path -Leaf $DestPath) (attempt $attempt/3)..."
                Invoke-WebRequest -Uri $Url -OutFile $DestPath -UseBasicParsing
                $actual = (Get-FileHash -Algorithm SHA256 $DestPath).Hash.ToLowerInvariant()
                if ($actual -ne $expected) {
                    Remove-Item -Force $DestPath -ErrorAction SilentlyContinue
                    throw "SHA-256 mismatch for ${DestPath}: expected $expected, got $actual"
                }
                Write-Host "==> Verified $(Split-Path -Leaf $DestPath) ($actual)"
                return
            } catch {
                if ($attempt -eq 3) { throw }
                Start-Sleep -Seconds (2 * $attempt)
            }
        }
    } finally {
        $ProgressPreference = $prevProgress
    }
}

function Verify-VigemExports {
    param([Parameter(Mandatory = $true)][string]$DllPath)

    if (-not ("RaguDeskNative.DllExportCheck" -as [type])) {
        Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;

namespace RaguDeskNative {
    public static class DllExportCheck {
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        public static extern IntPtr LoadLibraryW(string lpLibFileName);

        [DllImport("kernel32.dll", CharSet = CharSet.Ansi, SetLastError = true)]
        public static extern IntPtr GetProcAddress(IntPtr hModule, string procName);

        [DllImport("kernel32.dll", SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        public static extern bool FreeLibrary(IntPtr hModule);
    }
}
"@
    }

    $mod = [RaguDeskNative.DllExportCheck]::LoadLibraryW($DllPath)
    if ($mod -eq [IntPtr]::Zero) {
        $err = [System.Runtime.InteropServices.Marshal]::GetLastWin32Error()
        throw "Failed to load ${DllPath} via LoadLibraryW (Win32 error $err)"
    }
    try {
        $required = @(
            "vigem_alloc",
            "vigem_free",
            "vigem_connect",
            "vigem_disconnect",
            "vigem_target_x360_alloc",
            "vigem_target_ds4_alloc",
            "vigem_target_free",
            "vigem_target_add",
            "vigem_target_remove",
            "vigem_target_x360_update",
            "vigem_target_ds4_update",
            "vigem_target_x360_register_notification",
            "vigem_target_x360_unregister_notification",
            "vigem_target_ds4_register_notification",
            "vigem_target_ds4_unregister_notification"
        )
        foreach ($sym in $required) {
            $proc = [RaguDeskNative.DllExportCheck]::GetProcAddress($mod, $sym)
            if ($proc -eq [IntPtr]::Zero) {
                throw "Missing required export '$sym' in $DllPath"
            }
        }
        Write-Host "==> Verified all $($required.Count) required ViGEmClient.dll exports"
    } finally {
        [void][RaguDeskNative.DllExportCheck]::FreeLibrary($mod)
    }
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
    $relaySrc = Join-Path $binDir "ragudesk-relay.exe"
    if (Test-Path $relaySrc) {
        Copy-Item -Force $relaySrc (Join-Path $StageDir "ragudesk-relay.exe")
    }

    $assetsSrc = Join-Path $RootDir "assets"
    if (Test-Path $assetsSrc) {
        Copy-Item -Recurse -Force $assetsSrc (Join-Path $StageDir "assets")
    }

    if (-not $SkipDrivers) {
        $DepsDir = Join-Path $BuildPath "deps"
        $DriversStageDir = Join-Path $StageDir "drivers"
        New-Item -ItemType Directory -Force -Path $DepsDir | Out-Null
        New-Item -ItemType Directory -Force -Path $DriversStageDir | Out-Null

        # Pinned official WHQL driver installers + MIT ViGEmClient source
        $UsbipFileName = "USBip-0.9.8.1-x64.exe"
        $UsbipUrl = "https://github.com/vadimgrn/usbip-win2/releases/download/v.0.9.8.1/USBip-0.9.8.1-x64.exe"
        $UsbipSha256 = "38cad6d4432b52d5bb9409d9ad03b72fdffc4ada4cd3a48fbeca1a2752a8518a"

        $VigemBusFileName = "ViGEmBus_1.22.0_x64_x86_arm64.exe"
        $VigemBusUrl = "https://github.com/nefarius/ViGEmBus/releases/download/v1.22.0/ViGEmBus_1.22.0_x64_x86_arm64.exe"
        $VigemBusSha256 = "89220a7865076b342892f98865f3499fb7c4cfd673159e89d352c360fd014c6a"

        $VigemClientSha = "b66d02d57e32cc8595369c53418b843e958649b4"
        $VigemClientUrl = "https://github.com/nefarius/ViGEmClient/archive/$VigemClientSha.zip"
        $VigemClientSha256 = "f1d34de29007e0fb17a15f1656c8b84c500bf33aee4e30d8317df1368e76e36c"

        $usbipCache = Join-Path $DepsDir $UsbipFileName
        $vigemBusCache = Join-Path $DepsDir $VigemBusFileName
        $vigemZip = Join-Path $DepsDir "ViGEmClient-$VigemClientSha.zip"

        Download-VerifiedFile -Url $UsbipUrl -DestPath $usbipCache -ExpectedSha256 $UsbipSha256
        Download-VerifiedFile -Url $VigemBusUrl -DestPath $vigemBusCache -ExpectedSha256 $VigemBusSha256
        Download-VerifiedFile -Url $VigemClientUrl -DestPath $vigemZip -ExpectedSha256 $VigemClientSha256

        Copy-Item -Force $usbipCache (Join-Path $DriversStageDir $UsbipFileName)
        Copy-Item -Force $vigemBusCache (Join-Path $DriversStageDir $VigemBusFileName)

        $vigemExtractDir = Join-Path $DepsDir "vigemclient-src"
        if (Test-Path $vigemExtractDir) {
            Remove-Item -Recurse -Force $vigemExtractDir
        }
        Expand-Archive -Path $vigemZip -DestinationPath $vigemExtractDir -Force

        $vigemRoot = Join-Path $vigemExtractDir "ViGEmClient-$VigemClientSha"
        if (-not (Test-Path (Join-Path $vigemRoot "src\ViGEmClient.cpp"))) {
            throw "ViGEmClient.cpp not found in extracted source at $vigemRoot"
        }

        $vigemWrapDir = Join-Path $DepsDir "vigemclient-wrap"
        $vigemBuildDir = Join-Path $DepsDir "vigemclient-build"
        New-Item -ItemType Directory -Force -Path $vigemWrapDir | Out-Null
        if (Test-Path $vigemBuildDir) {
            Remove-Item -Recurse -Force $vigemBuildDir
        }

        $vigemRootUnix = $vigemRoot -replace '\\', '/'
        $wrapCmake = @"
cmake_minimum_required(VERSION 3.20)
project(ViGEmClientDLL LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(VIGEM_ROOT "$vigemRootUnix")
add_library(ViGEmClient SHARED "`${VIGEM_ROOT}/src/ViGEmClient.cpp")
set_target_properties(ViGEmClient PROPERTIES
    OUTPUT_NAME "ViGEmClient"
    MSVC_RUNTIME_LIBRARY "MultiThreaded`$<`$<CONFIG:Debug>:Debug>"
)
target_compile_definitions(ViGEmClient PRIVATE WIN32_LEAN_AND_MEAN VIGEM_DYNAMIC VIGEM_EXPORTS UNICODE _UNICODE)
target_include_directories(ViGEmClient PRIVATE "`${VIGEM_ROOT}/include" "`${VIGEM_ROOT}/src")
target_link_libraries(ViGEmClient PRIVATE setupapi)
"@
        [System.IO.File]::WriteAllText((Join-Path $vigemWrapDir "CMakeLists.txt"), $wrapCmake, (New-Object System.Text.UTF8Encoding($false)))

        Write-Host "==> Building ViGEmClient.dll..."
        $vCmakeArgs = @("-S", $vigemWrapDir, "-B", $vigemBuildDir, "-G", $gen.Generator)
        if ($gen.Arch) {
            $vCmakeArgs += @("-A", $gen.Arch)
        } else {
            $vCmakeArgs += "-DCMAKE_BUILD_TYPE=$Configuration"
        }
        & cmake @vCmakeArgs
        if ($LASTEXITCODE -ne 0) { throw "CMake configure for ViGEmClient failed with exit code $LASTEXITCODE" }

        & cmake --build $vigemBuildDir --config $Configuration --parallel
        if ($LASTEXITCODE -ne 0) { throw "CMake build for ViGEmClient failed with exit code $LASTEXITCODE" }

        $vBinDir = if ($gen.MultiConfig) { Join-Path $vigemBuildDir $Configuration } else { $vigemBuildDir }
        $builtVigemDll = Join-Path $vBinDir "ViGEmClient.dll"
        if (-not (Test-Path $builtVigemDll)) {
            throw "Built ViGEmClient.dll not found at $builtVigemDll"
        }

        $stagedVigemDll = Join-Path $StageDir "ViGEmClient.dll"
        Copy-Item -Force $builtVigemDll $stagedVigemDll
        Copy-Item -Force $builtVigemDll (Join-Path $binDir "ViGEmClient.dll")
        Verify-VigemExports -DllPath $stagedVigemDll
    }

    if ($Installer) {
        $iscc = Find-Iscc
        New-Item -ItemType Directory -Force -Path $DistDir | Out-Null
        $issPath = Join-Path $RootDir "scripts\windows\ragudesk.iss"
        $incDrvVal = if ($SkipDrivers) { "0" } else { "1" }

        Write-Host "==> Building Inno Setup installer via $iscc..."
        & $iscc "/DMyAppVersion=$Version" "/DStageDir=$StageDir" "/DOutputDir=$DistDir" "/DIncludeDrivers=$incDrvVal" $issPath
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
