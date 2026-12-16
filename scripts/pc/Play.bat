@echo off
rem =============================================================================
rem  Longshot PC launcher - Direct3D 12, a 5 GB working-set cap, and NO updates.
rem
rem  Optional first argument: auto (default), d3d12, wave16, or vulkan.
rem  "wave16" selects the separate, experimental Direct3D 12 renderer for 16-lane
rem  adapters (RX_D3D12_WAVE16=1); the stock D3D12 path stays the default.
rem
rem  Layout expected beside this file:
rem      Play.bat
rem      longshot-builder.exe        (from a Longshot builder release; carries no game)
rem      profile\                    (YOUR profile: longshot-builder build --profile profile --game <your .nup>)
rem
rem  The builder plays this profile, building it first if needed.
rem =============================================================================
setlocal
set "LS=%~dp0"
set "RX_D3D12_WAVE16="
set "HOS_RENDERER="

set "RENDERER=%~1"
if "%RENDERER%"=="" set "RENDERER=auto"
if /I "%RENDERER%"=="auto" (
  set "RX_D3D12=1"
  set "HOS_RENDERER=auto"
)
if /I "%RENDERER%"=="d3d12" (
  set "RX_D3D12=1"
  set "HOS_RENDERER=d3d12"
)
if /I "%RENDERER%"=="wave16" (
  set "RX_D3D12=1"
  set "RX_D3D12_WAVE16=1"
  set "HOS_RENDERER=d3d12-wave16"
)
if /I "%RENDERER%"=="vulkan" (
  set "RX_D3D12=0"
  set "HOS_RENDERER=vulkan"
)
if not defined HOS_RENDERER (
  echo Longshot: unknown renderer "%RENDERER%". Use auto, d3d12, wave16, or vulkan.
  pause & exit /b 1
)

if not exist "%LS%longshot-builder.exe" (
  echo Longshot: put longshot-builder.exe beside this file.
  pause & exit /b 1
)
if not exist "%LS%profile\profile.json" (
  echo Longshot: no profile found. Build it from your own dump first:
  echo     longshot-builder build --profile "%LS%profile" --game "D:\path\to\your.nup"
  pause & exit /b 1
)

rem --- memory: hold textures to 128 MB, cap the VRAM mirrors, and keep the game's
rem     working set under 5 GB (Windows pages the rest out; frame rate held at 60 fps
rem     with this set at Hyrule Field and the market - see docs/install-pc.md)
set "RX_D3D12_TEXTURE_BUDGET_MB=128"
set "RX_D3D12_MIRROR_MB=32"
set "HOS_MEMORY_MB=9472"
set "HOS_RES_SCALE=1.0"
set "HOS_WS_CAP_MB=5000"

rem --- the game's own GPU-pool path: leave in-place heap import on (fast);
rem     set RX_D3D12_NO_INPLACE=1 only if you would rather have ~5.5 GB less
rem     committed memory than 60 fps
rem set "RX_D3D12_NO_INPLACE=1"

"%LS%longshot-builder.exe" play --profile "%LS%profile"
endlocal
