<#
.SYNOPSIS
    Creates a Windows Desktop shortcut (.lnk) launching Apollo.exe with Apollo.ico.

.PARAMETER TargetExe
    Path to the compiled Release Apollo.exe executable.

.PARAMETER IconPath
    Path to Apollo.ico used for the shortcut icon.

.PARAMETER ShortcutPath
    Destination path for the Windows .lnk shortcut (defaults to Desktop\Apollo.lnk).
#>
[CmdletBinding()]
param(
    [string]$TargetExe = (Join-Path (Split-Path -Parent $PSScriptRoot) 'juce\build\MultimodalMusicGen_artefacts\Release\Apollo.exe'),
    [string]$IconPath = (Join-Path (Split-Path -Parent $PSScriptRoot) 'juce\Resources\Apollo.ico'),
    [string]$ShortcutPath = (Join-Path ([Environment]::GetFolderPath('Desktop')) 'Apollo.lnk')
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot

if (-not (Test-Path -LiteralPath $TargetExe)) {
    Write-Warning "Target executable not found yet at '$TargetExe' (shortcut will still be created)."
}
if (-not (Test-Path -LiteralPath $IconPath)) {
    Write-Warning "Icon file not found at '$IconPath'. Run scripts/generate-apollo-icon.ps1 first."
}

$shortcutDir = Split-Path -Parent $ShortcutPath
if ($shortcutDir -and -not (Test-Path -LiteralPath $shortcutDir)) {
    New-Item -ItemType Directory -Path $shortcutDir -Force | Out-Null
}

$wshShell = New-Object -ComObject WScript.Shell
try {
    $shortcut = $wshShell.CreateShortcut($ShortcutPath)
    $shortcut.TargetPath = $TargetExe
    $shortcut.WorkingDirectory = $repoRoot
    $shortcut.Description = 'Apollo - Neural-First AI Music Generation Workstation'
    $shortcut.IconLocation = "$IconPath,0"
    $shortcut.Save()
}
finally {
    if ($null -ne $wshShell) {
        [void][System.Runtime.InteropServices.Marshal]::ReleaseComObject($wshShell)
    }
}

Write-Output "Created Apollo Desktop shortcut:"
Write-Output ("  Shortcut:         {0}" -f $ShortcutPath)
Write-Output ("  TargetPath:       {0}" -f $TargetExe)
Write-Output ("  WorkingDirectory: {0}" -f $repoRoot)
Write-Output ("  IconLocation:     {0},0" -f $IconPath)
