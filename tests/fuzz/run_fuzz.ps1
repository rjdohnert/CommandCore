<#
.SYNOPSIS
    Automated Fuzz Testing Runner for CommandCore Parsers.
    Compiles and executes the fuzz test harness against awk, sed, and json parsers.
#>

$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not (Test-Path (Join-Path $root "src\cmdc.c"))) {
    $root = Split-Path -Parent $PSScriptRoot
}

$fuzzSrc = Join-Path $PSScriptRoot "fuzz_parsers.c"
$binDir = Join-Path $root "bin"
$fuzzExe = Join-Path $binDir "fuzz_parsers.exe"
$amalgSrc = Join-Path $root "src\cmdc.c"

if (-not (Test-Path $binDir)) {
    New-Item -ItemType Directory -Path $binDir -Force | Out-Null
}

Write-Host "[CommandCore Fuzzer] Compiling fuzz target harness..." -ForegroundColor Cyan

# Attempt compilation with clang (with libFuzzer if requested, or standalone fuzzer)
$clang = (Get-Command clang -ErrorAction SilentlyContinue)
if ($clang) {
    # Check if libfuzzer switch is supported
    $compileArgs = @(
        "-O2",
        "-DUNICODE",
        "-D_UNICODE",
        "-DCMDC_NO_MAIN",
        "-I$root\src\modules",
        "-o", $fuzzExe,
        $amalgSrc,
        $fuzzSrc,
        "-luser32", "-ladvapi32", "-lshell32", "-lole32", "-lws2_32", "-lversion", "-lshlwapi", "-lbcrypt"
    )
    & clang $compileArgs
} else {
    # Fallback to cl.exe
    $clArgs = @(
        "/O2",
        "/DUNICODE",
        "/D_UNICODE",
        "/DCMDC_NO_MAIN",
        "/I$root\src\modules",
        "/Fe:$fuzzExe",
        "/Fo:$binDir\",
        $amalgSrc,
        $fuzzSrc,
        "user32.lib", "advapi32.lib", "shell32.lib", "ole32.lib", "ws2_32.lib", "version.lib", "shlwapi.lib", "bcrypt.lib"
    )
    & cl $clArgs
}

if ($LASTEXITCODE -ne 0 -or -not (Test-Path $fuzzExe)) {
    Write-Error "[CommandCore Fuzzer] Compilation failed with code $LASTEXITCODE."
    exit 1
}

Write-Host "[CommandCore Fuzzer] Running fuzzing cycles..." -ForegroundColor Cyan
& $fuzzExe
$fuzzExit = $LASTEXITCODE

if ($fuzzExit -eq 0) {
    Write-Host "[CommandCore Fuzzer] Fuzz test target completed cleanly (Exit code 0)." -ForegroundColor Green
    exit 0
} else {
    Write-Error "[CommandCore Fuzzer] Parser fuzz test target detected crash or assertion failure (Exit code $fuzzExit)."
    exit $fuzzExit
}
