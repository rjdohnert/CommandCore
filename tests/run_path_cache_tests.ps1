$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$exe = Join-Path $root "bin\test_path_cache.exe"
$sources = @(
    (Join-Path $root "src\modules\cmdc_posix_portable.c"),
    (Join-Path $root "src\modules\cmdc_path_cache.c"),
    (Join-Path $root "tests\test_path_cache.c")
)
& clang -std=c11 -Wall -Wextra -Werror "-I$(Join-Path $root 'src\modules')" $sources -o $exe
if ($LASTEXITCODE -ne 0) { throw "Path cache test compilation failed" }
& $exe
if ($LASTEXITCODE -ne 0) { throw "Path cache tests failed" }
Remove-Item $exe -Force -ErrorAction SilentlyContinue
