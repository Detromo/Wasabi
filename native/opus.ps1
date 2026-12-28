# Builds native\build\opus\libopus.a, the Opus decoder, from third_party\opus. build.ps1 and tests\run.ps1 call it.
#   opus.ps1 -Bin <compiler folder> [-Jobs <n>]
# Built again only when an input changes. Without -Bin it only defines the helpers below, which the other scripts
# load with:  . opus.ps1 -Jobs $Jobs
param([string]$Bin, [int]$Jobs)
$ErrorActionPreference = 'Stop'

# How many compilers or test programs at once: what was asked for, else the processor count less one
function Get-Jobs([int]$asked) {
    if ($asked -gt 0) { $asked } else { [Math]::Max(1, [Environment]::ProcessorCount - 1) }
}

# Changes when any input changes, whatever its date says. $known keeps hashes, so that a file is read once.
function Get-Key($files, [hashtable]$known = @{}) {
    ($files | ForEach-Object {
        if (-not $known[$_.FullName]) { $known[$_.FullName] = (Get-FileHash -LiteralPath $_.FullName).Hash }
        "$($_.FullName) $($known[$_.FullName])"
    }) -join "`n"
}

# Runs programs side by side, at most $jobs at once, and hands each to $ended when it is over.
# A task: name, exe, arguments; optional limit (seconds) and env (variables for this program alone).
# Sets on it: ok, output (all it printed), seconds. -StopOnFailure: after a failure the running ones end, no more start.
function Invoke-Pool($tasks, [int]$jobs, [scriptblock]$ended, [switch]$StopOnFailure) {
    $utf8 = New-Object Text.UTF8Encoding($false)
    $waiting = New-Object Collections.Queue
    foreach ($task in $tasks) { $waiting.Enqueue($task) }
    $running = New-Object Collections.ArrayList
    $stop = $false
    try {
        while ($running.Count -or ($waiting.Count -and -not $stop)) {
            while ($running.Count -lt $jobs -and $waiting.Count -and -not $stop) {
                $task = $waiting.Dequeue()
                try {
                    $info = New-Object Diagnostics.ProcessStartInfo $task.exe
                    $info.Arguments = ($task.arguments | ForEach-Object { "`"$_`"" }) -join ' '   # quoted, for paths with spaces
                    $info.UseShellExecute = $false
                    $info.RedirectStandardOutput = $info.RedirectStandardError = $true
                    $info.StandardOutputEncoding = $info.StandardErrorEncoding = $utf8
                    if ($task.env) { foreach ($name in $task.env.Keys) { $info.EnvironmentVariables[$name] = $task.env[$name] } }
                    $task.clock = [Diagnostics.Stopwatch]::StartNew()
                    $task.process = [Diagnostics.Process]::Start($info)
                    $task.out = $task.process.StandardOutput.ReadToEndAsync()   # read while it runs, so it never blocks
                    $task.err = $task.process.StandardError.ReadToEndAsync()
                    [void]$running.Add($task)
                } catch {
                    $task.ok, $task.seconds, $task.output = $false, 0, "Could not start: $($_.Exception.Message)"
                    if ($StopOnFailure) { $stop = $true }
                    & $ended $task
                }
            }
            Start-Sleep -Milliseconds 20
            foreach ($task in @($running)) {
                $late = $false
                if (-not $task.process.HasExited) {
                    if (-not $task.limit -or $task.clock.Elapsed.TotalSeconds -lt $task.limit) { continue }
                    try { $task.process.Kill(); $late = $true } catch { }   # it can have ended on its own just now
                    $task.process.WaitForExit()
                }
                $task.seconds = $task.clock.Elapsed.TotalSeconds
                $text = ''
                foreach ($read in $task.out, $task.err) { if ($read.Wait(5000)) { $text += $read.Result } }
                $task.ok = -not $late -and $task.process.ExitCode -eq 0
                if ($late) { $text += "FAIL $($task.name): still running after $($task.limit) s, so it was stopped" }
                elseif (-not $task.ok) { $text += "FAIL $($task.name): exit code $($task.process.ExitCode)" }
                $task.output = $text.TrimEnd()
                $running.Remove($task)
                if (-not $task.ok -and $StopOnFailure) { $stop = $true }
                & $ended $task
            }
        }
    } finally {
        # After Ctrl+C or an error. Kill() throws for a program that has just ended, which must not stop the others' turn.
        foreach ($task in $running) { if (-not $task.process.HasExited) { try { $task.process.Kill() } catch { } } }
    }
}

if (-not $Bin) { return }

$Jobs = Get-Jobs $Jobs
$opus, $out = "$PSScriptRoot\third_party\opus", "$PSScriptRoot\build\opus"
$library, $stamp = "$out\libopus.a", "$out\libopus.key"

# build.ps1 and run.ps1 can come here at the same moment, so one builds and the other waits for it
$md5 = [Security.Cryptography.MD5]::Create()
$id = [BitConverter]::ToString($md5.ComputeHash([Text.Encoding]::UTF8.GetBytes($out.ToLowerInvariant()))) -replace '-'
$md5.Dispose()
$lock = New-Object Threading.Mutex $false, "Global\WasabiOpus-$id"
try {
    if (-not $lock.WaitOne(0)) {
        Write-Host 'Waiting for another build of libopus'
        if (-not $lock.WaitOne(180000)) { throw 'Another build of libopus is still going after 180 s.' }
    }
} catch [Threading.AbandonedMutexException] { }   # ours now; a build that was stopped left no key
try {
    $inputs = @(Get-ChildItem -LiteralPath $opus -File -Recurse | Sort-Object FullName) +
        @((Get-Item -LiteralPath $PSCommandPath), (Get-Item -LiteralPath "$Bin\clang.exe"))
    $key = Get-Key $inputs
    if ((Test-Path -LiteralPath $library) -and (Test-Path -LiteralPath $stamp) -and [IO.File]::ReadAllText($stamp) -eq $key) { return }

    New-Item -ItemType Directory -Force "$out\obj" | Out-Null
    foreach ($old in @($stamp) + @((Get-ChildItem -LiteralPath "$out\obj" -File).FullName)) {
        if ($old -and (Test-Path -LiteralPath $old)) { Remove-Item -LiteralPath $old }
    }
    # The float decoder, with the SSE and SSE2 code that every 64-bit processor can run. No LTO. ENABLE_HARDENING is on
    # by default upstream: without it the decoder's checks of its own state (celt_assert) do nothing.
    $flags = @('-w', '-Os', '-ffunction-sections', '-fdata-sections',
        '-DOPUS_BUILD', '-DVAR_ARRAYS', '-DHAVE_LRINT', '-DHAVE_LRINTF', '-DHAVE_STDINT_H', '-DPACKAGE_VERSION=\"1.6.1\"', '-DENABLE_HARDENING', '-D_FORTIFY_SOURCE=2',
        '-DOPUS_X86_MAY_HAVE_SSE', '-DOPUS_X86_PRESUME_SSE', '-DOPUS_X86_MAY_HAVE_SSE2', '-DOPUS_X86_PRESUME_SSE2') +
        @('include', 'celt', 'silk', 'silk\float', 'src' | ForEach-Object { "-I$opus\$_" })
    $tasks = @(Get-ChildItem -LiteralPath $opus -Filter *.c -Recurse | Sort-Object FullName | ForEach-Object {
        $object = "$out\obj\$($_.BaseName).o"
        @{ name = $_.Name; object = $object; exe = "$Bin\clang.exe"; arguments = $flags + @('-c', $_.FullName, '-o', $object) }
    })
    Invoke-Pool $tasks $Jobs { param($t) if (-not $t.ok) { Write-Host "----- $($t.name) -----`n$($t.output)" } } -StopOnFailure
    $broken = @($tasks | Where-Object { $_.ContainsKey('ok') -and -not $_.ok } | ForEach-Object { $_.name })
    if ($broken) { throw "Could not compile: $($broken -join ', ')" }

    $new = "$library.new"
    if (Test-Path -LiteralPath $new) { Remove-Item -LiteralPath $new }
    & "$Bin\llvm-ar.exe" rcs $new @($tasks | ForEach-Object { $_.object })
    if ($LASTEXITCODE -ne 0) { throw 'Could not make libopus.a' }
    Move-Item -LiteralPath $new -Destination $library -Force
    [IO.File]::WriteAllText($stamp, $key)
    "Built libopus.a ($($tasks.Count) files)"
} finally {
    $lock.ReleaseMutex()
    $lock.Dispose()
}
