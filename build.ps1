<#
.SYNOPSIS
    Build script for CommandCore (cmdc).
    Supports modular compilation (src/modules/*.c) and single-file amalgamation (src/cmdc.c).
    Outputs binary to bin\cmdc.exe.

.PARAMETER Target
    Build target: 'all' (amalgamation + modular verification), 'amalgamation', 'modular', or 'clean'.
.PARAMETER Compiler
    C compiler to use: 'auto' (default: clang, cl, or gcc), 'clang', 'cl', or 'gcc'.
.PARAMETER Config
    Build configuration: 'Release' (default, optimized) or 'Debug'.
.PARAMETER Sanitize
    Enable AddressSanitizer (ASan) and UndefinedBehaviorSanitizer (UBSan).
#>

[CmdletBinding()]
param(
    [ValidateSet("all", "amalgamation", "modular", "clean")]
    [string]$Target = "all",

    [ValidateSet("auto", "clang", "cl", "gcc")]
    [string]$Compiler = "auto",

    [ValidateSet("Release", "Debug")]
    [string]$Config = "Release",

    [switch]$Sanitize,

    [switch]$Sign
)

$ErrorActionPreference = "Stop"

$repoRoot = $PSScriptRoot
$srcDir = Join-Path $repoRoot "src"
$modulesDir = Join-Path $srcDir "modules"
$binDir = Join-Path $repoRoot "bin"
$outExe = Join-Path $binDir "cmdc.exe"
$amalgSrc = Join-Path $srcDir "cmdc.c"

# Clean target
if ($Target -eq "clean") {
    Write-Host "[CommandCore] Cleaning build artifacts..." -ForegroundColor Yellow
    if (Test-Path $outExe) { Remove-Item -Force $outExe }
    Get-ChildItem -Path $binDir -Filter "*.pdb" -ErrorAction SilentlyContinue | Remove-Item -Force
    Get-ChildItem -Path $binDir -Filter "*.obj" -ErrorAction SilentlyContinue | Remove-Item -Force
    Get-ChildItem -Path $binDir -Filter "*.ilk" -ErrorAction SilentlyContinue | Remove-Item -Force
    Write-Host "[CommandCore] Clean complete." -ForegroundColor Green
    return
}

# Ensure bin directory exists
if (-not (Test-Path $binDir)) {
    New-Item -ItemType Directory -Path $binDir | Out-Null
}

# Always synchronize amalgamation from modules
Write-Host "[CommandCore] Synchronizing single-file amalgamation..." -ForegroundColor Cyan
& (Join-Path $repoRoot "tools\amalgamate.ps1")

# Detect compiler
if ($Compiler -eq "auto") {
    if (Get-Command "clang" -ErrorAction SilentlyContinue) {
        $Compiler = "clang"
    } elseif (Get-Command "cl" -ErrorAction SilentlyContinue) {
        $Compiler = "cl"
    } elseif (Get-Command "gcc" -ErrorAction SilentlyContinue) {
        $Compiler = "gcc"
    } else {
        Write-Error "No supported C compiler found (clang, cl, gcc). Please install LLVM Clang or Visual Studio Build Tools."
        return
    }
}

Write-Host "[CommandCore] Selected compiler: $Compiler ($Config build)" -ForegroundColor Cyan

# Compiler flags
$libs = @("-lws2_32", "-lwininet", "-ladvapi32", "-luser32", "-lshell32")
$clLibs = @("ws2_32.lib", "wininet.lib", "advapi32.lib", "user32.lib", "shell32.lib")

if ($Compiler -eq "clang" -or $Compiler -eq "gcc") {
    $cflags = @("-Wall", "-Wextra", "-I$modulesDir")
    if ($Compiler -eq "clang") {
        $cflags += @("-Xlinker", "/STACK:8388608")
    } else {
        $cflags += @("-Wl,--stack,8388608")
    }
    if ($Config -eq "Release") {
        $cflags += @("-O2")
    } else {
        $cflags += @("-g", "-D_DEBUG")
    }
    if ($Sanitize) {
        Write-Host "[CommandCore] Enabling AddressSanitizer & UBSan..." -ForegroundColor Magenta
        $cflags += @("-fsanitize=address,undefined", "-fno-omit-frame-pointer")
    }

    if ($Target -eq "modular") {
        Write-Host "[CommandCore] Compiling modular sources (src/modules/*.c) -> bin\cmdc.exe..." -ForegroundColor Cyan
        $modSources = (Get-ChildItem (Join-Path $modulesDir "*.c")).FullName
        $cmdArgs = $cflags + $modSources + @("-o", $outExe) + $libs
        & $Compiler $cmdArgs
    } elseif ($Target -eq "amalgamation" -or $Target -eq "all") {
        Write-Host "[CommandCore] Compiling amalgamated source (src/cmdc.c) -> bin\cmdc.exe..." -ForegroundColor Cyan
        $cmdArgs = $cflags + @($amalgSrc, "-o", $outExe) + $libs
        & $Compiler $cmdArgs

        if ($Target -eq "all") {
            Write-Host "[CommandCore] Verifying modular sources compile cleanly..." -ForegroundColor Cyan
            $modSources = (Get-ChildItem (Join-Path $modulesDir "*.c")).FullName
            $verifyExe = Join-Path $binDir "cmdc_modular_check.exe"
            $verifyArgs = $cflags + $modSources + @("-o", $verifyExe) + $libs
            & $Compiler $verifyArgs
            if (Test-Path $verifyExe) { Remove-Item -Force $verifyExe }
            Write-Host "[CommandCore] Modular check passed!" -ForegroundColor Green
        }
    }
} elseif ($Compiler -eq "cl") {
    $cflags = @("/W4", "/nologo", "/utf-8", "/I$modulesDir", "/D_CRT_SECURE_NO_WARNINGS", "/GS")
    if ($Config -eq "Release") {
        $cflags += @("/O2", "/MT")
    } else {
        $cflags += @("/Zi", "/DEBUG", "/MDd", "/D_DEBUG")
    }
    if ($Sanitize) {
        Write-Host "[CommandCore] Enabling MSVC AddressSanitizer..." -ForegroundColor Magenta
        $cflags += @("/fsanitize=address")
    }
    $linkFlags = @("/link", "/DYNAMICBASE", "/HIGHENTROPYVA", "/NXCOMPAT", "/STACK:8388608")

    if ($Target -eq "modular") {
        Write-Host "[CommandCore] Compiling modular sources with MSVC CL..." -ForegroundColor Cyan
        $modSources = (Get-ChildItem (Join-Path $modulesDir "*.c")).FullName
        $cmdArgs = $cflags + $modSources + @("/Fe:$outExe", "/Fo:$binDir\") + $clLibs + $linkFlags
        & $Compiler $cmdArgs
    } elseif ($Target -eq "amalgamation" -or $Target -eq "all") {
        Write-Host "[CommandCore] Compiling amalgamated source with MSVC CL..." -ForegroundColor Cyan
        $cmdArgs = $cflags + @($amalgSrc, "/Fe:$outExe", "/Fo:$binDir\") + $clLibs + $linkFlags
        & $Compiler $cmdArgs
    }
}

if ($LASTEXITCODE -eq 0 -and (Test-Path $outExe)) {
    $fileInfo = Get-Item $outExe
    Write-Host "[CommandCore] Build successful: $outExe ($($fileInfo.Length) bytes)" -ForegroundColor Green

    if ($Sanitize -and $Compiler -eq "clang") {
        $clangCmd = Get-Command "clang" -ErrorAction SilentlyContinue
        if ($clangCmd) {
            $llvmRoot = Split-Path (Split-Path $clangCmd.Source -Parent) -Parent
            $asanDll = Get-ChildItem -Path $llvmRoot -Filter "clang_rt.asan_dynamic-x86_64.dll" -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($asanDll -and (Test-Path $asanDll.FullName)) {
                Copy-Item -Path $asanDll.FullName -Destination $binDir -Force
            }
        }
    }

    if ($Sign) {
        Write-Host "[CommandCore] Code signing binary..." -ForegroundColor Cyan
        $cert = Get-ChildItem Cert:\CurrentUser\My -CodeSigningCert -ErrorAction SilentlyContinue | Select-Object -First 1
        if (-not $cert) {
            $cert = Get-ChildItem Cert:\LocalMachine\My -CodeSigningCert -ErrorAction SilentlyContinue | Select-Object -First 1
        }
        if ($cert) {
            $sig = Set-AuthenticodeSignature -FilePath $outExe -Certificate $cert -TimestampServer "http://timestamp.digicert.com"
            Write-Host "[CommandCore] Binary successfully signed with certificate: $($cert.Subject) (Status: $($sig.Status))" -ForegroundColor Green
        } else {
            try {
                Write-Host "[CommandCore] No existing certificate found. Generating self-signed development certificate..." -ForegroundColor Yellow
                $devCert = New-SelfSignedCertificate -Type CodeSigningCert -Subject "CN=CommandCore Development" -CertStoreLocation "Cert:\CurrentUser\My" -NotAfter (Get-Date).AddYears(3)
                $sig = Set-AuthenticodeSignature -FilePath $outExe -Certificate $devCert
                Write-Host "[CommandCore] Binary successfully signed with dev certificate: $($devCert.Subject) (Status: $($sig.Status))" -ForegroundColor Green
            } catch {
                Write-Warning "[CommandCore] Unable to code-sign binary: $($_.Exception.Message)"
            }
        }
    }
} else {
    Write-Error "[CommandCore] Build failed with exit code $LASTEXITCODE."
}
