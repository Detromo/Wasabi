# Tests for Wasabi that need no window and no sound device. Needs LLVM-MinGW, as build.ps1 does.
# Builds into native\build\test; test files go to a new temp folder. Never touches Wasabi.exe.
param([string]$Set = 'fast')
$ErrorActionPreference = 'Stop'
if ($Set -ne 'fast') { throw "Unknown test set '$Set'. There is only: fast" }
$clock = [Diagnostics.Stopwatch]::StartNew()
$gcc = Get-Command x86_64-w64-mingw32-clang++ -ErrorAction SilentlyContinue
if ($gcc) { $bin = Split-Path $gcc.Source } else {
    $found = Get-ChildItem "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\MartinStorsjo.LLVM-MinGW*" -Recurse -Filter clang++.exe | Select-Object -First 1
    if (-not $found) { throw 'LLVM-MinGW was not found. Run: winget install MartinStorsjo.LLVM-MinGW.UCRT --scope user' }
    $bin = $found.DirectoryName
}
$native = Split-Path $PSScriptRoot
$src, $third, $out = "$native\src", "$native\third_party", "$native\build\test"
New-Item -ItemType Directory -Force $out | Out-Null

# One run at a time per output folder: two could mark an object built from old source as current.
$sha = [Security.Cryptography.SHA256]::Create()
$name = [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($out.ToLowerInvariant()))).Replace('-', '')
$lock = New-Object Threading.Mutex $false, "Global\WasabiTests-$name"
$wait = 300
try {
    if (-not $lock.WaitOne(0)) {
        Write-Host "Waiting for another test run to finish (at most $wait s)"
        if (-not $lock.WaitOne($wait * 1000)) { throw "Another Wasabi test run is still using $out after $wait s. Stop it, then run this again." }
    }
} catch [Threading.AbandonedMutexException] {
    Write-Host 'An earlier test run was stopped half way; carrying on'  # the mutex is ours now; unfinished files have no key
}
try {

function Start-Program($exe, $arguments, [switch]$Capture) {  # every argument quoted, for paths with spaces
    $info = New-Object Diagnostics.ProcessStartInfo $exe, (($arguments | ForEach-Object { "`"$_`"" }) -join ' ')
    $info.UseShellExecute = $false
    $info.RedirectStandardError = [bool]$Capture
    [Diagnostics.Process]::Start($info)
}
function Get-Key($files) {  # changes when any input changes, whatever its date says
    ($files | ForEach-Object { "$($_.FullName) $((Get-FileHash -LiteralPath $_.FullName).Hash)" }) -join "`n"
}

$common = @((Get-Item -LiteralPath $PSCommandPath), (Get-Item -LiteralPath "$bin\clang++.exe")) + @(Get-ChildItem $third -File)
$ours = $common + @(Get-ChildItem $src -File | Where-Object { $_.Name -ne 'miniaudio.c' }) + @(Get-Item -LiteralPath "$PSScriptRoot\check.h")
$flags = @('-O1', '-DUNICODE', '-D_UNICODE', '-isystem', $third)
$cpp = @('-std=c++20', '-fno-rtti', '-Wall', '-Wextra', '-Werror') + $flags
$units = @(
    @{ name = 'miniaudio'; compiler = 'clang.exe'; source = "$src\miniaudio.c"; flags = @('-w') + $flags; inputs = $common + @(Get-Item -LiteralPath "$src\miniaudio.c") }
    @{ name = 'aac'; source = "$src\aac.cpp" }
    @{ name = 'core'; source = "$src\core.cpp" }
    @{ name = 'tags'; source = "$src\tags.cpp" }
    @{ name = 'core_test'; source = "$PSScriptRoot\core_test.cpp" }
    @{ name = 'audio_test'; source = "$PSScriptRoot\audio_test.cpp" }
)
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

$libs = '-lole32', '-loleaut32', '-luuid', '-lpropsys', '-lshell32', '-lshlwapi', '-luser32', '-ladvapi32'
$programs = @{ core_test = 'core_test', 'core', 'tags'; audio_test = 'audio_test', 'aac', 'miniaudio' }
foreach ($name in 'core_test', 'audio_test') {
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
New-Item -ItemType Directory "$data\profile", "$data\appdata", "$data\core", "$data\audio" | Out-Null
$saved = @{ RECORDER_DATA = $env:RECORDER_DATA; USERPROFILE = $env:USERPROFILE; APPDATA = $env:APPDATA }
$failed = @()
try {
    $env:RECORDER_DATA = "$data\appdata"; $env:APPDATA = "$data\appdata"
    foreach ($run in @(@{ name = 'core_test'; data = "$data\core" }, @{ name = 'audio_test'; data = "$data\audio" })) {
        New-Item -ItemType Directory -Force "$($run.data)\profile" | Out-Null
        $env:USERPROFILE = "$($run.data)\profile"
        $process = Start-Program "$out\$($run.name).exe" @($run.data, "$PSScriptRoot\samples")
        if (-not $process.WaitForExit(30000)) {
            $process.Kill(); $process.WaitForExit()
            Write-Host "FAIL $($run.name): still running after 30 s, so it was stopped"
            $failed += $run.name
        } elseif ($process.ExitCode -ne 0) {
            Write-Host "FAIL $($run.name): exit code $($process.ExitCode)"
            $failed += $run.name
        }
    }
} finally {
    $note = "$data\not-checked.txt"
    $unchecked = if (Test-Path -LiteralPath $note) { " - " + ((Get-Content -LiteralPath $note) -join ', ') } else { '' }
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name]) }
    try { Remove-Item -LiteralPath $data -Recurse } catch { Write-Host "Could not remove the test folder $data" }
}
$seconds = "{0:n1} s" -f $clock.Elapsed.TotalSeconds
if ($failed) { Write-Host "Wasabi tests FAILED ($($failed -join ', ')) in $seconds$unchecked"; exit 1 }
Write-Host "Wasabi tests passed in $seconds$unchecked"
} finally {
    $lock.ReleaseMutex()
    $lock.Dispose()
}
