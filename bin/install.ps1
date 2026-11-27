<#
.SYNOPSIS
    Installs CommandCore (cmdc.exe) system-wide or per-user on Windows.

.DESCRIPTION
    Copies cmdc.exe, documentation, and the CommandCore icon (commandcore.png)
    to %ProgramFiles%\CommandCore (or %LOCALAPPDATA%\Programs\CommandCore) and
    adds the install directory to PATH. Also configures Windows Terminal profile
    integration with the CommandCore icon via JSON fragment extensions.

.PARAMETER Destination
    Target installation directory. Defaults to "$env:ProgramFiles\CommandCore" (or
    "$env:LOCALAPPDATA\Programs\CommandCore" if -User is specified).

.PARAMETER User
    Installs into user profile directory without requiring administrator privileges.

.PARAMETER Force
    Overwrites existing files without prompt if currently present.

.PARAMETER Uninstall
    Removes CommandCore from PATH, removes Windows Terminal profile fragments,
    and deletes the installed directory.

.PARAMETER SkipTerminalProfile
    Skips automatic Windows Terminal profile fragment registration.
#>

[CmdletBinding()]
param(
    [string]$Destination = "$env:ProgramFiles\CommandCore",
    [switch]$User,
    [switch]$Force,
    [switch]$Uninstall,
    [switch]$SkipTerminalProfile
)

$ErrorActionPreference = "Stop"

if ($User -and $Destination -eq "$env:ProgramFiles\CommandCore") {
    $Destination = Join-Path $env:LOCALAPPDATA "Programs\CommandCore"
}

# -----------------------------------------------------------------------------
# 1. Self-Elevation Check (Administrator privileges required for Program Files & Machine PATH)
# -----------------------------------------------------------------------------
$isUserTarget = $User -or
                $Destination.StartsWith($env:LOCALAPPDATA, [System.StringComparison]::OrdinalIgnoreCase) -or
                $Destination.StartsWith($env:USERPROFILE, [System.StringComparison]::OrdinalIgnoreCase) -or
                $Destination.StartsWith([System.IO.Path]::GetTempPath(), [System.StringComparison]::OrdinalIgnoreCase) -or
                $Destination.StartsWith($PSScriptRoot, [System.StringComparison]::OrdinalIgnoreCase)

$currentPrincipal = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
$isAdmin = $currentPrincipal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)

if (-not $isAdmin -and -not $isUserTarget) {
    Write-Host "[CommandCore Installer] Administrative privileges required for system directory installation." -ForegroundColor Yellow
    Write-Host "Requesting UAC elevation..." -ForegroundColor Yellow
    $argList = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", "`"$PSCommandPath`"")
    if ($Uninstall) { $argList += "-Uninstall" }
    if ($Force) { $argList += "-Force" }
    if ($SkipTerminalProfile) { $argList += "-SkipTerminalProfile" }
    if ($Destination -ne "$env:ProgramFiles\CommandCore") { $argList += @("-Destination", "`"$Destination`"") }

    try {
        $proc = Start-Process -FilePath "powershell.exe" -ArgumentList $argList -Verb RunAs -PassThru
        $proc.WaitForExit()
        exit $proc.ExitCode
    } catch {
        Write-Error "[CommandCore Installer] Failed to elevate permissions: $_"
        exit 1
    }
}

# -----------------------------------------------------------------------------
# 2. Win32 Environment Refresh Helper (Broadcast WM_SETTINGCHANGE)
# -----------------------------------------------------------------------------
function Broadcast-EnvironmentChange {
    try {
        $signature = @'
[DllImport("user32.dll", SetLastError = true, CharSet = CharSet.Auto)]
public static extern IntPtr SendMessageTimeout(
    IntPtr hWnd,
    uint Msg,
    UIntPtr wParam,
    string lParam,
    uint fuFlags,
    uint uTimeout,
    out UIntPtr lpdwResult
);
'@
        $type = Add-Type -MemberDefinition $signature -Name "Win32EnvBroadcaster" -Namespace "CommandCore.Installer" -PassThru -ErrorAction SilentlyContinue
        $HWND_BROADCAST = [IntPtr]0xFFFF
        $WM_SETTINGCHANGE = 0x001A
        $SMTO_ABORTIFHUNG = 0x0002
        $result = [UIntPtr]::Zero
        [void]$type::SendMessageTimeout($HWND_BROADCAST, $WM_SETTINGCHANGE, [UIntPtr]::Zero, "Environment", $SMTO_ABORTIFHUNG, 2000, [ref]$result)
    } catch {
        # Non-fatal if broadcast fails
    }
}

# -----------------------------------------------------------------------------
# 3. Handle Uninstallation
# -----------------------------------------------------------------------------
if ($Uninstall) {
    Write-Host "`n[CommandCore] Uninstalling CommandCore..." -ForegroundColor Cyan

    # Remove from Machine & User PATH
    foreach ($scope in @([EnvironmentVariableTarget]::Machine, [EnvironmentVariableTarget]::User)) {
        $scopeName = if ($scope -eq [EnvironmentVariableTarget]::Machine) { "System PATH" } else { "User PATH" }
        try {
            $existingPath = [Environment]::GetEnvironmentVariable("Path", $scope)
            if ($existingPath) {
                $paths = $existingPath -split ";" | Where-Object { $_.Trim() -ne "" }
                $cleanedPaths = $paths | Where-Object {
                    try {
                        $normalized = [System.IO.Path]::GetFullPath($_).TrimEnd("\")
                        $destNormalized = [System.IO.Path]::GetFullPath($Destination).TrimEnd("\")
                        $normalized -ne $destNormalized
                    } catch {
                        $true
                    }
                }

                if ($paths.Count -ne $cleanedPaths.Count) {
                    $newPath = ($cleanedPaths -join ";")
                    [Environment]::SetEnvironmentVariable("Path", $newPath, $scope)
                    Write-Host "  [-] Removed '$Destination' from $scopeName." -ForegroundColor Yellow
                    Broadcast-EnvironmentChange
                } else {
                    Write-Host "  [i] '$Destination' was not present in $scopeName." -ForegroundColor Gray
                }
            }
        } catch {
            Write-Warning "Could not update ${scopeName}: $_"
        }
    }

    # Remove Windows Terminal Fragment if present
    $fragDirs = @(
        (Join-Path $env:ProgramData "Microsoft\Windows Terminal\Fragments\CommandCore"),
        (Join-Path $env:LOCALAPPDATA "Microsoft\Windows Terminal\Fragments\CommandCore")
    )
    foreach ($fragDir in $fragDirs) {
        try {
            if (Test-Path -LiteralPath $fragDir -ErrorAction SilentlyContinue) {
                Remove-Item -LiteralPath $fragDir -Recurse -Force -ErrorAction SilentlyContinue
                Write-Host "  [-] Removed Windows Terminal profile fragment: $fragDir" -ForegroundColor Yellow
            }
        } catch {
            # Non-fatal during uninstallation
        }
    }

    # Delete installation files
    if (Test-Path $Destination) {
        try {
            Remove-Item -Recurse -Force $Destination
            Write-Host "  [-] Removed installation folder: $Destination" -ForegroundColor Green
        } catch {
            Write-Warning "Failed to completely remove $Destination. Some files may be in use."
        }
    } else {
        Write-Host "  [i] Installation folder $Destination does not exist." -ForegroundColor Gray
    }

    Write-Host "`n[CommandCore] Uninstallation complete.`n" -ForegroundColor Green
    return
}

# -----------------------------------------------------------------------------
# 4. Handle Installation
# -----------------------------------------------------------------------------
Write-Host "`n========================================================" -ForegroundColor Cyan
Write-Host "      CommandCore (cmdc) Installer" -ForegroundColor Cyan
Write-Host "========================================================`n" -ForegroundColor Cyan

$srcDir = $PSScriptRoot
$repoRoot = Split-Path -Parent $srcDir

# Search for cmdc.exe
$srcExe = $null
foreach ($cand in @(
    (Join-Path $srcDir "cmdc.exe"),
    (Join-Path $srcDir "bin\cmdc.exe"),
    (Join-Path $repoRoot "bin\cmdc.exe"),
    (Join-Path $repoRoot "cmdc.exe")
)) {
    if (Test-Path $cand) {
        $srcExe = $cand
        break
    }
}

if (-not $srcExe) {
    Write-Error "[CommandCore Installer] cmdc.exe not found in $srcDir or $repoRoot\bin. Build the binary first."
    exit 1
}

# Ensure destination directory exists
if (-not (Test-Path $Destination)) {
    Write-Host "  [+] Creating directory: $Destination" -ForegroundColor Cyan
    New-Item -ItemType Directory -Path $Destination -Force | Out-Null
}

$destExe = Join-Path $Destination "cmdc.exe"
$destIcon = Join-Path $Destination "commandcore.png"

# Copy binary
Write-Host "  [+] Installing cmdc.exe -> $destExe" -ForegroundColor Cyan
Copy-Item -Path $srcExe -Destination $destExe -Force

# Copy documentation, license, icon & uninstall scripts
$assetFiles = @(
    "command-reference.md",
    "README.md",
    "LICENSE",
    "user-guide.md",
    "changelog.txt",
    "uninstall.bat",
    "commandcore.png"
)

foreach ($asset in $assetFiles) {
    $assetSrc = $null
    foreach ($cand in @(
        (Join-Path $srcDir $asset),
        (Join-Path $srcDir "bin\$asset"),
        (Join-Path $repoRoot $asset),
        (Join-Path $repoRoot "bin\$asset")
    )) {
        if (Test-Path $cand) {
            $assetSrc = $cand
            break
        }
    }
    if ($assetSrc) {
        Copy-Item -Path $assetSrc -Destination (Join-Path $Destination $asset) -Force
        Write-Host "  [+] Copied $asset -> $Destination" -ForegroundColor Gray
    }
}

# Always copy install.ps1 as well for future uninstallation
Copy-Item -Path $PSCommandPath -Destination (Join-Path $Destination "install.ps1") -Force

# -----------------------------------------------------------------------------
# 5. Add to PATH Environment Variable (Machine-wide or User)
# -----------------------------------------------------------------------------
$targetScope = if ($isUserTarget) { [EnvironmentVariableTarget]::User } else { [EnvironmentVariableTarget]::Machine }
$scopeName   = if ($isUserTarget) { "User PATH" } else { "System PATH (Machine-wide)" }

$existingPath = [Environment]::GetEnvironmentVariable("Path", $targetScope)
$destNormalized = [System.IO.Path]::GetFullPath($Destination).TrimEnd("\")

$alreadyInPath = $false
if ($existingPath) {
    foreach ($p in ($existingPath -split ";")) {
        if ($p.Trim() -ne "") {
            try {
                if ([System.IO.Path]::GetFullPath($p).TrimEnd("\") -eq $destNormalized) {
                    $alreadyInPath = $true
                    break
                }
            } catch {
                # Ignore invalid path tokens
            }
        }
    }
}

if (-not $alreadyInPath) {
    Write-Host "  [+] Adding $Destination to $scopeName..." -ForegroundColor Cyan
    $newPath = if ([string]::IsNullOrWhiteSpace($existingPath)) { $Destination } else { "$existingPath;$Destination" }
    try {
        [Environment]::SetEnvironmentVariable("Path", $newPath, $targetScope)
        Write-Host "  [OK] $scopeName successfully updated." -ForegroundColor Green
        Broadcast-EnvironmentChange
    } catch {
        Write-Warning "Could not update $scopeName automatically: $_. Please add $Destination to your PATH manually."
    }
} else {
    Write-Host "  [i] $Destination is already in $scopeName." -ForegroundColor Gray
}

# Update current session PATH so immediate checks pass
if ($env:Path -notlike "*$Destination*") {
    $env:Path = "$env:Path;$Destination"
}

# -----------------------------------------------------------------------------
# 6. Windows Terminal Profile Registration (JSON Fragment Extension)
# -----------------------------------------------------------------------------
$terminalProfileStatus = "Skipped"

if (-not $SkipTerminalProfile) {
    try {
        $fragBase = if ($isUserTarget) {
            Join-Path $env:LOCALAPPDATA "Microsoft\Windows Terminal\Fragments\CommandCore"
        } else {
            Join-Path $env:ProgramData "Microsoft\Windows Terminal\Fragments\CommandCore"
        }

        if (-not (Test-Path -LiteralPath $fragBase -ErrorAction SilentlyContinue)) {
            New-Item -ItemType Directory -Path $fragBase -Force | Out-Null
        }

        # Copy icon into fragment folder for standalone self-contained resolution
        if (Test-Path -LiteralPath $destIcon -ErrorAction SilentlyContinue) {
            Copy-Item -Path $destIcon -Destination (Join-Path $fragBase "commandcore.png") -Force
        }

        # Escape backslashes for JSON
        $jsonDestExe = $destExe.Replace('\', '\\')
        $jsonDestIcon = $destIcon.Replace('\', '\\')

        $jsonContent = @"
{
  "`$schema": "https://aka.ms/terminal-profiles-schema",
  "profiles": [
    {
      "guid": "{b49d9494-1a3b-4f96-b0e6-5c50c0576cf1}",
      "name": "CommandCore",
      "commandline": "\"$jsonDestExe\"",
      "icon": "$jsonDestIcon",
      "startingDirectory": "%USERPROFILE%"
    }
  ]
}
"@
        $jsonPath = Join-Path $fragBase "commandcore.json"
        [System.IO.File]::WriteAllText($jsonPath, $jsonContent, [System.Text.Encoding]::UTF8)
        Write-Host "  [+] Registered Windows Terminal Profile Fragment: $jsonPath" -ForegroundColor Green
        $terminalProfileStatus = "Configured (Auto-discovered via Windows Terminal Fragments)"
    } catch {
        Write-Warning "Could not register Windows Terminal profile fragment automatically: $_"
        $terminalProfileStatus = "Manual configuration available"
    }
}

# -----------------------------------------------------------------------------
# 7. Verify Installation
# -----------------------------------------------------------------------------
Write-Host "`n[CommandCore] Verifying installed binary..." -ForegroundColor Cyan
try {
    $verOutput = & $destExe /c "ver"
    Write-Host "  [OK] Verification passed: $verOutput" -ForegroundColor Green
} catch {
    Write-Warning "Could not verify cmdc.exe execution: $_"
}

$jsonDestExe = $destExe.Replace('\', '\\')
$jsonDestIcon = $destIcon.Replace('\', '\\')

Write-Host @"

========================================================
 Installation Succeeded!
========================================================
 Binary Location  : $destExe
 Icon Location    : $destIcon
 PATH Scope       : $scopeName
 Windows Terminal : $terminalProfileStatus

 You can now launch CommandCore from any command prompt,
 PowerShell, or Windows Terminal window by running:

     cmdc

 Windows Terminal Profile (if adding manually to settings.json):
 {
   "name": "CommandCore",
   "commandline": "\"$jsonDestExe\"",
   "icon": "$jsonDestIcon",
   "startingDirectory": "%USERPROFILE%"
 }

 To uninstall in the future, run:
     powershell -File "$PSCommandPath" -Uninstall
========================================================

"@ -ForegroundColor Green
