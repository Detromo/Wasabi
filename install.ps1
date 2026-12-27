# Recorder - set up on this PC. No admin rights needed. Creates venv\ here and a desktop shortcut.
# Undo: delete the "Recorder" desktop shortcut and the venv folder. Recordings are not touched.
# 'Continue', not 'Stop': in Windows PowerShell 5.1 'Stop' turns any warning pip prints into a fatal error.
$ErrorActionPreference = 'Continue'

$venv = Join-Path $PSScriptRoot 'venv'
$vpy  = Join-Path $venv 'Scripts\python.exe'
$vpyw = Join-Path $venv 'Scripts\pythonw.exe'

function Find-Python {
    # Tk 9 draws the skins. The py launcher first, then python on PATH (the Microsoft Store placeholder prints nothing, so it is skipped).
    $probe = "import sys, tkinter; print(sys.executable if tkinter.TkVersion >= 9 else '')"
    foreach ($try in @({ py -3 -c $probe }, { python -c $probe })) {
        try {
            $exe = (& $try 2>$null | Select-Object -Last 1)
            if ($LASTEXITCODE -eq 0 -and $exe -and (Test-Path $exe.Trim())) { return $exe.Trim() }
        } catch { }
    }
    return $null
}

if (-not (Test-Path $vpyw)) {
    $py = Find-Python
    if (-not $py) { throw 'No Python with Tk 9 was found. Install Python 3.15 or newer from python.org (tick "Add to PATH") and run this again.' }
    Write-Host "Using $py"
    & $py -m venv $venv
    if ($LASTEXITCODE -ne 0) { throw 'Could not create the Python environment.' }
}
Write-Host 'Installing sounddevice and miniaudio (needs internet the first time)...'
& $vpy -m pip install --disable-pip-version-check --quiet -r (Join-Path $PSScriptRoot 'requirements.txt')
if ($LASTEXITCODE -ne 0) { throw 'pip could not install sounddevice and miniaudio. Check the internet connection and run this again.' }
foreach ($module in 'sounddevice', 'miniaudio', 'tkinter') {
    & $vpy -I -c "import $module" 2>$null
    if ($LASTEXITCODE -ne 0) { throw "$module does not load in this Python version." }
}
& $vpy -I -c "import sys, tkinter; sys.exit(tkinter.TkVersion < 9)"
if ($LASTEXITCODE -ne 0) { throw 'The venv folder was made with a Python that has an older Tk than 9. Delete recorder\venv and run this again.' }

$s = (New-Object -ComObject WScript.Shell).CreateShortcut((Join-Path ([Environment]::GetFolderPath('Desktop')) 'Recorder.lnk'))
$s.TargetPath       = $vpyw
$s.Arguments        = "`"$(Join-Path $PSScriptRoot 'recorder.pyw')`""
$s.WorkingDirectory = $PSScriptRoot
$s.Description      = 'Voice recorder and music player'
$s.IconLocation     = Join-Path $PSScriptRoot 'recorder.ico'
$s.Save()
Write-Host 'Done. Open "Recorder" from the desktop.'
