# Builds the longshot-builder a release ships: the linked program, then the tree and the game's Rust appended as its
# pack (build-driver's sources format, longshot-packager's `sources` + `attach`), so the program carries what it builds
# from and a player needs no checkout. The zstd the pack's members are compressed with is the pin (builder/tools/pins.sh).
#
#     powershell -File scripts\ci\pack-builder.ps1 <tag> [-NoUi] [-XboxConsole] [-Only <part> | -Parts <folder>]
#
# Leaves the release's longshot-builder.exe under release-builder\, and writes BUILDER=<its path> into GITHUB_ENV.
# -NoUi: a console/headless builder without the desktop windows (no ui feature), so it imports no desktop-only DLL a
# console lacks (dwmapi, comctl32, uxtheme, shell32, hid, ...).
# -XboxConsole: the Xbox app's builder: no UI and the console modules (no desktop controller/USB imports).
# -Only builder|packager|game-rust: that one of the three compiles alone, into release-parts\ (a CI job each, side by side).
# -Parts: a folder with all three made so: no compile, only the pack.
param([Parameter(Mandatory = $true)][string]$Tag, [switch]$NoUi, [switch]$XboxConsole,
    [ValidateSet('', 'builder', 'packager', 'game-rust')][string]$Only = '', [string]$Parts = '')
$ErrorActionPreference = 'Stop'
$headless = $NoUi -or $XboxConsole
$mingw = $env:LONGSHOT_MINGW
if (-not $mingw) { throw 'LONGSHOT_MINGW is not set' }
$env:PATH = "$mingw\bin;$env:PATH"
$triple = 'x86_64-pc-windows-gnullvm'

# (zstd 1.5.7, the pin: builder/tools/pins.sh's ZSTD_VER. The canonical build unpacks tools.lock's .tar.zst archives
# with it, so it must be on PATH before that runs.)
$zstd = Join-Path $env:RUNNER_TEMP 'zstd'
New-Item -ItemType Directory -Force $zstd | Out-Null
Invoke-WebRequest 'https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-v1.5.7-win64.zip' -OutFile "$zstd\z.zip"
$sha = (Get-FileHash "$zstd\z.zip" -Algorithm SHA256).Hash.ToLower()
if ($sha -ne 'acb4e8111511749dc7a3ebedca9b04190e37a17afeb73f55d4425dbf0b90fad9') { throw "zstd's archive: sha256 $sha is not the pinned one" }
Expand-Archive "$zstd\z.zip" -DestinationPath $zstd -Force
$zstdExe = (Get-ChildItem $zstd -Recurse -Filter 'zstd.exe' | Select-Object -First 1).FullName
if (-not $zstdExe) { throw 'no zstd.exe in the archive' }
$env:PATH = "$(Split-Path $zstdExe);$env:PATH"

rustup target add $triple
if ($LASTEXITCODE) { throw "rustup target add failed ($LASTEXITCODE)" }

$out = 'release-builder'
New-Item -ItemType Directory -Force $out | Out-Null
$builder = "target\$triple\release\longshot-builder.exe"
$packager = "target\$triple\release\longshot-packager.exe"
$game_rust = "target\$triple\game\liblongshot_rs.a"

if (-not $Parts) {

if (-not $Only -or $Only -eq 'builder') {
# (the builder exactly as forgejo's release makes it: scripts/longshot_builder.py, which links the C and C++ runtimes
# static from tools.lock's own toolchain. A `cargo build` with hand-set flags took the shaderc's -lc++ DLL import and
# linked a builder that needs libc++.dll, which a player's PC does not have.)
# (the whole argument list splatted: a single-element `@('--no-ui')` splat is flattened to its characters by pwsh)
$buildArgs = @('build', '--target', 'windows', '--llvm-mingw', $mingw, '--out', $builder)
if ($headless) { $buildArgs += '--no-ui' }
if ($XboxConsole) { $buildArgs += '--xbox-console' }
python -I scripts/longshot_builder.py @buildArgs
if ($LASTEXITCODE) { throw "longshot_builder.py build failed ($LASTEXITCODE)" }
if (-not (Test-Path $builder)) { throw "no $builder after longshot_builder.py build" }

}
# (shaderc, C++ of many minutes: tools.lock's own library, as longshot_builder.py links the builder and the game's Rust with)
if ($Only -ne 'builder') {
    $env:SHADERC_LIB_DIR = python -I -c "import os, sys; sys.path.append('scripts'); import longshot_builder as b; print(b.shaderc_lib('windows', os.path.abspath('build/longshot-builder-rust')))" | Select-Object -Last 1
    if ($LASTEXITCODE -or -not (Test-Path "$env:SHADERC_LIB_DIR\libshaderc_combined.a")) { throw "no shaderc library ($LASTEXITCODE)" }
}
if (-not $Only -or $Only -eq 'packager') {
# (a tool this run alone uses: no debug info and little optimising, which only slow its compile; zstd compresses the pack)
$env:CARGO_PROFILE_RELEASE_DEBUG = 'false'
$env:CARGO_PROFILE_RELEASE_OPT_LEVEL = '1'
cargo build -p longshot-packager --release --target $triple
if ($LASTEXITCODE) { throw "longshot-packager did not build ($LASTEXITCODE)" }
Remove-Item Env:CARGO_PROFILE_RELEASE_DEBUG, Env:CARGO_PROFILE_RELEASE_OPT_LEVEL
}
if (-not $Only -or $Only -eq 'game-rust') {
# (the game's Rust, if the pack has it the player's build links it and needs no cargo)
cargo build -p longshot-rs --profile game --target $triple
if ($LASTEXITCODE) { throw "the game's Rust did not build ($LASTEXITCODE)" }
}
if ($Only) {
    New-Item -ItemType Directory -Force release-parts | Out-Null
    Copy-Item @{ builder = $builder; packager = $packager; 'game-rust' = $game_rust }[$Only] release-parts
    Write-Host "release-parts: the $Only alone"
    exit 0
}
} else {
    $builder, $packager, $game_rust = 'longshot-builder.exe', 'longshot-packager.exe', 'liblongshot_rs.a' |
        ForEach-Object { Join-Path $Parts $_ }
}
foreach ($p in $builder, $packager, $game_rust) { if (-not (Test-Path $p)) { throw "no $p" } }

# (a console package already carries tools/llvm-mingw (xbox/app/build.ps1), whose files execute in the package dir; the
# builder's own copy, unpacked into the AppContainer's cache, does not — clang-23: Permission denied. The console builder
# carries none and takes LONGSHOT_MINGW, which the launcher points at the package's executable tools. A PC builder has no
# package, so it carries llvm-mingw itself.)
$llvmTool = if ($headless) { @() } else { @('--tool', "llvm-mingw=$mingw") }
# (the folders longshot_builder.py keeps its downloads in: the Rust compiler and the crates, 262 MB compressed. The game's Rust
# is in the pack already made and the console's tools are the package's, so a console builder would only unpack them, on
# the player's USB drive, for nothing)
$cacheTools = if ($headless) { @() } else { @('--tools', 'build\longshot-builder-rust') }
$headersTool = if ($headless) { @() } else { @('--tool', "headers=$env:LONGSHOT_HEADERS") }
# (the pre-built Direct3D 12 back end, gpu/d3d12/build.py's longshot_d3d12.dll, carried in the pack at the tree's root;
# the game build places it beside the game. Only when LONGSHOT_D3D12 names it: the console package carries it separately.)
$d3d12Add = if ($env:LONGSHOT_D3D12) { @('--add', "longshot_d3d12.dll=$env:LONGSHOT_D3D12") } else { @() }
$dxilAdd = if ($env:LONGSHOT_DXIL) { @('--add', "dxil.dll=$env:LONGSHOT_DXIL") } else { @() }
if (-not $headless -and (-not $env:LONGSHOT_D3D12 -or -not $env:LONGSHOT_DXIL -or -not (Test-Path $env:LONGSHOT_HEADERS -PathType Container))) {
    throw 'The PC builder needs LONGSHOT_D3D12, LONGSHOT_DXIL and LONGSHOT_HEADERS for its renderers'
}
& $packager release sources --out "$out\pack.lspak" --version $Tag --root . `
    @cacheTools `
    @llvmTool `
    @headersTool `
    --tool "ffmpeg=$env:LONGSHOT_FFMPEG" `
    @d3d12Add `
    @dxilAdd `
    --add "longshot-rs/prebuilt/windows-x64/liblongshot_rs.a=$game_rust"
if ($LASTEXITCODE) { throw "the pack failed ($LASTEXITCODE)" }
& $packager release attach $builder "$out\pack.lspak" --out "$out\longshot-builder.exe"
if ($LASTEXITCODE) { throw "the attach failed ($LASTEXITCODE)" }

$path = Join-Path $env:GITHUB_WORKSPACE "$out\longshot-builder.exe"
if (-not (Test-Path $path)) { throw "no $path" }
# (UTF-8, no BOM: GitHub reads GITHUB_ENV as UTF-8; PowerShell 5.1's Out-File would write UTF-16)
[System.IO.File]::AppendAllText($env:GITHUB_ENV, "BUILDER=$path`n", [System.Text.UTF8Encoding]::new($false))
Write-Host "the release builder: $((Get-Item $path).Length) bytes"

# (a self-contained builder: the static link leaves no C++ runtime DLL import, which neither a player's PC nor a
# console has. longshot_builder.py check reads the program's own headers even with the pack appended, so a dynamic
# builder fails the release here instead of shipping one a console cannot start)
$checkArgs = @('check', $path)
if ($XboxConsole) { $checkArgs += '--xbox-console' }
elseif ($NoUi) { $checkArgs += '--no-ui' }
python -I scripts/longshot_builder.py @checkArgs
if ($LASTEXITCODE) { throw "the release builder is not self-contained (it imports a C++ runtime DLL)" }
Write-Host 'the builder is self-contained: no C++ runtime DLL beside it'
