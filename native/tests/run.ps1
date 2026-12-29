# Tests for Wasabi. Needs LLVM-MinGW, as build.ps1 does.
#   -Set fast  no window and no sound device
#   -Set slow  tests that need more: the file registration in a test registry key; and a test copy of Wasabi driven
#              through its window (needs Python, an unlocked screen and a speaker), which prints size, memory and CPU
#   -Only a,b           just these tests, of either set
#   -Part together      just the programs that can run beside others; -Part alone: just the ones that cannot
#   -Jobs <n>           at most this many compilers or test programs at once (default: the processor count less one)
# A test is tests\<name>_test.cpp. Its first line says where it belongs and which files of src it links:
#   // run.ps1: fast links core tags          (or slow; "alone" after the set for one that must have the PC to itself)
# Each program gets its own temp folder, and RECORDER_DATA and APPDATA of its own. The window tests (ui_test.py and
# every ui_*_test.py) and measure.py belong to the slow set and always run one at a time.
# Builds into native\build\test. Never touches Wasabi.exe. What a stopped run left behind (test folders and notes in
# %TEMP%, HKCU\Software\WasabiTest-*) is removed at the start and the end.
param([string]$Set = 'fast', [string[]]$Only, [string]$Part, [int]$Jobs)
$ErrorActionPreference = 'Stop'
if ($Set -notin 'fast', 'slow') { throw "Unknown test set '$Set'. There are: fast, slow" }
if ($Part -and $Part -notin 'together', 'alone') { throw "Unknown part '$Part'. There are: together, alone" }
$clock = [Diagnostics.Stopwatch]::StartNew()
$native = Split-Path $PSScriptRoot
. "$native\opus.ps1" -Jobs $Jobs   # Get-Jobs, Get-Key and Invoke-Pool
$Jobs = Get-Jobs $Jobs
$src, $third, $out = "$native\src", "$native\third_party", "$native\build\test"

# What there is to test, and which of it was asked for
$programs = @(Get-ChildItem -LiteralPath $PSScriptRoot -Filter *_test.cpp | Sort-Object Name | ForEach-Object { @{ name = $_.BaseName; file = $_ } })
$scripts = @(@(Get-Item -LiteralPath "$PSScriptRoot\ui_test.py") + @(Get-ChildItem -LiteralPath $PSScriptRoot -Filter ui_*_test.py | Sort-Object Name) |
    ForEach-Object { @{ name = $_.BaseName; file = $_; limit = 600 } }) + @{ name = 'measure'; file = Get-Item -LiteralPath "$PSScriptRoot\measure.py"; limit = 180 }
$asked = @($Only | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })  # -File passes a,b as one text
if ($PSBoundParameters.ContainsKey('Only')) {
    if (-not $asked) { throw '-Only needs a test name' }
    $names = @($programs + $scripts | ForEach-Object { $_.name })
    $unknown = @($asked | Where-Object { $_ -notin $names })
    if ($unknown) { throw "Unknown test '$($unknown -join "', '")'. There are: $($names -join ', ')" }
    $programs = @($programs | Where-Object { $_.name -in $asked })
}
foreach ($p in $programs) {
    $line = Get-Content -LiteralPath $p.file.FullName -TotalCount 1
    if ($line -cnotmatch '^// run\.ps1: (fast|slow)( alone)? links(( [A-Za-z0-9_]+)*)\s*$') {
        throw "$($p.file.Name) does not say how to run it. Its first line must be: // run.ps1: fast|slow [alone] links <files of src>"
    }
    $p.set, $p.alone = $Matches[1], [bool]$Matches[2]
    $p.links = @($Matches[3] -split ' ' | Where-Object { $_ })
}
if ($asked) {
    $scripts = @($scripts | Where-Object { $_.name -in $asked })
    $label = "tests ($($asked -join ', '))"
} else {
    $programs = @($programs | Where-Object { $_.set -eq $Set })
    if ($Set -ne 'slow') { $scripts = @() }
    $label = "$Set tests"
}
$run = @($programs | Where-Object { -not $Part -or $_.alone -eq ($Part -eq 'alone') })
if ($Part -eq 'together') { $scripts = @() }
if (-not $run -and -not $scripts) { throw "There is nothing to run in the $label, part '$Part'" }

$gcc = Get-Command x86_64-w64-mingw32-clang++ -ErrorAction SilentlyContinue
if ($gcc) { $bin = Split-Path $gcc.Source } else {
    $found = Get-ChildItem "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\MartinStorsjo.LLVM-MinGW*" -Recurse -Filter clang++.exe -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $found) { throw 'LLVM-MinGW was not found. Run: winget install MartinStorsjo.LLVM-MinGW.UCRT --scope user, then open a new PowerShell window and run this again' }
    $bin = $found.DirectoryName
}
if ($scripts) {
    $python = (Get-Command python -ErrorAction SilentlyContinue).Source
    if (-not $python) { throw 'Python was not found; the slow tests need it.' }
    & $python -B "$PSScriptRoot\drive.py"  # fail now, not after the build, if there is no desktop
    if ($LASTEXITCODE -ne 0) { exit 1 }
}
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
if ($env:WASABI_LOCK_HELD) { [IO.File]::WriteAllText($env:WASABI_LOCK_HELD, '') }  # check.ps1 starts its time limit here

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
$hashes = @{}   # for Get-Key, so that each input is read once
Remove-Leftovers

if ($scripts) { & "$native\build.ps1" -Out "$out\app" -Jobs $Jobs }   # on its own, so that -Jobs holds
& "$native\opus.ps1" -Bin $bin -Jobs $Jobs
$opus = "$native\build\opus\libopus.a"

# ui_flac_test.py records with a stand-in: the test build just made, with tests\fake_recorder.cpp for its recorder.
# Into build\test\fake only and under another name, so that it can never be Wasabi.exe.
if ($scripts | Where-Object { $_.name -in 'ui_flac_test', 'ui_commands_test' }) {
    $fake = "$out\fake"
    New-Item -ItemType Directory -Force $fake | Out-Null
    $strip = '-Os', '-flto'
    $compile = $strip + @('-std=c++20', '-fno-rtti', '-Werror', '-Wall', '-Wextra', '-DUNICODE', '-D_UNICODE', '-isystem', $third, '-isystem', "$third\opus\include", '-c')
    & "$bin\clang++.exe" @compile '-DRecorder=RealRecorder' "$src\audio.cpp" -o "$fake\audio.o"   # the real one, unused
    if ($LASTEXITCODE -ne 0) { throw 'Could not compile audio.cpp for the stand-in build' }
    & "$bin\clang++.exe" @compile "$PSScriptRoot\fake_recorder.cpp" -o "$fake\fake_recorder.o"
    if ($LASTEXITCODE -ne 0) { throw 'Could not compile fake_recorder.cpp' }
    $objects = @(Get-ChildItem $src -Include *.c, *.cpp, *.rc -Recurse | Where-Object { $_.Name -ne 'audio.cpp' } | ForEach-Object { "$out\app\$($_.Name).o" })
    & "$bin\clang++.exe" @objects "$fake\audio.o" "$fake\fake_recorder.o" $opus @strip -s -static -municode -mwindows '-Wl,--gc-sections' -o "$fake\WasabiFake.exe" -lgdiplus -lgdi32 -lmsimg32 -luser32 -lole32 -loleaut32 -loleacc -lshell32 -lshlwapi -ldwmapi -lcomdlg32 -ladvapi32 -luuid -lpropsys -lcomctl32
    if ($LASTEXITCODE -ne 0) { throw 'Could not link the stand-in build' }
}

# Compile: the files of src that are linked, once each, and every test into a folder of its own
$common = @((Get-Item -LiteralPath $PSCommandPath), (Get-Item -LiteralPath "$native\opus.ps1"), (Get-Item -LiteralPath "$bin\clang++.exe")) +
    @(Get-ChildItem -LiteralPath $third -File) + @(Get-ChildItem -LiteralPath "$third\opus\include" -File)
$ours = $common + @(Get-ChildItem -LiteralPath $src -File | Where-Object { $_.Name -ne 'miniaudio.c' }) +
    @(Get-ChildItem -LiteralPath $PSScriptRoot -Filter *.h)
$flags = @('-O1', '-DUNICODE', '-D_UNICODE', '-isystem', $third, '-isystem', "$third\opus\include")
$cpp = @('-std=c++20', '-fno-rtti', '-Wall', '-Wextra', '-Werror') + $flags
$units = [ordered]@{}
function Add-Unit($name, $source, $folder) {
    if ($units.Contains($name)) { return }
    $u = @{ name = $name; object = "$folder\$name.o"; stamp = "$folder\$name.key" }
    if ($source -like '*.c') {
        $u.exe, $u.arguments = "$bin\clang.exe", (@('-w') + $flags)
        $u.key = Get-Key ($common + @(Get-Item -LiteralPath $source)) $hashes
    } else {
        $u.exe, $u.arguments = "$bin\clang++.exe", $cpp
        $u.key = Get-Key ($ours + @(Get-Item -LiteralPath $source)) $hashes
    }
    $u.arguments += @('-c', $source, '-o', $u.object)
    $units[$name] = $u
}
$failed = @()
$usable = @()
foreach ($p in $programs) {
    $p.folder = "$out\$($p.name)"
    New-Item -ItemType Directory -Force $p.folder | Out-Null
    $missing = @($p.links | Where-Object { -not (Test-Path -LiteralPath "$src\$_.cpp") -and -not (Test-Path -LiteralPath "$src\$_.c") })
    if ($missing) {
        Write-Host "FAIL $($p.name): there is no file in src called $($missing -join ', ')"
        $failed += $p.name
        continue
    }
    foreach ($link in $p.links) {
        $source = if (Test-Path -LiteralPath "$src\$link.cpp") { "$src\$link.cpp" } else { "$src\$link.c" }
        Add-Unit $link $source $out
    }
    Add-Unit $p.name $p.file.FullName $p.folder
    $usable += $p
}
$stale = @($units.Values | Where-Object {
    -not ((Test-Path -LiteralPath $_.object) -and (Test-Path -LiteralPath $_.stamp) -and [IO.File]::ReadAllText($_.stamp) -eq $_.key) })
foreach ($u in $stale) { foreach ($old in $u.object, $u.stamp) { if (Test-Path -LiteralPath $old) { Remove-Item -LiteralPath $old } } }
Invoke-Pool $stale $Jobs {
    param($t)
    if (-not $t.ok) { Write-Host "----- $($t.name) -----`n$($t.output)" }
    else { if ($t.output) { Write-Host $t.output }; [IO.File]::WriteAllText($t.stamp, $t.key) }
}
$broken = @($stale | Where-Object { -not $_.ok } | ForEach-Object { $_.name })

# Link. A program whose files did not all compile is named and left out; the others go on.
$libs = @($opus) + @('ole32', 'oleaut32', 'oleacc', 'uuid', 'propsys', 'shell32', 'shlwapi', 'user32', 'advapi32', 'gdi32', 'ws2_32' | ForEach-Object { "-l$_" })
$built = @()
$links = @()
foreach ($p in $usable) {
    $bad = @(@($p.name) + $p.links | Where-Object { $_ -in $broken })
    $p.exe, $stamp = "$($p.folder)\$($p.name).exe", "$($p.folder)\$($p.name).exe.key"
    if ($bad) {
        Write-Host "FAIL $($p.name): could not compile $($bad -join ', ')"
        $failed += $p.name
        if (Test-Path -LiteralPath $p.exe) { Remove-Item -LiteralPath $p.exe }
        continue
    }
    $objects = @($units[$p.name].object) + @($p.links | ForEach-Object { $units[$_].object })
    $key = (@($units[$p.name].key) + @($p.links | ForEach-Object { $units[$_].key }) + (Get-FileHash -LiteralPath $opus).Hash + $libs) -join "`n"
    # Linked again only when something changed: a new program is slow to start while the virus scanner looks at it
    if ((Test-Path -LiteralPath $p.exe) -and (Test-Path -LiteralPath $stamp) -and [IO.File]::ReadAllText($stamp) -eq $key) { $built += $p; continue }
    foreach ($old in $p.exe, $stamp) { if (Test-Path -LiteralPath $old) { Remove-Item -LiteralPath $old } }  # never run an old one
    $links += @{ name = $p.name; program = $p; stamp = $stamp; key = $key; exe = "$bin\clang++.exe"
                 arguments = $objects + @('-static', '-municode', '-o', $p.exe) + $libs }
}
Invoke-Pool $links $Jobs { param($t) if (-not $t.ok) { Write-Host "----- $($t.name) -----`n$($t.output)" } }
foreach ($l in $links) {
    if ($l.ok) { [IO.File]::WriteAllText($l.stamp, $l.key); $built += $l.program }
    else { Write-Host "FAIL $($l.name): could not link"; $failed += $l.name }
}
Write-Host ("Built in {0:n1} s" -f $clock.Elapsed.TotalSeconds)

$data = Join-Path ([IO.Path]::GetTempPath()) "wasabi test $([guid]::NewGuid().ToString('N'))"
$unchecked = ''
try {
    $together, $alone = @(), @()
    foreach ($p in $run | Where-Object { $_.name -in @($built | ForEach-Object { $_.name }) }) {
        $folder = "$data\$($p.name)"   # not-checked.txt goes here, beside the folder the program is given
        New-Item -ItemType Directory "$folder\files\profile", "$folder\appdata" | Out-Null
        $task = @{ name = $p.name; exe = $p.exe; limit = 120; arguments = @("$folder\files", "$PSScriptRoot\samples")
                   env = @{ RECORDER_DATA = "$folder\appdata"; APPDATA = "$folder\appdata"; USERPROFILE = "$folder\files\profile" } }
        if ($p.alone) { $alone += $task } else { $together += $task }
    }
    $report = {
        param($t)
        if ($t.output) { Write-Host $t.output }
        Write-Host ('{0}  {1} ({2:n1} s)' -f $(if ($t.ok) { 'ok  ' } else { 'FAIL' }), $t.name, $t.seconds)
    }
    Invoke-Pool $together $Jobs $report
    Invoke-Pool $alone 1 $report
    $failed += @($together + $alone | Where-Object { -not $_.ok } | ForEach-Object { $_.name })
    foreach ($task in $together + $alone) {
        $note = "$data\$($task.name)\not-checked.txt"
        if (Test-Path -LiteralPath $note) { $unchecked += " - " + ((Get-Content -LiteralPath $note) -join ', ') }
    }
} finally {
    if (Test-Path -LiteralPath $data) {
        try { Remove-Item -LiteralPath $data -Recurse } catch { Write-Host "Could not remove the test folder $data" }
    }
}

# With the real USERPROFILE and APPDATA: these watch that the user's own folders stay as they were. One at a time, as
# they share the speaker, have time limits and measure CPU.
if ($scripts) {
    $note = Join-Path ([IO.Path]::GetTempPath()) "wasabi note $([guid]::NewGuid().ToString('N')).txt"
    $env:WASABI_TEST_NOTE = $note
    $env:WASABI_TEST_PARENT = $PID  # drive.py ends Python, and so the test copy, if this process is killed
    foreach ($script in $scripts) {
        $info = New-Object Diagnostics.ProcessStartInfo $python, "-B `"$($script.file.FullName)`" `"$out\app\Wasabi.exe`""
        $info.UseShellExecute = $false
        $began = $clock.Elapsed.TotalSeconds
        $process = [Diagnostics.Process]::Start($info)
        $ok = $process.WaitForExit($script.limit * 1000)
        if (-not $ok) {
            $process.Kill(); $process.WaitForExit()
            Write-Host "FAIL $($script.name): still running after $($script.limit) s, so it was stopped"
        } elseif ($process.ExitCode -ne 0) {
            $ok = $false
            Write-Host "FAIL $($script.name): exit code $($process.ExitCode)"
        }
        if (-not $ok) { $failed += $script.name }
        Write-Host ('{0}  {1} ({2:n1} s)' -f $(if ($ok) { 'ok  ' } else { 'FAIL' }), $script.name, ($clock.Elapsed.TotalSeconds - $began))
    }
    $env:WASABI_TEST_NOTE = $env:WASABI_TEST_PARENT = $null
    if (Test-Path -LiteralPath $note) {
        $unchecked += " - " + ((Get-Content -LiteralPath $note) -join ', ')
        Remove-Item -LiteralPath $note
    }
}
$seconds = "{0:n1} s" -f $clock.Elapsed.TotalSeconds
if ($failed) { Write-Host "Wasabi $label FAILED ($($failed -join ', ')) in $seconds$unchecked"; exit 1 }
Write-Host "Wasabi $label passed in $seconds$unchecked"
} finally {
    try { Remove-Leftovers } catch { Write-Host "Could not look for test leftovers: $_" }
    $lock.ReleaseMutex()
    $lock.Dispose()
}
