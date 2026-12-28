# Builds native\Wasabi.exe. Needs LLVM-MinGW: winget install MartinStorsjo.LLVM-MinGW.UCRT --scope user
# -Out <folder> puts the objects and Wasabi.exe there instead, leaving native\Wasabi.exe alone. Relative to where you are;
# the native folder itself, and any folder with a build.ps1, is refused. -Debug keeps its objects apart, in a debug folder beside the others.
# -Jobs <n> compiles at most that many files at once (default: the processor count less one).
# -Skip a.cpp,b.cpp leaves those files of src out.
# Warnings in our C++ (src\*.cpp) fail the build; miniaudio.c and third_party do not.
param([switch]$Debug, [string]$Out, [int]$Jobs, [string[]]$Skip)
$ErrorActionPreference = 'Stop'
if ($PSBoundParameters.ContainsKey('Out') -and [string]::IsNullOrWhiteSpace($Out)) { throw '-Out needs a folder name. Leave -Out off to build native\Wasabi.exe.' }
if ($Out) {   # before anything is compiled or written
    $folder = [IO.Path]::GetFullPath($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out))
    # The build.ps1 test catches what comparing names does not: another checkout, a link, a subst drive, a network name
    if ($folder.TrimEnd('\') -eq $PSScriptRoot.TrimEnd('\') -or [IO.File]::Exists([IO.Path]::Combine($folder, 'build.ps1'))) {   # -eq ignores case
        throw "-Out $Out is a folder of an everyday Wasabi.exe (it holds a build.ps1), which it would replace. Give another folder."
    }
}
. "$PSScriptRoot\opus.ps1" -Jobs $Jobs   # Get-Jobs, Get-Key and Invoke-Pool
$Jobs = Get-Jobs $Jobs
$gcc = Get-Command x86_64-w64-mingw32-clang++ -ErrorAction SilentlyContinue
if ($gcc) { $bin = Split-Path $gcc.Source } else {
    $found = Get-ChildItem "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\MartinStorsjo.LLVM-MinGW*" -Recurse -Filter clang++.exe -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $found) { throw 'LLVM-MinGW was not found. Run: winget install MartinStorsjo.LLVM-MinGW.UCRT --scope user, then open a new PowerShell window and run this again' }
    $bin = $found.DirectoryName
}
$src, $objDir, $exe = "$PSScriptRoot\src", "$PSScriptRoot\build", "$PSScriptRoot\Wasabi.exe"
if ($Out) { $objDir, $exe = $folder, (Join-Path $folder 'Wasabi.exe') }
if ($Debug) { $objDir = Join-Path $objDir 'debug' }
New-Item -ItemType Directory -Force $objDir | Out-Null
$sources = @(Get-ChildItem $src -Include *.c, *.cpp, *.rc -Recurse)
$left = @($Skip | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })  # -File passes a,b as one text
$unknown = @($left | Where-Object { $_ -notin @($sources | ForEach-Object { $_.Name }) })
if ($unknown) { throw "-Skip names no file in src: $($unknown -join ', ')" }
$sources = @($sources | Where-Object { $_.Name -notin $left })

& "$PSScriptRoot\opus.ps1" -Bin $bin -Jobs $Jobs
$flags = @('-Wall', '-Wextra', '-DUNICODE', '-D_UNICODE', '-isystem', "$PSScriptRoot\third_party",
    '-isystem', "$PSScriptRoot\third_party\opus\include") + $(if ($Debug) { '-O0', '-g' } else { '-Os', '-flto' })
# What every object depends on, beside its own source. libopus.a is not here: it only goes into the link, done each time.
$common = @(Get-ChildItem $src, "$PSScriptRoot\third_party" -File | Where-Object { $_.Extension -in '.h', '.manifest' }) +
    @(Get-ChildItem "$PSScriptRoot\third_party\opus\include" -File) + @(Get-ChildItem "$PSScriptRoot\third_party" -Filter *.c) +
    @(Get-Item -LiteralPath $PSCommandPath, "$bin\clang++.exe", "$bin\clang.exe", "$bin\llvm-windres.exe")
$hashes = @{}
$objects = @()
$tasks = @()
foreach ($file in $sources) {
    $object = "$objDir\$($file.Name).o"; $objects += $object
    $stamp = "$object.key"
    $embedded = if ($file.Extension -eq '.rc') { Get-Item -LiteralPath "$PSScriptRoot\..\recorder.ico" }   # app.rc takes it in
    $key = Get-Key ($common + $file + $embedded | Where-Object { $_ }) $hashes
    if ((Test-Path -LiteralPath $object) -and (Test-Path -LiteralPath $stamp) -and [IO.File]::ReadAllText($stamp) -eq $key) { continue }
    foreach ($old in $object, $stamp) { if (Test-Path -LiteralPath $old) { Remove-Item -LiteralPath $old } }
    $part = "$object.part.o"   # takes the object's name only once the compiler has succeeded
    $task = @{ name = $file.Name; object = $object; part = $part; stamp = $stamp; key = $key }
    switch ($file.Extension) {
        '.rc' { $task.exe, $task.arguments = "$bin\llvm-windres.exe", @('-I', $src, $file.FullName, '-o', $part) }
        '.c' { $task.exe, $task.arguments = "$bin\clang.exe", (@('-w') + $flags + @('-c', $file.FullName, '-o', $part)) }
        default { $task.exe, $task.arguments = "$bin\clang++.exe", (@('-std=c++20', '-fno-rtti', '-Werror') + $flags + @('-c', $file.FullName, '-o', $part)) }
    }
    $tasks += $task
}
Invoke-Pool $tasks $Jobs {
    param($t)
    if ($t.output) { Write-Host "----- $($t.name) -----`n$($t.output)" }
    if ($t.ok) {
        Move-Item -LiteralPath $t.part -Destination $t.object -Force
        [IO.File]::WriteAllText($t.stamp, $t.key)
    }
    elseif (Test-Path -LiteralPath $t.part) { Remove-Item -LiteralPath $t.part }
} -StopOnFailure
$broken = @($tasks | Where-Object { $_.ContainsKey('ok') -and -not $_.ok } | ForEach-Object { $_.name })
if ($broken) { throw "Could not compile $($broken -join ', ')" }

$strip = if ($Debug) { @() } else { '-flto', '-Os', '-s' }
& "$bin\clang++.exe" @objects "$PSScriptRoot\build\opus\libopus.a" @strip -static -municode -mwindows '-Wl,--gc-sections' -o $exe -lgdiplus -lgdi32 -lmsimg32 -luser32 -lole32 -loleaut32 -loleacc -lshell32 -lshlwapi -ldwmapi -lcomdlg32 -ladvapi32 -luuid -lpropsys -lcomctl32
if ($LASTEXITCODE -ne 0) { throw "Could not link $exe. Is that Wasabi still running?" }
"Built $exe ($([math]::Round((Get-Item -LiteralPath $exe).Length / 1KB)) KB)"
