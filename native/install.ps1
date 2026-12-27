# Wasabi - set up on this PC. No admin rights needed. Builds Wasabi.exe if it is missing, adds a desktop shortcut
# and lists Wasabi under "Open with" for audio files. Your default programs stay as they are.
# Undo: run this again with -Uninstall. Recordings and settings are not touched.
param([switch]$Uninstall)
$ErrorActionPreference = 'Continue'

$exe    = Join-Path $PSScriptRoot 'Wasabi.exe'
$folder = Split-Path $PSScriptRoot
$link   = Join-Path ([Environment]::GetFolderPath('Desktop')) 'Wasabi.lnk'
$shell  = New-Object -ComObject WScript.Shell

function Invoke-App($option) {
    # A window program is not waited for by itself.
    $run = Start-Process -FilePath $exe -ArgumentList $option -PassThru
    if (-not $run) { return $false }
    $null = $run.Handle  # keeps the exit code readable
    if (-not $run.WaitForExit(30000)) { return $false }
    return $run.ExitCode -eq 0
}

$target = if (Test-Path -LiteralPath $link) { $shell.CreateShortcut($link).TargetPath } else { $null }

if ($Uninstall) {
    if ($target -eq $exe) {
        Remove-Item -LiteralPath $link
        if (Test-Path -LiteralPath $link) { throw 'Could not delete the desktop shortcut "Wasabi".' }
    }
    if (-not (Test-Path -LiteralPath $exe)) { throw 'Wasabi.exe is missing, so the "Open with" entries could not be removed. Run build.ps1 and then this again.' }
    if (-not (Invoke-App '--unregister')) { throw 'Could not remove Wasabi from "Open with".' }
    Write-Host 'Done. Wasabi has no shortcut and no "Open with" entries any more. Other programs, recordings and settings were not touched.'
    return
}

# Replace only a shortcut to this program. The Python version's own shortcut, Recorder, stays.
if ($null -ne $target -and -not $target.StartsWith("$folder\", [StringComparison]::OrdinalIgnoreCase)) {
    throw "The desktop already has a shortcut ""Wasabi"" to something else ($target). Rename it and run this again."
}
if (-not (Test-Path -LiteralPath $exe)) {
    Write-Host 'Building Wasabi.exe...'
    & (Join-Path $PSScriptRoot 'build.ps1')
    if (-not (Test-Path -LiteralPath $exe)) { throw 'Could not build Wasabi.exe.' }
}
if (-not (Invoke-App '--register')) { throw 'Could not add Wasabi to "Open with".' }

try {
    $s = $shell.CreateShortcut($link)
    $s.TargetPath       = $exe
    $s.Arguments        = ''
    $s.WorkingDirectory = $PSScriptRoot
    $s.Description      = 'Voice recorder and music player'
    $s.IconLocation     = "$exe,0"
    $s.Save()
} catch { throw "Could not make the desktop shortcut: $($_.Exception.Message)" }
Write-Host 'Done. Open "Wasabi" from the desktop.'
