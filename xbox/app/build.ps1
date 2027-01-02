# Build the launcher into xbox\out\Longshot.msix (and the certificate beside it), ready for Device Portal.
#     powershell -ExecutionPolicy Bypass -File xbox\app\build.ps1 [-Version 1.2.3.0] [-Mesa <folder>] [-Mingw <folder>]
#                                                               [-Renderer <longshot_vk.dll>] [-RendererD3D12 <longshot_d3d12.dll>]
#                                                               [-Dxil <dxil.dll>] [-NoTools] [-Builder <longshot-builder.exe>]
#
# The package holds what is the same for every player and holds nothing of the game: the launcher, the TLS slot, Mesa's
# Dozen (vulkan_dzn.dll, dxil.dll: mesa-dist-win's x64 folder), llvm-mingw's C++ runtime (the game module's and the
# renderer's), the renderers built for the Xbox (the Vulkan back end over Dozen, LONGSHOT_XBOX=1 RX_VK_ONLY=1; and the
# native Direct3D 12 back end, gpu/d3d12/build.py), when given, and -- always, unless -NoTools -- the tools the app's
# Build row runs on the console: a standalone CPython, llvm-mingw, the host/ and third_party/ sources, and the patched
# a64 lift (xbox-lift-fix/), plus the Rust builder (tools/longshot-builder.exe) when -Builder gives one. The native back
# end also needs Mesa's spirv_to_dxil.dll (third_party/mesa-spirv-to-dxil/bin, in the repository) and Windows' DXIL
# signer dxil.dll beside it: without the first it draws nothing, without the second it cannot make its shader-model 6
# pipelines. The launcher's Renderer row picks which renderer the game uses, and its default follows what the package
# carries.
param(
    [string]$Version = '1.0.0.0',
    [string]$Mesa = $(if ($env:LONGSHOT_MESA) { $env:LONGSHOT_MESA } else { 'D:\longshot-tools\mesa-eval\x\x64' }),
    [string]$Mingw = $(if ($env:LONGSHOT_MINGW) { $env:LONGSHOT_MINGW } else { 'D:\longshot-tools\llvm-mingw-20261104-ucrt-x86_64' }),
    # (the FFmpeg prefix: host/nn_video.c includes <libavcodec/avcodec.h>, and build-compile takes it from
    # LONGSHOT_FFMPEG — its include/ and lib/ go in the package as tools/ffmpeg)
    [string]$Ffmpeg = $(if ($env:LONGSHOT_FFMPEG) { $env:LONGSHOT_FFMPEG } else { 'D:\longshot-tools\ffmpeg' }),
    # (the Vulkan, SPIR-V and VMA headers: tools/headers in the package, named to the builder's LONGSHOT_OWN_TOOLS
    # build so the compile reads the package's copy (whose files execute) instead of the builder's pack cache)
    [string]$Headers = $(if ($env:LONGSHOT_HEADERS) { $env:LONGSHOT_HEADERS } else { 'D:\longshot-tools\headers' }),
    [string]$Renderer = '',
    [string]$RendererD3D12 = '',
    [string]$Dxil = '',
    [switch]$NoTools,        # (a launcher-only or developers' package: no on-console build tools)
    [switch]$IncludeTools,   # (older scripts passed this to ask for the tools: they are bundled unless -NoTools)
    [string]$Builder = '',   # (a Windows longshot-builder.exe, copied into the package as tools/longshot-builder.exe)
    [string]$PythonVenv = 'D:\longshot-tools\venv',
    [string]$PythonHome = 'C:\Program Files\Python314'
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '..\common.ps1')
Enter-VsEnv

$obj = Join-Path $XboxOut 'app-obj'
$pkg = Join-Path $XboxOut 'app-pkg'
Remove-Item -Recurse -Force $pkg -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $obj, $pkg | Out-Null

$sdkInc = Join-Path (Split-Path (Split-Path (Get-SdkBin))) '..\Include' | Resolve-Path
$ver = Split-Path (Split-Path (Get-SdkBin)) -Leaf
$cppwinrt = Join-Path $sdkInc "$ver\cppwinrt"
$src = 'launcher.cpp', 'platform.cpp', 'present.cpp', 'modules.cpp', 'dcomp_shim.cpp', 'profiles.cpp', 'game_files.cpp',
    'settings.cpp', 'recorder.cpp' |
    ForEach-Object { Join-Path $PSScriptRoot $_ }
$src += Join-Path $PSScriptRoot '..\loader\pe_loader.c'

# (/STACK: what a thread gets that names no size, the graphics driver's own and the renderer's workers, which translate shaders and call
# the driver's compiler. 8 MB as the PC's executable has (builder/crates/build-compile): it was Windows' 1 MB. Only reserved)
cl /nologo /MP /std:c++20 /EHsc /O2 /MT /W3 /permissive- /utf-8 /DUNICODE /D_UNICODE /I $cppwinrt /Fo"$obj\\" $src `
    /link /SUBSYSTEM:WINDOWS /APPCONTAINER /STACK:8388608 /OUT:"$pkg\Longshot.exe" `
    WindowsApp.lib d3d11.lib dxgi.lib d2d1.lib dwrite.lib windowscodecs.lib xaudio2.lib mfuuid.lib
if ($LASTEXITCODE) { throw "Longshot.exe did not build ($LASTEXITCODE)" }

# (a real TLS index from Windows for the modules loaded by hand that have thread-locals: Dozen's, xbox/loader)
cl /nologo /O2 /MT /W4 /Fo"$obj\\" (Join-Path $PSScriptRoot 'tls_slot.c') /LD /link /APPCONTAINER /OUT:"$pkg\longshot_tls.dll" /IMPLIB:"$obj\longshot_tls.lib"
if ($LASTEXITCODE) { throw 'longshot_tls.dll did not build' }

if ($Renderer) {
    foreach ($dll in 'vulkan_dzn.dll', 'dxil.dll') {
        $p = Join-Path $Mesa $dll
        if (-not (Test-Path $p)) { throw "no $dll in $Mesa (mesa-dist-win's x64 folder: pass -Mesa or set LONGSHOT_MESA)" }
        Copy-Item $p $pkg
    }
}
foreach ($dll in 'libc++.dll', 'libunwind.dll') {
    $p = Join-Path $Mingw "x86_64-w64-mingw32\bin\$dll"
    if (-not (Test-Path $p)) { $p = Join-Path $Mingw "bin\$dll" }
    if (-not (Test-Path $p)) { throw "no $dll in $Mingw (pass -Mingw or set LONGSHOT_MINGW)" }
    # (the real file's bytes: llvm-mingw's bin/ can hold a reparse point, which an msix would carry broken)
    [System.IO.File]::WriteAllBytes((Join-Path $pkg $dll), [System.IO.File]::ReadAllBytes($p))
    if (-not (Test-Path (Join-Path $pkg $dll))) { throw "$dll did not reach the package" }
}
if ($Renderer) {
    if (-not (Test-Path $Renderer)) { throw "no renderer at $Renderer" }
    Copy-Item $Renderer (Join-Path $pkg 'longshot_vk.dll')
}
if ($RendererD3D12) {
    if (-not (Test-Path $RendererD3D12)) { throw "no D3D12 renderer at $RendererD3D12" }
    Copy-Item $RendererD3D12 (Join-Path $pkg 'longshot_d3d12.dll')
    # (the Direct3D 12 back end loads Mesa's spirv_to_dxil.dll from beside itself: in the repository, its bytes pinned by
    # third_party/mesa-spirv-to-dxil/PROVENANCE.md. It is carried with Mesa's licence beside it)
    $spirv = Join-Path $RepoRoot 'third_party\mesa-spirv-to-dxil\bin\spirv_to_dxil.dll'
    if (-not (Test-Path $spirv)) { throw "no Mesa spirv_to_dxil.dll at $spirv (the Direct3D 12 back end draws nothing without it)" }
    Copy-Item $spirv $pkg
    Copy-Item (Join-Path $RepoRoot 'third_party\mesa-spirv-to-dxil\LICENSE') (Join-Path $pkg 'spirv_to_dxil-LICENSE.txt')
    # (Windows' DXIL signer, which the D3D12 runtime loads to sign Mesa's DXIL: the Windows SDK's Redist ships it, and on
    # a console it has nowhere else to come from, so it goes beside the renderer)
    $signer = if ($Dxil) { $Dxil } else { Join-Path (Split-Path (Split-Path (Split-Path (Get-SdkBin)))) 'Redist\D3D\x64\dxil.dll' }
    if (-not (Test-Path $signer)) { throw "no dxil.dll at $signer (pass -Dxil, or install the Windows SDK's Redist\D3D\x64)" }
    Copy-Item $signer $pkg
    # (the pipelines players shared, for Precompile: docs/d3d12.md section 3.9)
    $python = if ($PythonHome) { Join-Path $PythonHome 'python.exe' } else { 'python' }
    & $python -I (Join-Path $RepoRoot 'scripts\d3d12_pipelines.py') merge --out (Join-Path $pkg 'longshot_d3d12_pipelines.txt')
    if ($LASTEXITCODE) { throw "the shared pipelines did not merge ($LASTEXITCODE)" }
}
if (-not $Renderer -and -not $RendererD3D12) {
    Write-Warning 'no -Renderer or -RendererD3D12: this is a launcher-only package; it cannot render the game'
}

# (nothing is fetched on the console, so a tool that is missing here stops the package, test/package.ps1 checks each)
# (the on-console build tools go in every package unless -NoTools: the app's Build row runs them from the package, so a
# player needs no second copy on their USB drive, and a release without them cannot build the game module at all)
if ($NoTools) {
    Write-Warning 'no -NoTools: the package carries no build tools: its Build row can only measure this console'
} else {
    Write-Host 'Bundling the on-console build tools (Python, llvm-mingw, host/ and third_party/ sources)...'
    $tools = Join-Path $pkg 'tools'
    New-Item -ItemType Directory -Force $tools | Out-Null

    # 1. Standalone Python
    $py = Join-Path $tools 'python'
    if (-not (Test-Path (Join-Path $PythonHome 'python.exe'))) {
        throw "no python.exe in $PythonHome (pass -PythonHome, or -NoTools for a package without the build tools)"
    }
    New-Item -ItemType Directory -Force $py | Out-Null
    Copy-Item (Join-Path $PythonHome 'python.exe') $py
    Copy-Item (Join-Path $PythonHome 'python3*.dll') $py
    foreach ($dll in Get-ChildItem (Join-Path $PythonHome 'vcruntime140*.dll')) { Copy-Item $dll.FullName $py }
    foreach ($directory in 'DLLs', 'Lib') {
        $source = Join-Path $PythonHome $directory
        if (-not (Test-Path $source)) { throw "no $directory in $PythonHome (pass -PythonHome, or -NoTools)" }
        $destination = Join-Path $py $directory
        New-Item -ItemType Directory -Force $destination | Out-Null
        Copy-Item -Recurse -Force (Join-Path $source '*') $destination
    }
    if (Test-Path (Join-Path $PythonVenv 'Lib\site-packages')) {
        $site = Join-Path $py 'Lib\site-packages'
        New-Item -ItemType Directory -Force $site | Out-Null
        Copy-Item -Recurse -Force (Join-Path $PythonVenv 'Lib\site-packages\*') $site
    }
    # Ensure `import zstandard` works on console Python 3.14+ even when no venv with zstandard is present.
    $siteOut = Join-Path $py 'Lib\site-packages'
    $zstdShim = Join-Path $RepoRoot 'scripts\romfs-optimise\zstandard.py'
    if ((Test-Path $zstdShim) -and -not (Test-Path (Join-Path $siteOut 'zstandard'))) {
        New-Item -ItemType Directory -Force $siteOut | Out-Null
        Copy-Item $zstdShim (Join-Path $siteOut 'zstandard.py') -Force
        Write-Host 'bundled stdlib zstandard.py shim (compression.zstd) into tools/python/Lib/site-packages'
    }
    # The UI/RBake BNTX downscaler needs numpy. The app runs its bundled Python with -I (isolated), so a
    # package only in the build user's site-packages would be invisible on the console.
    if (-not (Test-Path (Join-Path $siteOut 'numpy'))) {
        $numpySource = $null
        foreach ($pythonRoot in @($PythonVenv, $PythonHome)) {
            $probe = Join-Path $pythonRoot 'python.exe'
            if (-not (Test-Path $probe)) { $probe = Join-Path $pythonRoot 'Scripts\python.exe' }
            if (-not (Test-Path $probe)) { continue }
            $userSite = (& $probe -c "import site; print(site.getusersitepackages())" 2>$null | Select-Object -First 1)
            if ($userSite -and (Test-Path (Join-Path $userSite 'numpy'))) { $numpySource = $userSite; break }
        }
        if ($numpySource) {
            New-Item -ItemType Directory -Force $siteOut | Out-Null
            foreach ($item in Get-ChildItem $numpySource -Filter 'numpy*') {
                Copy-Item -Recurse -Force $item.FullName $siteOut
            }
            Write-Host "bundled numpy from $numpySource into tools/python/Lib/site-packages"
        } else {
            throw 'numpy is not installed for the build Python (pip install numpy): the console cannot fetch it (or pass -NoTools)'
        }
    }
    # (the same downscaler's decoder: with it the interface's pictures are averaged, without it cut to squares. A small module that
    # needs nothing but python3.dll and the C runtime above)
    if (-not (Test-Path (Join-Path $siteOut 'texture2ddecoder'))) {
        throw 'texture2ddecoder is not installed for the build Python (pip install texture2ddecoder==1.0.6): the console cannot fetch it (or pass -NoTools)'
    }
    # The console's AppContainer refuses numpy's delvewheel os.add_dll_directory call on the packaged numpy.libs
    # path (WinError 87 in the tester logs). Put the .libs DLLs beside python.exe (the loader's application
    # directory, searched for every extension module's imports) and drop the delvewheel call from numpy/__init__.py.
    $numpyDir = Join-Path $siteOut 'numpy'
    $numpyLibs = Join-Path $siteOut 'numpy.libs'
    if ((Test-Path $numpyDir) -and (Test-Path $numpyLibs)) {
        foreach ($dll in Get-ChildItem $numpyLibs -Filter '*.dll' -File -ErrorAction SilentlyContinue) {
            Copy-Item $dll.FullName (Join-Path $py $dll.Name) -Force
        }
        $numpyInit = Join-Path $numpyDir '__init__.py'
        if (Test-Path $numpyInit) {
            $text = [System.IO.File]::ReadAllText($numpyInit)
            $pattern = '(?s)# start delvewheel patch.*?# end delvewheel patch'
            if ($text -match $pattern) {
                $replacement = "# start delvewheel patch`r`n# (the package's numpy.libs DLLs are beside python.exe: no directory call)`r`n# end delvewheel patch"
                $text = [regex]::Replace($text, $pattern, $replacement)
                [System.IO.File]::WriteAllText($numpyInit, $text, (New-Object System.Text.UTF8Encoding($false)))
                Write-Host 'patched numpy: .libs DLLs beside python.exe, no delvewheel directory call'
            }
        }
    }

    # 2. llvm-mingw
    $m = Join-Path $tools 'llvm-mingw'
    New-Item -ItemType Directory -Force $m | Out-Null
    foreach ($sub in 'bin', 'include', 'lib', 'x86_64-w64-mingw32') {
        $p = Join-Path $Mingw $sub
        if (Test-Path $p) { Copy-Item -Recurse $p (Join-Path $m $sub) }
    }
    # (a toolchain unpacked from an .msix with a zip tool has %2B for every '+' in its names, and makeappx encodes the '%'
    # again: the console then has no c++/v1 headers and no libc++.dll.a. The real names, deepest first)
    $encoded = @(Get-ChildItem $m -Recurse -Force | Where-Object { $_.Name -match '%2B' } |
        Sort-Object { $_.FullName.Length } -Descending)
    foreach ($item in $encoded) {
        $name = $item.Name -replace '%2B', '+'
        if (Test-Path -LiteralPath (Join-Path (Split-Path $item.FullName) $name)) {
            Remove-Item -LiteralPath $item.FullName -Recurse -Force
        } else {
            Rename-Item -LiteralPath $item.FullName -NewName $name
        }
    }
    if ($encoded.Count) { Write-Host "llvm-mingw: $($encoded.Count) names had %2B for '+', put right" }
    if (-not (Test-Path (Join-Path $m 'bin\clang++.exe'))) { throw "no clang++.exe in $Mingw (pass -Mingw, or -NoTools)" }

    # 3. The sources the build compiles and the lift's patch
    foreach ($dir in 'host', 'third_party') {
        $p = Join-Path $RepoRoot $dir
        if (-not (Test-Path $p)) { throw "no $dir in the checkout (the build compiles it: pass -NoTools to leave it out)" }
        Copy-Item -Recurse $p (Join-Path $tools $dir)
    }
    # (the FFmpeg prefix: host/nn_video.c includes <libavcodec/avcodec.h>, and build-compile reads it from
    # LONGSHOT_FFMPEG — a package's tools/ffmpeg is found the same way)
    if ($Ffmpeg -and (Test-Path $Ffmpeg)) {
        Copy-Item -Recurse $Ffmpeg (Join-Path $tools 'ffmpeg')
        Write-Host 'bundled the FFmpeg headers and libraries (tools/ffmpeg)'
    } else {
        throw "no FFmpeg at '$Ffmpeg': the console build needs it for host/nn_video.c (pass -Ffmpeg, set LONGSHOT_FFMPEG, or -NoTools)"
    }
    if ($Headers -and (Test-Path $Headers)) {
        Copy-Item -Recurse $Headers (Join-Path $tools 'headers')
        Write-Host 'bundled the Vulkan/SPIR-V/VMA headers (tools/headers)'
    } else {
        throw "no headers at '$Headers': the console build needs the Vulkan, SPIR-V and VMA headers (pass -Headers, set LONGSHOT_HEADERS, or -NoTools)"
    }
    # (the ROMFS optimiser's scripts, run by the Optimise ROMFS row with the bundled Python, which has zstandard)
    $romfs_opt = Join-Path $RepoRoot 'scripts\romfs-optimise'
    if (Test-Path $romfs_opt) { Copy-Item -Recurse $romfs_opt (Join-Path $tools 'romfs-optimise') }
    $model_opt = Join-Path $RepoRoot 'scripts\model-optimise'
    if (Test-Path $model_opt) { Copy-Item -Recurse $model_opt (Join-Path $tools 'model-optimise') }
    $lift = Join-Path $tools 'third_party\a64-kit\lift\a64_lift.py'
    $lift_fix = Join-Path $RepoRoot 'xbox-lift-fix\a64_lift.py'
    if ((Test-Path $lift) -and (Test-Path $lift_fix)) {
        Copy-Item $lift_fix $lift -Force
        Write-Host 'applied xbox-lift-fix/a64_lift.py over the package''s a64 lift'
    }
    # 4. The Rust builder, when one is given (the Build row runs it; without it the Build row can only measure)
    if ($Builder) {
        if (-not (Test-Path $Builder)) { throw "no builder at $Builder" }
        $dstBuilder = Join-Path $tools 'longshot-builder.exe'
        Copy-Item $Builder $dstBuilder
        # (the builder is linked self-contained: it must not import libc++.dll or libunwind.dll, which no console has.
        # longshot_builder.py check reads the program's own headers even with the pack appended, so a dynamic builder
        # fails here — not on a console as 0xC0000135)
    python -I (Join-Path $RepoRoot 'scripts\longshot_builder.py') check $dstBuilder --xbox-console
    if ($LASTEXITCODE) { throw "the builder is not a headless console builder (it imports a desktop-only UI or C++ runtime DLL a console lacks)" }
    Write-Host 'bundled longshot-builder.exe (headless console builder: no desktop UI or C++ runtime DLL imports)'
    } else {
        throw 'no -Builder given: without longshot-builder.exe the console cannot build the game (or pass -NoTools)'
    }
    Write-Host 'Tool bundling completed.'
}

if ($Version -notmatch '^\d+\.\d+\.\d+\.\d+$') { throw "a package version is four numbers (1.2.3.0), not '$Version'" }
(Get-Content (Join-Path $PSScriptRoot 'AppxManifest.xml') -Raw) -replace 'Version="1\.0\.0\.0"', "Version=`"$Version`"" |
    Set-Content -Encoding utf8 (Join-Path $pkg 'AppxManifest.xml')
python -I (Join-Path $XboxRoot 'make_assets.py') $pkg
if ($LASTEXITCODE) { throw 'make_assets.py failed' }

$msix = Join-Path $XboxOut 'Longshot.msix'
New-SignedPackage $pkg $msix
Write-Host "built $msix"
