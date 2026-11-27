$cFiles = Get-ChildItem src/modules/*.c
foreach ($f in $cFiles) {
    $lines = Get-Content $f.FullName
    $mallocs = ($lines | Select-String '(malloc|calloc|realloc|_wcsdup|strdup)\(').Count
    $frees = ($lines | Select-String 'free\(').Count
    $opens = ($lines | Select-String '(_wfopen|fopen)\(').Count
    $closes = ($lines | Select-String 'fclose\(').Count
    $hFinds = ($lines | Select-String 'FindFirstFileW\(').Count
    $hFindCloses = ($lines | Select-String 'FindClose\(').Count
    $regOpens = ($lines | Select-String 'RegOpenKeyExW\(').Count
    $regCloses = ($lines | Select-String 'RegCloseKey\(').Count
    Write-Host ('{0,-25} | alloc: {1,2} free: {2,2} | fopen: {3,2} fclose: {4,2} | find: {5,2} fclose: {6,2} | reg: {7,2} rclose: {8,2}' -f $f.Name, $mallocs, $frees, $opens, $closes, $hFinds, $hFindCloses, $regOpens, $regCloses)
}
