@echo off
rem =============================================================================
rem  Longshot PC launcher - Direct3D 12, a 5 GB working-set cap, and NO updates.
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

if not exist "%LS%longshot-builder.exe" (
  echo Longshot: put longshot-builder.exe beside this file.
  pause & exit /b 1
)
if not exist "%LS%profile\profile.json" (
  echo Longshot: no profile found. Build it from your own dump first:
  echo     longshot-builder build --profile "%LS%profile" --game "D:\path\to\your.nup"
  pause & exit /b 1
)

rem --- the renderer: Direct3D 12
set "RX_D3D12=1"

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
