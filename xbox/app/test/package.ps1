# Check a built package carries what an Xbox needs for the path it was built for. CI runs it after build.ps1, so a package
# that would start with nothing to draw with fails here instead of on a console.
#     powershell -ExecutionPolicy Bypass -File xbox\app\test\package.ps1 -Msix xbox\out\Longshot.msix -D3D12
#     ... -Vulkan   (a package with both renderers: pass both switches)
param(
    [string]$Msix = (Join-Path $PSScriptRoot '..\..\out\Longshot.msix'),
    [switch]$D3D12,
    [switch]$Vulkan,
    [switch]$NoTools,   # (a package built with -NoTools: it has no on-console build tools to check for)
    [string]$Version = ''
)
$ErrorActionPreference = 'Stop'
$RepoRoot = Split-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) -Parent
if (-not (Test-Path $Msix)) { throw "no package at $Msix" }
if (-not $D3D12 -and -not $Vulkan) { throw 'say which renderer the package was built for (-D3D12, -Vulkan, or both)' }
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [System.IO.Compression.ZipFile]::OpenRead((Resolve-Path $Msix))
try {
    $entries = @{}
    # (makeappx writes a '+' in a name as %2B: libc++.dll is libc%2B%2B.dll in the package's file list)
    foreach ($e in $zip.Entries) { $entries[[System.Uri]::UnescapeDataString($e.FullName).ToLower()] = $e.Length }
} finally {
    $zip.Dispose()
}
$required = @('appxmanifest.xml', 'longshot.exe', 'longshot_tls.dll', 'libc++.dll', 'libunwind.dll')
if (-not $NoTools) {
    # (the on-console build the Build row runs: a standalone CPython, llvm-mingw, and the sources it compiles)
    # Everything the builder and the optimisers open or start: the console has no other copy and downloads none
    $required += 'tools/python/python.exe', 'tools/python/lib/os.py', 'tools/python/lib/site-packages/numpy/__init__.py',
        'tools/llvm-mingw/bin/clang.exe', 'tools/llvm-mingw/bin/clang++.exe', 'tools/llvm-mingw/bin/ld.lld.exe',
        'tools/llvm-mingw/bin/llvm-ar.exe', 'tools/llvm-mingw/bin/libclang-cpp.dll', 'tools/llvm-mingw/bin/libc++.dll',
        'tools/llvm-mingw/bin/libunwind.dll', 'tools/llvm-mingw/include/c++/v1/vector', 'tools/llvm-mingw/include/windows.h',
        'tools/llvm-mingw/x86_64-w64-mingw32/lib/libc++.a', 'tools/llvm-mingw/x86_64-w64-mingw32/lib/libc++.dll.a',
        'tools/ffmpeg/include/libavcodec/avcodec.h', 'tools/ffmpeg/lib/libavcodec.a', 'tools/ffmpeg/lib/libswscale.a',
        'tools/ffmpeg/lib/libswresample.a', 'tools/ffmpeg/lib/libavutil.a',
        'tools/host/hos.h', 'tools/longshot-builder.exe', 'tools/romfs-optimise/bntx_downscale.py'
}
# (names that hold a version or a hash: one of each)
$patterns = @()
if (-not $NoTools) {
    $patterns += 'tools/python/python3??.dll', 'tools/python/vcruntime140*.dll', 'tools/python/lib/site-packages/zstandard*',
        'tools/llvm-mingw/bin/libllvm-*.dll', 'tools/llvm-mingw/lib/clang/*/include/stddef.h',
        'tools/llvm-mingw/lib/clang/*/lib/windows/libclang_rt.builtins-x86_64.a',
        'tools/headers/vulkanheaders/*/include/vulkan/vulkan.h', 'tools/headers/spirv-headers/*/include/spirv/unified1/spirv.h',
        'tools/headers/vulkanmemoryallocator/*/include/vk_mem_alloc.h'
}
if ($D3D12) {
    # (the renderer, Mesa's SPIR-V to DXIL compiler it loads, its licence, and Windows' DXIL signer)
    $required += 'longshot_d3d12.dll', 'spirv_to_dxil.dll', 'spirv_to_dxil-LICENSE.txt', 'dxil.dll', 'longshot_d3d12_pipelines.txt'
}
if ($Vulkan) {
    # (the renderer, Mesa's Dozen as vulkan-1.dll, and the DXIL signer Dozen's shaders need)
    $required += 'longshot_vk.dll', 'vulkan_dzn.dll', 'dxil.dll'
}
# (a '%2B' left after one decoding was encoded twice: the console would have the file under the wrong name)
$twice = @($entries.Keys | Where-Object { $_ -match '%2b' })
if ($twice.Count) { throw "$($twice.Count) names are encoded twice ($($twice[0])): the toolchain packed was unpacked from an .msix" }
$missing = @($required | Where-Object { -not $entries.ContainsKey($_.ToLower()) })
$missing += @($patterns | Where-Object { $p = $_; -not ($entries.Keys | Where-Object { $_ -like $p } | Select-Object -First 1) })
if ($missing.Count) {
    throw "the package lacks $($missing -join ', ')"
}
# (the Build row runs tools/longshot-builder.exe as a Win32 process on the console: it must be self-contained, not
# importing libc++.dll or libunwind.dll, which the console has nowhere to find. longshot_builder.py check reads the
# program's own headers even with the pack appended, so a dynamic builder fails here instead of as 0xC0000135)
if (-not $NoTools) {
    $builderName = 'tools/longshot-builder.exe'
    $tmp = Join-Path ([System.IO.Path]::GetTempPath()) 'longshot-builder-check.exe'
    try {
        $z = [System.IO.Compression.ZipFile]::OpenRead((Resolve-Path $Msix))
        try {
            $builderEntry = $z.Entries | Where-Object { [System.Uri]::UnescapeDataString($_.FullName).ToLower() -eq $builderName } | Select-Object -First 1
            if (-not $builderEntry) { throw "the package has no $builderName" }
            [System.IO.Compression.ZipFileExtensions]::ExtractToFile($builderEntry, $tmp, $true)
        } finally {
            $z.Dispose()
        }
        python -I (Join-Path $RepoRoot 'scripts\longshot_builder.py') check $tmp --xbox-console
        if ($LASTEXITCODE) { throw 'the package builder is not self-contained (it imports a C++ runtime DLL a console lacks)' }
    } finally {
        Remove-Item $tmp -ErrorAction SilentlyContinue
    }
}
# (the manifest's identity and entry: the names the console installs to, and the YeetShot name a player sees)
$manifest = $null
$zip = [System.IO.Compression.ZipFile]::OpenRead((Resolve-Path $Msix))
try {
    $entry = $zip.Entries | Where-Object { $_.FullName -ieq 'AppxManifest.xml' } | Select-Object -First 1
    $reader = New-Object System.IO.StreamReader($entry.Open(), [System.Text.Encoding]::UTF8)
    $manifest = $reader.ReadToEnd()
    $reader.Dispose()
} finally {
    $zip.Dispose()
}
foreach ($check in @(
    @('Name="YeetShot"', 'the package identity is YeetShot'),
    @('Executable="Longshot.exe"', 'it starts Longshot.exe'),
    @('expandedResources', 'it asks for the console''s game resources'),
    @('removableStorage', 'it may read the player''s USB drive')
)) {
    if ($manifest -notmatch [regex]::Escape($check[0])) { throw "AppxManifest.xml: $($check[1]) is missing ($($check[0]))" }
}
if ($Version -and $manifest -notmatch ('Version="' + [regex]::Escape($Version) + '"')) {
    throw "AppxManifest.xml is not version $Version"
}
Write-Host "package ok: $Msix ($([math]::Round((Get-Item $Msix).Length / 1MB, 2)) MB; $(@($required).Count) required files; renderer: $(if ($D3D12) { 'D3D12 ' })$(if ($Vulkan) { 'Vulkan + Dozen' })$Version)"
