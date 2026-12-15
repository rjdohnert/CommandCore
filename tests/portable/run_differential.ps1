[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$CommandCore,

    [switch]$IncludeUnsupported
)

$ErrorActionPreference = "Stop"
$python = Get-Command python -ErrorAction SilentlyContinue
if (-not $python) {
    $python = Get-Command py -ErrorAction Stop
}

$arguments = @("$PSScriptRoot\run_differential.py", "--commandcore", $CommandCore)
if ($IncludeUnsupported) {
    $arguments += "--include-unsupported"
}
& $python.Source $arguments
if ($LASTEXITCODE -ne 0) {
    throw "Differential POSIX suite failed with exit code $LASTEXITCODE"
}
