$ErrorActionPreference = "Stop"

$repoRoot = Split-Path -Parent $PSScriptRoot
$output = Join-Path $repoRoot "bin\test_signal_mailbox.exe"

New-Item -ItemType Directory -Force -Path (Split-Path $output -Parent) | Out-Null
clang -std=c11 -Wall -Wextra -Werror `
  "-I$(Join-Path $repoRoot 'src\modules')" `
  (Join-Path $repoRoot "src\modules\cmdc_signal_mailbox.c") `
  (Join-Path $repoRoot "tests\test_signal_mailbox.c") `
  -o $output
if ($LASTEXITCODE -ne 0) {
    throw "Signal mailbox test compilation failed with exit code $LASTEXITCODE"
}

& $output
if ($LASTEXITCODE -ne 0) {
    throw "Signal mailbox tests failed with exit code $LASTEXITCODE"
}

Remove-Item -Force $output
