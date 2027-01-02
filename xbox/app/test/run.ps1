# Build and run the launcher's portable parts' test on a PC (xbox/app/test/test_app.cpp).
#     powershell -ExecutionPolicy Bypass -File xbox\app\test\run.ps1                      (Visual Studio's cl)
#     powershell -ExecutionPolicy Bypass -File xbox\app\test\run.ps1 -Mingw <llvm-mingw>  (clang++)
#
# The test itself is the same either way: the parts of the app that need no console (game_files, profiles, settings,
# modules' renderer choices). The app and its renderer are built with cl, but the CI's local test run uses whichever
# toolchain the PC has, so the launcher's code is checked before the console packages are built.
param(
    [string]$Mingw = $env:LONGSHOT_MINGW
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '..\..\common.ps1')
$here = $PSScriptRoot
$out = Join-Path $XboxOut 'app-test'
New-Item -ItemType Directory -Force $out | Out-Null
$src = (Join-Path $here 'test_app.cpp'), (Join-Path $here '..\profiles.cpp'), (Join-Path $here '..\game_files.cpp'),
    (Join-Path $here '..\settings.cpp')

$vs = $true
try { Enter-VsEnv } catch { $vs = $false }
if ($vs -and -not $Mingw) {
    Write-Host 'building test_app.exe with Visual Studio cl'
    cl /nologo /std:c++20 /EHsc /O2 /W4 /MT /utf-8 /Fo"$out\\" $src /link /OUT:"$out\test_app.exe"
    if ($LASTEXITCODE) { throw 'test_app.exe did not build (cl)' }
} else {
    if (-not $Mingw) { throw 'neither Visual Studio nor llvm-mingw: pass -Mingw <folder> or set LONGSHOT_MINGW' }
    $cxx = Join-Path $Mingw 'bin\clang++.exe'
    if (-not (Test-Path $cxx)) { throw "no clang++.exe in $Mingw" }
    Write-Host "building test_app.exe with $cxx"
    & $cxx -std=c++20 -O2 -Wall -Wextra -Wno-unused-parameter $src -o (Join-Path $out 'test_app.exe')
    if ($LASTEXITCODE) { throw 'test_app.exe did not build (clang++)' }
    # (the C++ runtime beside the exe, as the package carries it beside the game module)
    foreach ($dll in 'libc++.dll', 'libunwind.dll') {
        $p = Join-Path $Mingw "bin\$dll"
        if (Test-Path $p) { Copy-Item $p $out -Force }
    }
}
& (Join-Path $out 'test_app.exe')
if ($LASTEXITCODE) { exit $LASTEXITCODE }

# the recorder (recorder.cpp): a video made by this Windows' own encoders and read back (test_recorder.cpp)
$src = (Join-Path $here 'test_recorder.cpp'), (Join-Path $here '..\recorder.cpp')
if ($vs -and -not $Mingw) {
    cl /nologo /std:c++20 /EHsc /O2 /W3 /MT /permissive- /utf-8 /DUNICODE /D_UNICODE /Fo"$out\\" $src /link /OUT:"$out\test_recorder.exe" `
        mfplat.lib mfreadwrite.lib mfuuid.lib ole32.lib
} else {
    & $cxx -std=c++20 -O2 -Wall -Wextra -D_WIN32_WINNT=0x0A00 -DNTDDI_VERSION=0x0A000008 -static $src -o (Join-Path $out 'test_recorder.exe') -lmfplat -lmfreadwrite -lmfuuid -lole32
}
if ($LASTEXITCODE) { throw 'test_recorder.exe did not build' }
$videos = Join-Path $out 'recorder'
Remove-Item -Recurse -Force $videos -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $videos | Out-Null
& (Join-Path $out 'test_recorder.exe') $videos
exit $LASTEXITCODE
