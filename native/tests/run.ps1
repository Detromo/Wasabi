# Tests for Wasabi. Needs LLVM-MinGW, as build.ps1 does.
#   -Set fast  no window and no sound device
#   -Set slow  builds a test copy of Wasabi and drives it through its window (needs Python, an unlocked screen and a
#              speaker), tests the file registration in a test registry key, and prints size, memory and CPU
# Builds into native\build\test; test files go to a new temp folder. Never touches Wasabi.exe. What a stopped run left
# behind (test folders and notes in %TEMP%, HKCU\Software\WasabiTest-*) is removed at the start and the end.
param([string]$Set = 'fast')
$ErrorActionPreference = 'Stop'
if ($Set -notin 'fast', 'slow') { throw "Unknown test set '$Set'. There are: fast, slow" }
$clock = [Diagnostics.Stopwatch]::StartNew()
$gcc = Get-Command x86_64-w64-mingw32-clang++ -ErrorAction SilentlyContinue
if ($gcc) { $bin = Split-Path $gcc.Source } else {
    $found = Get-ChildItem "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\MartinStorsjo.LLVM-MinGW*" -Recurse -Filter clang++.exe | Select-Object -First 1
    if (-not $found) { throw 'LLVM-MinGW was not found. Run: winget install MartinStorsjo.LLVM-MinGW.UCRT --scope user' }
    $bin = $found.DirectoryName
}
if ($Set -eq 'slow') {
    $python = (Get-Command python -ErrorAction SilentlyContinue).Source
    if (-not $python) { throw 'Python was not found; the slow tests need it.' }
    & $python -B "$PSScriptRoot\drive.py"  # fail now, not after the build, if there is no desktop
    if ($LASTEXITCODE -ne 0) { exit 1 }
}
$native = Split-Path $PSScriptRoot
$src, $third, $out = "$native\src", "$native\third_party", "$native\build\test"
New-Item -ItemType Directory -Force $out | Out-Null

# One run at a time: two could mark an object built from old source as current, or remove each other's test folders.
$lock = New-Object Threading.Mutex $false, 'Global\WasabiTests'
$wait = 300
try {
    if (-not $lock.WaitOne(0)) {
        Write-Host "Waiting for another test run to finish (at most $wait s)"
        if (-not $lock.WaitOne($wait * 1000)) { throw "Another Wasabi test run is still going after $wait s. Stop it, then run this again." }
    }
} catch [Threading.AbandonedMutexException] {
    Write-Host 'An earlier test run was stopped half way; carrying on'  # the mutex is ours now; unfinished files have no key
}
try {

function Remove-Folder([IO.DirectoryInfo]$folder) {  # a link inside is removed itself, never what it points to
    foreach ($item in $folder.GetFileSystemInfos()) {
        if ($item -is [IO.DirectoryInfo] -and -not ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { Remove-Folder $item }
        else { $item.Delete() }
    }
    $folder.Delete()
}
function Remove-Leftovers {  # of runs that were stopped half way; only names made here, directly in TEMP and in Software
    $temp = [IO.DirectoryInfo][IO.Path]::GetTempPath()
    $link = [IO.FileAttributes]::ReparsePoint
    # The names as made by tempfile.mkdtemp in drive.py, by this script and by shell_test.cpp
    foreach ($kind in @{ prefix = 'wasabi ui '; made = '[a-z0-9_]{8}' }, @{ prefix = 'wasabi test '; made = '[0-9a-f]{32}' }) {
        foreach ($folder in $temp.GetDirectories("$($kind.prefix)*")) {
            if ($folder.Name -cnotmatch "^$($kind.prefix)$($kind.made)`$" -or $folder.Attributes -band $link) { continue }
            # Renamed first, which Windows refuses while something in it is in use: then nothing in it is touched. The
            # new name has the same form, so that a later run finds what could not be deleted.
            $length = if ($kind.prefix -eq 'wasabi ui ') { 8 } else { 32 }
            try {
                $folder.MoveTo((Join-Path $temp.FullName "$($kind.prefix)$([guid]::NewGuid().ToString('N').Substring(0, $length))"))
                Remove-Folder $folder
            } catch { Write-Host "Left the old test folder $($folder.FullName), which is in use or cannot be removed" }
        }
    }
    foreach ($file in $temp.GetFiles('wasabi note *')) {
        if ($file.Name -cnotmatch '^wasabi note [0-9a-f]{32}\.txt$' -or $file.Attributes -band $link) { continue }
        try { $file.Delete() } catch { Write-Host "Could not remove the old test note $($file.FullName)" }
    }
    $software = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Software', $true)
    foreach ($key in $software.GetSubKeyNames()) {
        if ($key -cnotmatch '^WasabiTest-[0-9]+-[0-9]+$') { continue }
        try { $software.DeleteSubKeyTree($key) } catch { Write-Host "Could not remove the old test key HKCU\Software\$key" }
    }
    $software.Close()
}
function Start-Program($exe, $arguments, [switch]$Capture) {  # every argument quoted, for paths with spaces
    $info = New-Object Diagnostics.ProcessStartInfo $exe, (($arguments | ForEach-Object { "`"$_`"" }) -join ' ')
    $info.UseShellExecute = $false
    $info.RedirectStandardError = [bool]$Capture
    [Diagnostics.Process]::Start($info)
}
function Test-Program($name, $exe, $arguments, $limit) {  # false if it fails or is still running after $limit s
    $process = Start-Program $exe $arguments
    if (-not $process.WaitForExit($limit * 1000)) {
        $process.Kill(); $process.WaitForExit()
        Write-Host "FAIL ${name}: still running after $limit s, so it was stopped"
        return $false
    }
    if ($process.ExitCode -ne 0) { Write-Host "FAIL ${name}: exit code $($process.ExitCode)" }
    $process.ExitCode -eq 0
}
function Get-Key($files) {  # changes when any input changes, whatever its date says
    ($files | ForEach-Object { "$($_.FullName) $((Get-FileHash -LiteralPath $_.FullName).Hash)" }) -join "`n"
}
Remove-Leftovers

$common = @((Get-Item -LiteralPath $PSCommandPath), (Get-Item -LiteralPath "$bin\clang++.exe")) + @(Get-ChildItem $third -File)
$ours = $common + @(Get-ChildItem $src -File | Where-Object { $_.Name -ne 'miniaudio.c' }) + @(Get-Item -LiteralPath "$PSScriptRoot\check.h")
$flags = @('-O1', '-DUNICODE', '-D_UNICODE', '-isystem', $third)
$cpp = @('-std=c++20', '-fno-rtti', '-Wall', '-Wextra', '-Werror') + $flags
if ($Set -eq 'fast') {
    $units = @(
        @{ name = 'miniaudio'; compiler = 'clang.exe'; source = "$src\miniaudio.c"; flags = @('-w') + $flags; inputs = $common + @(Get-Item -LiteralPath "$src\miniaudio.c") }
        @{ name = 'aac'; source = "$src\aac.cpp" }
        @{ name = 'core'; source = "$src\core.cpp" }
        @{ name = 'tags'; source = "$src\tags.cpp" }
        @{ name = 'core_test'; source = "$PSScriptRoot\core_test.cpp" }
        @{ name = 'audio_test'; source = "$PSScriptRoot\audio_test.cpp" }
    )
    $programs = [ordered]@{ core_test = 'core_test', 'core', 'tags'; audio_test = 'audio_test', 'aac', 'miniaudio' }
} else {
    & "$native\build.ps1" -Out "$out\app"
    $units = @(
        @{ name = 'shell'; source = "$src\shell.cpp" }
        @{ name = 'shell_test'; source = "$PSScriptRoot\shell_test.cpp" }
    )
    $programs = [ordered]@{ shell_test = 'shell_test', 'shell' }
}
$running = @()
foreach ($u in $units) {
    if (-not $u.compiler) { $u.compiler = 'clang++.exe'; $u.flags = $cpp; $u.inputs = $ours + @(Get-Item -LiteralPath $u.source) }
    $object, $stamp = "$out\$($u.name).o", "$out\$($u.name).key"
    $key = Get-Key $u.inputs
    if ((Test-Path -LiteralPath $object) -and (Test-Path -LiteralPath $stamp) -and [IO.File]::ReadAllText($stamp) -eq $key) { continue }
    foreach ($old in $object, $stamp) { if (Test-Path -LiteralPath $old) { Remove-Item -LiteralPath $old } }
    $process = Start-Program "$bin\$($u.compiler)" (@($u.flags) + @('-c', $u.source, '-o', $object)) -Capture
    $running += @{ name = $u.name; process = $process; messages = $process.StandardError.ReadToEndAsync(); stamp = $stamp; key = $key }
}
$broken = @()
foreach ($r in $running) {
    $r.process.WaitForExit()
    if ($r.messages.Result) { Write-Host $r.messages.Result }
    if ($r.process.ExitCode -eq 0) { [IO.File]::WriteAllText($r.stamp, $r.key) } else { $broken += $r.name }
}
if ($broken) { throw "Could not compile: $($broken -join ', ')" }

$libs = '-lole32', '-loleaut32', '-luuid', '-lpropsys', '-lshell32', '-lshlwapi', '-luser32', '-ladvapi32', '-lgdi32'
foreach ($name in $programs.Keys) {
    $exe, $stamp = "$out\$name.exe", "$out\$name.exe.key"
    $key = ($programs[$name] | ForEach-Object { [IO.File]::ReadAllText("$out\$_.key") }) -join "`n"
    # Linked again only when an object changed: a new program is slow to start while the virus scanner looks at it
    if ((Test-Path -LiteralPath $exe) -and (Test-Path -LiteralPath $stamp) -and [IO.File]::ReadAllText($stamp) -eq $key) { continue }
    foreach ($old in $exe, $stamp) { if (Test-Path -LiteralPath $old) { Remove-Item -LiteralPath $old } }  # never run an old one
    $objects = $programs[$name] | ForEach-Object { "$out\$_.o" }
    $link = Start-Program "$bin\clang++.exe" (@($objects) + @('-static', '-municode', '-o', $exe) + $libs)
    $link.WaitForExit()
    if ($link.ExitCode -ne 0) { throw "Could not link $name.exe" }
    [IO.File]::WriteAllText($stamp, $key)
}
Write-Host ("Built in {0:n1} s" -f $clock.Elapsed.TotalSeconds)

$data = Join-Path ([IO.Path]::GetTempPath()) "wasabi test $([guid]::NewGuid().ToString('N'))"
New-Item -ItemType Directory "$data\profile", "$data\appdata" | Out-Null
$saved = @{ RECORDER_DATA = $env:RECORDER_DATA; USERPROFILE = $env:USERPROFILE; APPDATA = $env:APPDATA }
$failed = @()
try {
    $env:RECORDER_DATA = "$data\appdata"; $env:APPDATA = "$data\appdata"
    foreach ($name in $programs.Keys) {
        New-Item -ItemType Directory -Force "$data\$name\profile" | Out-Null
        $env:USERPROFILE = "$data\$name\profile"
        if (-not (Test-Program $name "$out\$name.exe" @("$data\$name", "$PSScriptRoot\samples") 120)) { $failed += $name }
    }
} finally {
    $note = "$data\not-checked.txt"
    $unchecked = if (Test-Path -LiteralPath $note) { " - " + ((Get-Content -LiteralPath $note) -join ', ') } else { '' }
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name]) }
    try { Remove-Item -LiteralPath $data -Recurse } catch { Write-Host "Could not remove the test folder $data" }
}
if ($Set -eq 'slow') {
    # With the real USERPROFILE and APPDATA again: these watch that the user's own folders stay as they were
    $note = Join-Path ([IO.Path]::GetTempPath()) "wasabi note $([guid]::NewGuid().ToString('N')).txt"
    $env:WASABI_TEST_NOTE = $note
    $env:WASABI_TEST_PARENT = $PID  # drive.py ends Python, and so the test copy, if this process is killed
    foreach ($script in @(@{ name = 'ui_test'; limit = 600 }, @{ name = 'measure'; limit = 180 })) {
        $arguments = '-B', "$PSScriptRoot\$($script.name).py", "$out\app\Wasabi.exe"
        if (-not (Test-Program $script.name $python $arguments $script.limit)) { $failed += $script.name }
    }
    $env:WASABI_TEST_NOTE = $env:WASABI_TEST_PARENT = $null
    if (Test-Path -LiteralPath $note) {
        $unchecked += " - " + ((Get-Content -LiteralPath $note) -join ', ')
        Remove-Item -LiteralPath $note
    }
}
$seconds = "{0:n1} s" -f $clock.Elapsed.TotalSeconds
if ($failed) { Write-Host "Wasabi $Set tests FAILED ($($failed -join ', ')) in $seconds$unchecked"; exit 1 }
Write-Host "Wasabi $Set tests passed in $seconds$unchecked"
} finally {
    try { Remove-Leftovers } catch { Write-Host "Could not look for test leftovers: $_" }
    $lock.ReleaseMutex()
    $lock.Dispose()
}
