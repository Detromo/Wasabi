# Builds native\Recorder.exe. Needs LLVM-MinGW: winget install MartinStorsjo.LLVM-MinGW.UCRT --scope user
param([switch]$Debug)
$ErrorActionPreference = 'Stop'
$gcc = Get-Command x86_64-w64-mingw32-clang++ -ErrorAction SilentlyContinue
if ($gcc) { $bin = Split-Path $gcc.Source } else {
    $found = Get-ChildItem "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\MartinStorsjo.LLVM-MinGW*" -Recurse -Filter clang++.exe | Select-Object -First 1
    if (-not $found) { throw 'LLVM-MinGW was not found. Run: winget install MartinStorsjo.LLVM-MinGW.UCRT --scope user' }
    $bin = $found.DirectoryName
}
$src, $out = "$PSScriptRoot\src", "$PSScriptRoot\build"
New-Item -ItemType Directory -Force $out | Out-Null
$flags = @('-Wall', '-Wextra', '-DUNICODE', '-D_UNICODE', "-I$PSScriptRoot\third_party") + $(if ($Debug) { '-O0', '-g' } else { '-Os', '-flto' })
$objects = @()
foreach ($file in Get-ChildItem $src -Include *.c, *.cpp, *.rc -Recurse) {
    $object = "$out\$($file.Name).o"; $objects += $object
    $newest = (Get-ChildItem $src, "$PSScriptRoot\third_party" -File | Where-Object { $_.Extension -in '.h', '.manifest' -or $_.FullName -eq $file.FullName } | Measure-Object LastWriteTime -Maximum).Maximum
    if ((Test-Path $object) -and (Get-Item $object).LastWriteTime -gt $newest -and -not $Debug) { continue }
    switch ($file.Extension) {
        '.rc' { & "$bin\llvm-windres.exe" -I $src $file.FullName -o $object }
        '.c' { & "$bin\clang.exe" -w @flags -c $file.FullName -o $object }
        default { & "$bin\clang++.exe" -std=c++20 -fno-rtti @flags -c $file.FullName -o $object }
    }
    if ($LASTEXITCODE -ne 0) { throw "Could not compile $($file.Name)" }
}
$strip = if ($Debug) { @() } else { '-flto', '-Os', '-s' }
& "$bin\clang++.exe" @objects @strip -static -municode -mwindows '-Wl,--gc-sections' -o "$PSScriptRoot\Recorder.exe" -lgdiplus -lgdi32 -lmsimg32 -luser32 -lole32 -loleaut32 -lshell32 -lshlwapi -ldwmapi -lcomdlg32 -ladvapi32 -luuid -lpropsys -lcomctl32
if ($LASTEXITCODE -ne 0) { throw 'Could not link. Is Recorder still running?' }
"Built $PSScriptRoot\Recorder.exe ($([math]::Round((Get-Item "$PSScriptRoot\Recorder.exe").Length / 1KB)) KB)"
