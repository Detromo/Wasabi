# Builds native\Wasabi.exe. Needs LLVM-MinGW: winget install MartinStorsjo.LLVM-MinGW.UCRT --scope user
# -Out <folder> puts the objects and Wasabi.exe there instead, leaving native\Wasabi.exe alone. Relative to where you are.
# Warnings in our C++ (src\*.cpp) fail the build; miniaudio.c and third_party do not.
param([switch]$Debug, [string]$Out)
$ErrorActionPreference = 'Stop'
if ($PSBoundParameters.ContainsKey('Out') -and [string]::IsNullOrWhiteSpace($Out)) { throw '-Out needs a folder name. Leave -Out off to build native\Wasabi.exe.' }
$gcc = Get-Command x86_64-w64-mingw32-clang++ -ErrorAction SilentlyContinue
if ($gcc) { $bin = Split-Path $gcc.Source } else {
    $found = Get-ChildItem "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\MartinStorsjo.LLVM-MinGW*" -Recurse -Filter clang++.exe | Select-Object -First 1
    if (-not $found) { throw 'LLVM-MinGW was not found. Run: winget install MartinStorsjo.LLVM-MinGW.UCRT --scope user' }
    $bin = $found.DirectoryName
}
$src, $objDir, $exe = "$PSScriptRoot\src", "$PSScriptRoot\build", "$PSScriptRoot\Wasabi.exe"
if ($Out) {
    $objDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
    $exe = Join-Path $objDir 'Wasabi.exe'
}
New-Item -ItemType Directory -Force $objDir | Out-Null
$flags = @('-Wall', '-Wextra', '-DUNICODE', '-D_UNICODE', '-isystem', "$PSScriptRoot\third_party") + $(if ($Debug) { '-O0', '-g' } else { '-Os', '-flto' })
$objects = @()
foreach ($file in Get-ChildItem $src -Include *.c, *.cpp, *.rc -Recurse) {
    $object = "$objDir\$($file.Name).o"; $objects += $object
    $newest = Get-ChildItem $src, "$PSScriptRoot\third_party" -File | Where-Object { $_.Extension -in '.h', '.manifest' -or ($_.Extension -eq '.c' -and $_.Directory.Name -eq 'third_party') -or $_.FullName -eq $file.FullName }
    $newest = (@($newest) + (Get-Item -LiteralPath $PSCommandPath) | Measure-Object LastWriteTime -Maximum).Maximum
    if ((Test-Path -LiteralPath $object) -and (Get-Item -LiteralPath $object).LastWriteTime -gt $newest -and -not $Debug) { continue }
    switch ($file.Extension) {
        '.rc' { & "$bin\llvm-windres.exe" -I $src $file.FullName -o $object }
        '.c' { & "$bin\clang.exe" -w @flags -c $file.FullName -o $object }
        default { & "$bin\clang++.exe" -std=c++20 -fno-rtti -Werror @flags -c $file.FullName -o $object }
    }
    if ($LASTEXITCODE -ne 0) { throw "Could not compile $($file.Name)" }
}
$strip = if ($Debug) { @() } else { '-flto', '-Os', '-s' }
& "$bin\clang++.exe" @objects @strip -static -municode -mwindows '-Wl,--gc-sections' -o $exe -lgdiplus -lgdi32 -lmsimg32 -luser32 -lole32 -loleaut32 -lshell32 -lshlwapi -ldwmapi -lcomdlg32 -ladvapi32 -luuid -lpropsys -lcomctl32
if ($LASTEXITCODE -ne 0) { throw "Could not link $exe. Is that Wasabi still running?" }
"Built $exe ($([math]::Round((Get-Item -LiteralPath $exe).Length / 1KB)) KB)"
