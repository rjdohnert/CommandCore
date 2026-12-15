param(
    [string]$Cmdc = (Join-Path $PSScriptRoot "..\bin\cmdc.exe")
)

$ErrorActionPreference = "Stop"
$tests = 0
$root = Join-Path $PSScriptRoot ".posix_utilities_tmp"

function Assert-Equal([string]$Name, $Actual, $Expected) {
    $script:tests++
    $a = @($Actual) -join "`n"
    $e = @($Expected) -join "`n"
    if ($a -cne $e) {
        throw "$Name`nexpected: <$e>`nactual:   <$a>"
    }
}

function Invoke-Cmdc {
    param([string]$Command, [string[]]$InputLines = @())
    $global:LASTEXITCODE = 0
    $output = $InputLines | & $Cmdc /c $Command
    return [pscustomobject]@{ Status = $global:LASTEXITCODE; Output = @($output) }
}

try {
    New-Item -ItemType Directory -Force -Path $root | Out-Null
    $one = Join-Path $root "one.txt"
    $two = Join-Path $root "two.txt"
    Set-Content -Path $one -Value "2`n10`n" -Encoding ascii -NoNewline
    Set-Content -Path $two -Value "1`n" -Encoding ascii -NoNewline

    $r = Invoke-Cmdc "grep -i alpha" @("ALPHA", "beta")
    Assert-Equal "grep -i output" $r.Output @("ALPHA")
    Assert-Equal "grep match status" $r.Status 0
    $r = Invoke-Cmdc "grep missing" @("present")
    Assert-Equal "grep no-match status" $r.Status 1
    $r = Invoke-Cmdc "grep alpha `"$one.missing`""
    Assert-Equal "grep file-error status" $r.Status 2
    $r = Invoke-Cmdc "grep -q ALPHA" @("ALPHA", "ALPHA")
    Assert-Equal "grep quiet output" $r.Output @()
    Assert-Equal "grep quiet status" $r.Status 0
    $r = Invoke-Cmdc "grep -E `"a+`"" @("aaa", "b")
    Assert-Equal "grep extended pattern" $r.Output @("aaa")
    $r = Invoke-Cmdc "grep -Ei `"a+`"" @("AAA", "b")
    Assert-Equal "grep bundled extended flags" $r.Output @("AAA")
    $r = Invoke-Cmdc "grep -F `"a*`"" @("a*", "aaa")
    Assert-Equal "grep fixed pattern" $r.Output @("a*")
    $r = Invoke-Cmdc "grep -Z value" @("value")
    Assert-Equal "grep option-error status" $r.Status 2

    $r = Invoke-Cmdc "sort -n `"$one`" `"$two`""
    Assert-Equal "sort numeric multiple files" $r.Output @("1", "2", "10")
    $r = Invoke-Cmdc "sort -n -o `"$one`" `"$one`""
    Assert-Equal "sort same input/output status" $r.Status 0
    Assert-Equal "sort same input/output" (Get-Content $one) @("2", "10")
    $r = Invoke-Cmdc "sort -b" @("  c", "a", " b")
    Assert-Equal "sort leading blank option" $r.Output @("a", " b", "  c")

    $r = Invoke-Cmdc "uniq -c -f 1" @("a x", "b x", "c y")
    Assert-Equal "uniq field skipping" $r.Output @("      2 a x", "      1 c y")

    $r = Invoke-Cmdc "cut -f 2 -d : -- `"$one`""
    Assert-Equal "cut undelimited pass-through" $r.Output @("2", "10")

    $r = Invoke-Cmdc "head -n -2" @("1", "2", "3", "4")
    Assert-Equal "head exclude trailing" $r.Output @("1", "2")
    $r = Invoke-Cmdc "head -n +3" @("1", "2", "3", "4")
    Assert-Equal "head start offset" $r.Output @("3", "4")
    $r = Invoke-Cmdc "tail -n +3" @("1", "2", "3", "4")
    Assert-Equal "tail start offset" $r.Output @("3", "4")

    $r = Invoke-Cmdc "sed -n -e `"s/a/x/p`"" @("a", "b")
    Assert-Equal "sed -n expression print flag" $r.Output @("x")
    $r = Invoke-Cmdc "sed -e `"s/a/[&]/`"" @("a")
    Assert-Equal "sed ampersand replacement" $r.Output @("[a]")
    $sedOne = Join-Path $root "sed-one.txt"
    $sedTwo = Join-Path $root "sed-two.txt"
    Set-Content -Path $sedOne -Value "a`n" -Encoding ascii -NoNewline
    Set-Content -Path $sedTwo -Value "a`n" -Encoding ascii -NoNewline
    $r = Invoke-Cmdc "sed `"s/a/x/`" `"$sedOne`" - `"$sedTwo`"" @("a")
    Assert-Equal "sed multiple inputs with stdin" $r.Output @("x", "x", "x")
    $r = Invoke-Cmdc "sed -i.bak `"s/a/z/`" `"$sedOne`" `"$sedTwo`""
    Assert-Equal "sed multiple in-place status" $r.Status 0
    Assert-Equal "sed multiple in-place first" (Get-Content $sedOne) @("z")
    Assert-Equal "sed multiple in-place second" (Get-Content $sedTwo) @("z")
    Assert-Equal "sed multiple in-place first backup" (Get-Content "$sedOne.bak") @("a")
    Assert-Equal "sed multiple in-place second backup" (Get-Content "$sedTwo.bak") @("a")

    $bytes = Join-Path $root "bytes.txt"
    [IO.File]::WriteAllBytes($bytes, [byte[]](97, 98, 99, 10))
    $r = Invoke-Cmdc "cut -b 2 `"$bytes`""
    Assert-Equal "cut byte selection" $r.Output @("b")

    [IO.File]::WriteAllBytes($bytes, [byte[]](65, 32, 66, 10))
    $r = Invoke-Cmdc "wc -c `"$bytes`""
    Assert-Equal "wc file byte count" (($r.Output[0] -split '\s+' | Where-Object { $_ })[0]) "4"
    $r = Invoke-Cmdc "wc -l -" @("one", "two")
    Assert-Equal "wc stdin lines" $r.Output @("2 -")
    Assert-Equal "wc missing file status" (Invoke-Cmdc "wc `"$bytes.missing`"").Status 1

    Write-Host "PASS: $tests POSIX utility assertions"
} finally {
    Remove-Item -Recurse -Force $root -ErrorAction SilentlyContinue
}

exit 0
