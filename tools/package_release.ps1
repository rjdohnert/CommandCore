# Package CommandCore Release Archive
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"

$repoRoot = Split-Path -Parent $PSScriptRoot
Set-Location $repoRoot

# Detect version dynamically from src/modules/cmdc_core.h
$coreH = Join-Path $repoRoot "src\modules\cmdc_core.h"
$version = "2.6.5-2026"
if (Test-Path $coreH) {
    $content = Get-Content $coreH -Raw
    if ($content -match '#define\s+CMDC_VERSION\s+L?"([^"]+)"') {
        $version = $matches[1]
    }
}

$distRoot = Join-Path $repoRoot "dist"
if (!(Test-Path $distRoot)) {
    New-Item -ItemType Directory -Path $distRoot -Force | Out-Null
}

$releaseBaseName = "CommandCore-v$version-windows-x64"
$releaseDir = Join-Path $distRoot $releaseBaseName

if (Test-Path $releaseDir) {
    Remove-Item -Recurse -Force $releaseDir
}
New-Item -ItemType Directory -Path $releaseDir -Force | Out-Null

$itemsToCopy = @(
    "bin\cmdc.exe",
    "command-reference.md",
    "install.bat",
    "install.ps1",
    "uninstall.bat",
    "README.md",
    "LICENSE",
    "user-guide.md",
    "changelog.txt",
    "commandcore.png"
)

foreach ($item in $itemsToCopy) {
    $src = Join-Path $repoRoot $item
    if (Test-Path $src) {
        Copy-Item -Path $src -Destination $releaseDir -Force
        Write-Host "  [+] Included $item" -ForegroundColor Green
    } else {
        Write-Warning "Item not found: $src"
    }
}

$zipPath = Join-Path $distRoot "$releaseBaseName.zip"
$zipPathLatest = Join-Path $distRoot "CommandCore-Release.zip"

if (Test-Path $zipPath) { Remove-Item -Force $zipPath }
if (Test-Path $zipPathLatest) { Remove-Item -Force $zipPathLatest }

Write-Host "Compressing archive to $zipPath..." -ForegroundColor Cyan
Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::CreateFromDirectory($releaseDir, $zipPath, [System.IO.Compression.CompressionLevel]::Optimal, $false)
Copy-Item -Path $zipPath -Destination $zipPathLatest -Force

$zipItem = Get-Item $zipPath
Write-Host "`nRelease archive created successfully:" -ForegroundColor Green
Write-Host "  Archive File : $($zipItem.FullName)"
Write-Host "  Archive Size : $([math]::Round($zipItem.Length / 1KB, 2)) KB ($($zipItem.Length) bytes)"
Write-Host "  Alias Copy   : $zipPathLatest`n"

# Verify archive contents
Write-Host "Archive contents:"
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [System.IO.Compression.ZipFile]::OpenRead($zipPath)
foreach ($entry in $zip.Entries) {
    Write-Host ("  - {0,-25} ({1,8} bytes)" -f $entry.FullName, $entry.Length)
}
$zip.Dispose()
