# Settings

Everything you can change is in Longshot's menu (<kbd>F1</kbd>), and it is saved as you go. This page shows how to open it,
which settings to start with on your PC, and what every row does.

## Open the menu

| Input | Open or close the menu | Move around it |
|---|---|---|
| **Keyboard** | <kbd>F1</kbd>, <kbd>Insert</kbd> or <kbd>Esc</kbd> | <kbd>Q</kbd> and <kbd>E</kbd> (or <kbd>Tab</kbd> and <kbd>Shift</kbd>+<kbd>Tab</kbd>) switch tabs, the arrow keys choose and change, <kbd>Enter</kbd> changes too, <kbd>Esc</kbd> goes back |
| **Controller** | **Select** and **Start** together, or the button picked in **Controls → Controller menu button** (**Home** by default; a back button, or the touchpad's click on a DualShock 4 or DualSense) | LB and RB (or the triggers) switch tabs, the D-pad chooses and changes, A changes and opens a page, B goes back |
| **Mouse** | | Click a tab or a row's name, click the left or right half of a value to lower or raise it, drag a slider, turn the wheel to scroll, right-click to go back |

- <kbd>F1</kbd> always opens the menu. **Controls → Menu shortcut** can take <kbd>Esc</kbd> or <kbd>Insert</kbd> off
  the list.
- Each row's help, beside the list, says what the row does and what the chosen value does.
- **Search settings**, at the top of every tab, finds a row by its name, its choices or its help, on any tab and on the
  Mods tab. Press <kbd>Enter</kbd> to type (with a controller, the **ABC** button opens keys on the screen), then pick a
  result to go to it. A row hidden just now is not listed.
- **Compact menu** shrinks the menu to the bottom left so you can watch the game while you change things. Right Shift
  (**Controls → Compact menu key**) or a controller's Y switches it on and off.
- **Restart or quit** from the power button at the right of the menu's top bar.

### When a change applies

Most changes apply at once. A setting marked **After a restart** applies the next time the game starts: when you close
the menu, it asks. **Later** keeps the change for next time; **Restart now** restarts the game, and you lose any
progress since your last save.

A row for something your PC can't use is not shown, for example NVIDIA Reflex on a card without it, or the HDR rows while
HDR is off. Rows that hang on another row (such as **Custom frame rate cap**) appear when that row is set.

Your choices are saved with your profile ([where the files go](updates-and-saves.md#where-the-files-go)).

## Good starting points

On a first start the **Quality preset** is **Auto (this PC)**: it picks settings for your graphics card and its video
memory, then fine-tunes the render resolution during the first minute of play. If you change nothing, that is what you
get. The **Output resolution** starts at 2560x1440, or at your screen's size where that is smaller, in your screen's shape.

| Your PC | Quality preset | Upscaler | Frame generation |
|---|---|---|---|
| **Steam Deck, handheld, integrated graphics, or a 4 to 6 GB card** | Auto (this PC): it picks Minimum (4GB), or Low (6GB) on a 6 GB card | Game's own, or AMD FSR 3.1 at Performance | Off |
| **Most PCs (8 GB card)** | Auto (this PC) | What Auto picks: NVIDIA DLSS on an RTX card, AMD FSR 4 on an RX 9000 card where your build has it, otherwise Game's own | Off |
| **A fast PC with a high-refresh monitor** | High (12GB) or Ultra (16GB+) | DLSS or FSR 4 at Quality; at 100% (DLAA, FSR 4 Native AA) for the sharpest picture | Auto, up to your monitor's refresh rate |

Keep **Game frame rate cap** at 60 on every PC.

- **Why 60:** higher caps and Uncapped are experimental: some bosses and cutscenes count frames and can misbehave. For
  smoother motion, use frame generation instead.
- **Frame generation** adds frames between the game's own. Motion looks smoother, but the game doesn't run faster and
  input delay goes up a little. **Auto** fills your display's refresh rate. **NVIDIA Reflex** and **AMD Anti-Lag 2**
  cut the added delay.
- **Sharpness:** start at 50 to 80% with any upscaler.
- **Ultrawide, 16:10 and 4:3:** leave **Aspect ratio** on your monitor's shape (the default). The 3D fills the screen and
  never shows less than a 16:9 screen would. The HUD keeps its size, at the screen's corners (**HUD layout** can keep it
  in the middle or place each part yourself). Movies keep their 16:9 shape with bars; **Fill title screen** zooms the
  title screen's. **Ultrawide menus** chooses how the game's own menus fill a wide screen.
- **HDR:** turn on **HDR** (Expanded or Native), then set **HDR peak brightness** to your monitor's.

## Every setting

Every row of the menu, tab by tab and in the menu's order, with its choices and its default. Tags on a setting say when
it applies: after a restart, only on some graphics cards, only while another row is set, or set for you by the quality
preset.

| Tab | Option | Choices | Default |
|---|---|---|---|
| Graphics | Quality preset | Custom, Minimum (4GB), Low (6GB), Balanced (8GB), High (12GB), Ultra (16GB+), Auto (this PC) | Auto (this PC) on a first start; Custom in an options file from before it |
| | Aspect ratio | The shapes your screen's resolutions have, narrowest first (5:4, 4:3, 16:10, 16:9, 21:9, 32:9, ...), your monitor's own marked "(monitor's)" (after a restart) | Your monitor's |
| | Output resolution | The Aspect ratio's sizes: your screen's resolutions and the common ones (1440p, 4K, 5K at 16:9; 1920x1200, 2560x1600 at 16:10; 3440x1440 at 21:9; ...), and 2048x1152 (the game's own reduced size, 80% of its 2560x1440, marked "(reduced)") at 16:9; your screen's own size is marked "(native)" (most changes apply after a restart) | 2560x1440, or your screen's size where that is smaller, in your screen's shape |
| | Custom output size | A size of your own, typed as `<width>x<height>` (most changes apply after a restart) | None |
| | Profile | Docked, Handheld (after a restart) | Docked; a quality preset sets it (Minimum: Handheld) |
| | Upscaler | Off (no upscaling), Game's own, NVIDIA DLSS (only in builds with NVIDIA's DLSS SDK, on NVIDIA RTX GPUs), AMD FSR 3.1 (every build, on GPUs it runs on), AMD FSR 4 (only in builds with FSR 4, on GPUs AMD's files cover), Intel XeSS (Windows, with Intel's `libxess.dll` beside the game); only those that run on this PC and build are listed. One saved that cannot run here (another GPU, a build without it) stays the choice, shown by its name with its line saying why, and the game's own runs, Snapdragon GSR 2 (Qualcomm's lightweight temporal upscaler, in every build, on any GPU), MAKO Scaler ([MAKO](https://github.com/eugeniosegala/MAKO)'s spatial upscaler, in every build, on any GPU: each frame on its own, with no anti-aliasing). NVIDIA DLAA, AMD FSR 4 Native AA and Intel XeSS Native AA are DLSS's, FSR 4's and XeSS's 100%, chosen on the Render resolution row; while one runs, the Upscaler row shows its engine. Changes at once; in a game built with NVIDIA Streamline (Windows, [advanced](advanced.md#optional-upscalers)) running DLSS Frame Generation, a change to another Upscaler than NVIDIA DLSS or DLAA applies when the game next starts: DLSS goes on until then, and the row says After restart | Game's own; Auto (this PC) chooses DLSS or FSR 4 where they run, never XeSS |
| | DLSS model | Transformer (K) (CNN (E) in its place on cards with less than 7 GB of video memory), Transformer 2 (M), Transformer 2 (L), NVIDIA default, CNN (E), CNN (F) (shown where DLSS runs, with DLSS or DLAA chosen as the Upscaler) | Transformer (K); CNN (E) under 7 GB |
| | FSR 4 model | Auto (AMD's), Lite (INT8). Shown only on AMD GPUs that run FSR 4, on Windows with FSR SDK 2.4's upscaler DLL (the one the build fetches, checked by its SHA-256). On a GPU AMD lists no FSR 4 model for, Lite stands in and the row is not shown. Linux retains a saved Lite value but uses Auto. | Auto (AMD's) |
| | DLAA before the bloom | Off, On: where NVIDIA DLAA smooths the picture, after the game's bloom and tone map or before them (shown with DLAA only, that is NVIDIA DLSS at Render resolution 100%; changes at once) | Off |
| | Anti-aliasing | Game's own, Off: the game's smoothing of jagged edges, after its tone map. Off leaves it out for crisper detail and harder edges; an upscaler's own anti-aliasing is not affected. While NVIDIA DLSS or DLAA draws, it is left out either way, except with DLAA before the bloom, where Game's own keeps it (changes at once) | Game's own |
| | Dynamic resolution | Off, On: lets the renderer adjust the 3D resolution dynamically between the configured minimum (50% by default) and 100% (works with frame generation; shown unless the Upscaler fixes the render size; hides the fixed Render resolution slider while On) | On; a quality preset sets it |
| | Dynamic res. min. | 33%, 42%, 50% (default): lowest 3D render scale Dynamic resolution may step down to in heavy scenes (shown while Dynamic resolution is On; hidden on Game's own, which stays 50% to 100%; 42% is skipped on NVIDIA DLSS) | 50% (default) |
| | Render resolution | Stepped slider of fixed render scales (shown while Dynamic resolution is Off), listed Auto first, then lowest to highest, each share with the size the 3D is drawn at for the Output resolution now (50% (1920x1080) at a 3840x2160 output; the size follows the Output resolution, the Aspect ratio, handheld and the Upscaler). Game's own: 50%, 67%, 75%, 100% (each with its size). With DLSS or FSR 4: Ultra Performance (33%), Performance (50%), Balanced (58%), Quality (67%), 75%, 83%, 92%, 100% (DLAA or FSR 4 Native AA: the 3D at full size). With Intel XeSS the same stops, named by the XeSS mode each runs under: Ultra Performance (33%), Balanced (50%, 58%), Ultra Quality (67%, 75%), Ultra Quality Plus (83%, 92%), 100% (XeSS Native AA). With FSR 3.1: 33% to 92%, 100% (its native AA). With Snapdragon GSR 2 and MAKO Scaler: the same stops as FSR 3.1. With Off: 33%, 50%, 67%, 75%, 100% | Quality (67%) when Dynamic resolution is turned Off; a quality preset sets it |
| | Sharpness | 0 to 100%, in steps of 10 | 0%; a quality preset sets it |
| | DLSS 5 | Off, On: NVIDIA's DLSS 5 model adds detail to faces, skin and surfaces after the upscaler, before the HUD (it costs a lot of GPU time). Shown only with NVIDIA's `nvngx_dlssnr.dll` in the game's `ngx` folder (or `%LOCALAPPDATA%\Longshot\ngx`; on Windows also the community FP16 one in that folder's `fp16` folder, which RTX 20, 30 and 40 cards run), on an NVIDIA GPU, with NVIDIA DLSS, DLAA or AMD FSR as the Upscaler; Longshot does not include or download either file ([DLSS 5](dlss5.md)). The DLSS 5 settings row shows while it is On | Off |
| | DLSS 5 settings | Opens the DLSS 5 page (shown while DLSS 5 is On; [DLSS 5](dlss5.md) has every row): DLSS 5 preset (Default: our values for the rows below, tuned in the game; Custom: the values you last set there, kept while you try Default), Model resolution (25% to 100% of the picture), Detail strength and Colour strength (0 to 2), Style (Standard, Natural, Cinematic), Model strengths (As in OptiScaler, Model defaults, Applied: whether the next four reach the model), Intensity, Local structure, Local tone (0 to 2), Skin structure (Follows local structure, 0 to 2), Automatic skin mask (Off, On), Highlight guard (1.0x to 8.0x), and DLSS 5 model (Auto, NVIDIA, FP16: which file runs DLSS 5; only on an RTX 50 card with both DLSS 5 files, Windows; a change to it waits for the game to start again) | Default: Default, 65%, 1.64, 1.26, Cinematic, Applied, 1.62, 1.22, 1.14, 0.74, On, 1.7x, Auto |
| | Frame generation | Off, Auto (it shows who makes its frames: DLSS FG, FSR 3.1 FG or Built-in FG), Fixed. At DLSS FG (Frame generation by), Auto runs NVIDIA DLSS Frame Generation at a fixed multiplier, the highest the display shows at the game's frame rate cap (frames × cap at most the refresh rate, or the Visual FPS target where that is lower: 2x at 60 fps from 120 Hz, 3x from 180 Hz and 4x from 240 Hz on an RTX 50; Uncapped, 2x from 120 Hz), chosen again once a change of refresh or cap has held for 2 seconds; where 2x does not fit, Auto makes a frame for each refresh as with the other makers, and Frame generation by says why (not with a Visual FPS target set). Changes at once; with Game queue priority (Debug tab) at Low and NVIDIA's driver on Windows, turning it on or off (from Off or Auto to Fixed, or back) waits for the next start, except while NVIDIA Streamline makes DLSS FG's frames (Frame generation by): Fixed to Off then changes at once | Off |
| | Frame gen. multiplier | Stepped slider from 2x to 8x (shown while Frame generation is Fixed); with DLSS FG up to what NVIDIA's runtime makes on the GPU (6x on an RTX 50, 2x on an RTX 40). One multiplier to another changes at once | 2x |
| | Visual FPS target | Display Hz, 60, 72, 90, 120 (shown while Frame generation is Auto; caps the frame rate Auto aims for, never above the display's refresh; changes at once) | Display Hz |
| | Frame generation by | Shown while Frame generation is on. DLSS FG (NVIDIA DLSS Frame Generation: RTX 40 and newer, with a temporal Upscaler), FSR 3.1 FG (AMD FSR 3.1's frame interpolation, from the scene's depth and motion: any GPU), Built-in FG. DLSS FG is offered only where it runs; elsewhere the row has FSR 3.1 FG and Built-in FG, and its line at FSR 3.1 FG says why not DLSS FG (the log has NVIDIA's answer). At DLSS FG, FSR 3.1 makes the frames DLSS FG does not (Frame generation's Auto where DLSS FG's 2x does not fit the display at the game's frame rate cap). At DLSS FG, the game's own menus, movies and loading screens show only the game's own frames (they have no Upscaler picture to make frames from): the row's line and the FPS counter say DLSS FG paused. With an Upscaler that is not temporal, the built-in one makes the frames and the line says why. Changes at once; in a game built with NVIDIA Streamline (Windows, [advanced](advanced.md#optional-upscalers)), a change that starts or stops DLSS FG's frames (this row, Frame generation from Fixed to Auto or from Off or Auto to Fixed, the Upscaler between NVIDIA DLSS or DLAA and the others; Fixed to Off takes none) applies when the game next starts, named Frame generation (Streamline), which the menu asks for when it closes. While Streamline makes the frames, the choice reads DLSS FG (Streamline) and the row's line says so; the FPS counter reads DLSS FG, short enough to leave the help's title clear at Large. With another Upscaler (FSR 3.1, FSR 4, XeSS), the frames are made as in a game without Streamline: by NVIDIA's NGX where that Upscaler runs, else by the built-in one, and without Streamline's even pacing; the row's line then says that NVIDIA DLSS or DLAA brings Streamline in | DLSS FG where it runs, else FSR 3.1 FG (an options file's Auto from before is this default) |
| | DLSS FG through | Streamline, NGX: who runs NVIDIA DLSS Frame Generation's frames. Shown only with both NVIDIA Streamline's files (beside `longshot-game.exe`, with NVIDIA's signature) and NGX's DLSS FG runtime (`nvngx_dlssg.dll` in the game folder's `ngx` folder or your own, [advanced](advanced.md#optional-upscalers)), on an NVIDIA GPU that runs DLSS FG, and shown while Frame generation is on by DLSS FG with a temporal Upscaler. Streamline shows the frames at even times, with its own NVIDIA Reflex; NGX makes them as in a game without Streamline. A change applies when the game next starts (named DLSS FG through), which the menu asks for when it closes; until then, the one the game started with makes them, and the row's line says so. Locked, its line saying why, at Frame generation's Auto (Streamline makes a Fixed multiplier's frames only), and with an Upscaler other than NVIDIA DLSS or DLAA (NGX makes the frames then) | Streamline |
| | Game frame rate cap | Uncapped, 30, 40, 45, 48, 50, 60 (the console's), 72, 80, 90, 100, 120, 144, 165, 180, 240, Custom (changes at once) | 60 |
| | Custom frame rate cap | 30 to 240 FPS, in steps of 1 (shown while Game frame rate cap is Custom; changes at once) | 45 FPS |
| | NVIDIA Reflex | Off, On, On + Boost (shown only on NVIDIA GPUs with `VK_NV_low_latency2`). While NVIDIA Streamline runs, whether or not it makes DLSS FG's frames, Reflex runs at least at On (Off is On then), at On + Boost with the GPU's clocks kept up, with its frame limit under V-Sync On or Auto while frames are made (at Off too), and with the menu closed: the menu turns DLSS FG's frames off while it is open; the row's line says so | Off |
| | AMD Anti-Lag 2 | Off, On (shown only on AMD GPUs with `VK_AMD_anti_lag`) | Off |
| | Fullscreen | Off, On (the same as <kbd>F11</kbd>) | Off |
| | Fullscreen monitor | Auto (current monitor), or a named connected screen. While windowed, chooses the next fullscreen destination; while fullscreen, moves the game. An unavailable choice is retained with a temporary fallback. | Auto (current monitor) |
| | Fullscreen mode | Auto (the graphics driver chooses, as before), Borderless (always drawn through the desktop: smooth streaming with Sunshine and capture with OBS), Exclusive (the game takes the screen while fullscreen and in front). Windows only; changes at once. | Auto |
| | CRT filter | Off, Lottes aperture grille, Lottes consumer TV, Hyllian Fast, zfast CRT (changes at once; Native HDR bypasses it) | Off |
| | CRT lines | 240, 480, 720 virtual lines (shown with a CRT filter on; changes at once; capped at half the destination height) | 240 |
| | Ultrawide menus | Full width; Centred, blurred sides; Centred, black bars; Extended (with the Aspect ratio at the monitor's shape) | Centred, blurred sides |
| | Fill title screen | Off, On: on a screen wider than 16:9, with the Aspect ratio at the monitor's shape, the title screen's movies are zoomed to the screen's width, a little of their top and bottom cut off; Off keeps them in the middle 16:9 like the story movies (changes at once) | On |
| | HUD layout | Screen's edges, Middle 16:9 or Custom | Screen's edges |
| | Hearts and magic X | From −15% to +15% of the picture's width (used with HUD layout set to Custom; listed from Middle 16:9 on) | 0% |
| | Hearts and magic Y | From −15% to +15% of the picture's height (used with HUD layout set to Custom; listed from Middle 16:9 on) | 0% |
| | Hearts and magic size | From 75% to 125% (used with HUD layout set to Custom; listed from Middle 16:9 on) | 100% |
| | Item buttons X | From −15% to +15% of the picture's width (used with HUD layout set to Custom; listed from Middle 16:9 on) | 0% |
| | Item buttons Y | From −15% to +15% of the picture's height (used with HUD layout set to Custom; listed from Middle 16:9 on) | 0% |
| | Item buttons size | From 75% to 125% (used with HUD layout set to Custom; listed from Middle 16:9 on) | 100% |
| | Minimap horizontal | From −15% to +15% of the picture's width (used with HUD layout set to Custom; listed from Middle 16:9 on) | 0% |
| | Minimap vertical | From −15% to +15% of the picture's height (used with HUD layout set to Custom; listed from Middle 16:9 on) | 0% |
| | Minimap size | From 75% to 125% (used with HUD layout set to Custom; listed from Middle 16:9 on) | 100% |
| | Reset HUD placement | Restores the three groups to their usual positions and sizes (used with HUD layout set to Custom; listed from Middle 16:9 on) | — |
| | V-Sync | Auto, On, Off | Auto |
| | Window scaling filter | Off, Catmull-Rom, Lanczos (shows "Not needed (window = output)" while the window is the Output resolution's size) | Off; a quality preset sets it |
| | HDR | Opens the HDR page; the link shows what HDR is set to | — |
| | Post-processing | Opens the Post-processing page; the link shows the ReShade preset | — |
| | Detail | Opens the Detail page: texture filtering, grass, shadows, the simulated turf and ray tracing | — |
| | Accessibility | Opens the Accessibility page; the link shows the colour vision correction | — |
| | GPU and memory | Opens the GPU and memory page: the graphics card, the headset and the memory limits | — |
| | HDR | Off, Expanded, Native (the game's) | Off |
| | HDR paper white | 80 to 400 nits, in steps of 10 (while HDR is on) | 200 nits |
| | HDR peak brightness | 400 to 4000 nits, in steps of 100 (while HDR is on) | 1000 nits |
| | HDR contrast | 50% to 200% around mid grey, in steps of 5 (while HDR is on) | 100% |
| | HDR tone mapper | Vanilla (the game's curve), PsychoV35 (RenoDX's; with HDR set to Native). Compatible DLSS/DLAA, FSR 4/native AA, shared-chain FSR 3.1 and Snapdragon GSR 2 upscaling run automatically. Off, MAKO Scaler and the spatial/FXAA TAAU replacement support PsychoV35 directly. FSR 3.1 FG remains separately opt-in and 2x only; legacy own-input FSR upscaling remains unsupported | Vanilla |
| | ReShade preset | Applies a built-in or imported preset to the gameplay scene before the HUD. Includes twenty Clarity looks for the game, depth effects and an HDR preset. See [ReShade FX presets](reshade-presets.md). | Off |
| | User preset file | A ReShade INI from the profile's `reshade/presets` folder (with User selected). | No preset |
| | Rescan ReShade presets | Refreshes the user preset list and reloads the selected file (with User selected). | — |
| | Anisotropic filtering | Game's, 2x, 4x, 8x, 16x | 16x |
| | Grass distance | Game's, 2x, 3x, 4x: how far the short grass blades reach | Game's |
| | Shadow resolution | Auto (for the card's memory), Game's (1600), High (2200), Highest (3072 at 16:9, the game's own highest; on a picture wider than 16:9 larger, 4512 at 21:9 and 5120 at 32:9): the sun's shadow maps, applies at once; Highest also keeps the nearest shadows from shimmering as much | Auto |
| | Steady sun shadows | Off, With Highest, Always: keeps the nearest sun shadows from shimmering as you turn, by fitting them on whole texels independent of the camera; below Highest the steady square is coarser standing still, so the default keeps it to Highest | With Highest |
| | Tree shadow smoothing | 0 to 95%, in steps of 5: evens the tree and grass shadows out over frames, so thin streaks near leaves settle (for this run only; experimental: with it on, the GPU hung once) | 0% (off) |
| | Tree shadow bound | 0 to 4: keeps the smoothed tree shadows within a (2r+1) x (2r+1) square of this frame's; 0 not bounded (for this run only) | 0 |
| | Character shadow bias | A depth bias `<units>,<slope>` on the characters' own shadow maps, so characters and ferns do not shadow themselves black in the shade; units 0 or less: the game's own (for this run only) | `250000,0` |
| | Sun shadow bias | A depth bias `<units>,<slope>` on the sun's shadow cascades; empty: 3,4 past 4096 texels, none below; `0,0`: the game's own (for this run only) | Empty |
| | Simulated turf | Game's uses the original simulated turf. Select Longshot to show its presets and live controls. Renderer changes apply live. | Game's |
| | Volumetric Fog | Opens volumetric-fog presets: Game's; Less close Fog; Clear Ground; Clear Sky; Fully clear; Custom. Custom reveals the Ground and Sky controls and can use one global profile or separate profiles for each area. | Game's |
| | Ray tracing | Off, Low, Medium, High (experimental): sets the rows of the Ray tracing settings page (at once; Custom when they were set by hand). Shown only on a GPU with ray tracing (from NVIDIA, an RTX card) | Off |
| | Ray tracing settings | A page of its own (shown only on a GPU with ray tracing, like the Ray tracing row): Ray-traced ambient occlusion (Off, Low, Medium, High, Ultra), Ray-traced sun shadows, lamp shadows, global illumination, lantern lights (needs global illumination) and reflections (each Off, On), Reflections: max roughness (Low, Medium, High, Max; Medium by default); all at once | Off |
| | Colour vision | Off, Protan (red-green), Deutan (red-green), Tritan (blue-yellow). Changes apply immediately. | Off |
| | GPU device | Auto, or each graphics card by name (after a restart) | Auto |
| | Headset | Off, On: the game on a screen in an OpenXR headset (after a restart; [what it needs](advanced.md#headset)) | Off |
| | Texture budget | MB of textures (after a restart). On the Xbox: Tex budget in the launcher | 0 (Auto) |
| | Render target pool | MB of render targets kept for reuse (after a restart) | 0 (Auto) |
| | Game memory | MB of memory the game is told it has (after a restart) | 0 (Auto) |
| | Working set minimum | Windows: MB of memory kept for the game, plus 1; 1 for none (after a restart) | 0 (Auto) |
| Audio | Volume | 0 to 100%, in steps of 5 | 100% |
| | Mute in background | Off, On; on, and locked, while Pause in background (Gameplay) is on | Off |
| | Output device | Default or a named Windows playback device; applies live | Default |
| | Speaker layout | Auto, Stereo, 5.1, Mono (layout changes after a restart; Mono/Stereo live on stereo output) | Auto |
| | Controller speaker | Opens the Controller speaker page, for a DualSense on a USB cable: Speaker volume (0% to 200%, in steps of 10; 100%), Controller sync (-100 ms to 150 ms, in steps of 10: below 0 the TV waits, above 0 the controller waits; 0 ms), Controller headphones (Off, Controller sounds, All sound; All sound), Headphone volume (0% to 100%, in steps of 10; 80%), then where each kind of sound plays (Off, Controller only, Controller + TV): the fairy companion's voice (Controller only) and flight sounds (Controller + TV), targeting (Controller only), the instrument (Controller + TV), Pick-ups (Controller only), Items (Controller + TV), Fairies (Controller + TV), Menu sounds (Controller only), Stone of Agony (Controller only), Low health alarm (Controller only), Fishing (Controller only), Bottles (Controller only) | |
| | Microphone | Off, Default, or each microphone by name | Default |
| | Microphone gain | 0% to 400%, in steps of 10: the game's own input level, without changing the system's volume | 100% |
| | Test microphone | Start/stop capture; the Microphone level line under it shows the level while it runs | Stopped |
| | Microphone level | A live bar, shown while Test microphone runs: the level after the gain | |
| Gameplay | Game speed | Per frame, Real time | Real time |
| | Fast-forward trigger | Off, ZL, ZR, ZL + ZR, F2 | Off |
| | Fast-forward speed | 150% to 400%, in steps of 50% | 200% |
| | Pause in background | Off, On: the game stops while another window has the focus or its window is minimised (no picture, no sound, the processor and graphics card nearly idle) and goes on where it was when you come back. Turns Mute in background on and Controller in background off, and keeps them so while on | Off |
| | Field of view | 50% to 150%, in steps of 5; applies immediately during gameplay | 100% (original) |
| | Text speed | Normal, 2x, 4x, Instant (the sages' last words on the white screen keep the game's pace, for their voice) | Normal |
| | Text size | Original, 110%, 125%, 150%, 175% (dialogue, the fairy companion's hints and signs) | Original |
| | Skip title screen | Off, On (after a restart) | Off |
| | Autosaves to keep | 1 to 40: how many autosaves are kept before the oldest is replaced; manual saves have no limit (after a restart; [Saves](updates-and-saves.md#profiles-and-the-saves-page)) | 6 |
| | Area name banner | Off, On (the place's name at the top of the screen for a few seconds as you enter a new area) | Off |
| | Skip opening | Off, On (skips the new-game opening: the story movie and the fairy waking your character; later cutscenes and the title screen stay) | Off |
| | Discord status | Opens the Discord status page ([Discord status](#discord-status)): Status text, Picture, Picture's text, Discord application id, Let mods set my Discord status (Off, On) | |
| | Bug report | Saves a report into a new folder in `bug-reports` | |
| | Record gameplay | On makes a video of the game's picture and sound on an Xbox, until you switch it off, in the drive's `Longshot/videos` (MP4, 1280x720 at 30 a second). A PC has no recorder of ours: the row goes back to Off | Off |
| | Menu size | Small, Medium, Large | Medium |
| | Compact menu | Off, On: the menu small at the bottom left, so more of the game shows (the Compact menu key, or a controller's Y, switches it too) | Off |
| | Menu theme | Modern dark (the launcher's browns), Modern blue (slate greys and blue), Classic (the game's own tan and gold), then any [themes your mods add](../modding/themes.md); the menu, the FPS counter and the start-up screen. If a mod's theme cannot be read, open the menu and press F10 (or Y on a controller five times) to get Modern dark back | Modern dark |
| | Game language | The game's 16 languages, each by its own name (after a restart) | The language your version was built in, else English (US) |
| | Menu language | Auto (the game's language), or English, Português (Brasil), Español (Latinoamérica), Español (España), Français, Deutsch, Italiano, Nederlands, Polski, Русский, 日本語, 한국어, 简体中文, 繁體中文 | Auto |
| Controls | Controls | Opens the Controls page | |
| | Layout preset | Nintendo (Def), Xbox / PC, Swap Face, Switch 2 Pro; Custom once you bind a button yourself (on the Controls page) | Nintendo (Def) |
| | Button prompts | Auto, Switch, Xbox, PlayStation 4, PlayStation 5, Steam Deck, Keyboard (on the Controls page; changes at once where the game allows it, else after a restart) | Auto |
| | Keyboard | Opens the Keyboard page (on the Controls page): each control's two keys (Confirm, then the key; Delete puts it back), its Reset, its Toggle where it has one, and Reset to defaults | |
| | Controller | Opens the Controller page (on the Controls page): each control's two gamepad inputs, its Reset, its Toggle where it has one, and Reset to defaults | |
| | Reset to defaults | an action, on the Keyboard and Controller pages: puts every binding back to its default, after asking first | — |
| | Camera speed | 50% to 400%, in steps of 25 | 100% |
| | Disable camera centering | Off, On | Off |
| | Sprint | Off, On (a press of <kbd>Shift</kbd> or the left stick pressed in makes your character run, without rolling, until they stop or do something else; the Keyboard and Controller pages' Sprint: Toggle checkbox, on by default, turns off to sprint only while you hold it; turning Sprint on moves Shift and the left stick's press to Sprint) | Off |
| | Controller in background | Off, On; off, and locked, while Pause in background (Gameplay) is on | Off |
| | Stick dead zone | Default (24%), 5%, 10%, 15%, 20%, 30% | Default (24%) |
| | Stick range | 70% to 100%, in steps of 5 | 100% |
| | Invert camera X | Off, On | Off |
| | Invert camera Y | Off, On | Off |
| | Invert aiming X | Same as camera, Off, On (the right stick's left and right while you aim with ZR held: the slingshot, bow, hookshot and longshot) | Same as camera |
| | Invert aiming Y | Same as camera, Off, On (its up and down while you aim) | Same as camera |
| | Ocarina controls | Switch 2 (the notes on L, R, A, Y and X), N64 / GameCube (A plays the low D and the right stick the other four, as the C buttons did: down F, right A, left B, up the high D; while the instrument is out the stick plays notes instead of turning the camera, and L, R, Y and X play none). The note bindings still play with either | Switch 2 |
| | Vibration | Auto, Basic, Off | Auto |
| | Vibration strength | 25% to 200%, in steps of 25 | 100% |
| | Test vibration | an action: Confirm buzzes the controller used last; the value says what plays it | Motors |
| | DualSense HD Haptics | Off, On | On |
| | DualSense game-aware triggers | Off, On (shown while DualSense HD Haptics is On) | On |
| | DualSense light bar and mic light | Off, On | On |
| | Touchpad opens Map and Pause | Off, On | Off |
| | Hookshot: squeeze to fire | Off, On | Off |
| | Hookshot: let go to cancel | Off, On | Off |
| | Motion | Opens the Motion page: Motion controls (Off, On; On), Motion sensitivity X (10% to 600%) and Y (10% to 300%, in steps of 10; 100%), Invert motion X and Y (Off, On; Off), Motion deadzone (Low, Standard, High; Standard) | |
| | DualSense: accent each note | Off, On | On |
| | Lift weak rumble | 0% to 100%, in steps of 5 | 0% |
| | Xbox direct rumble | Off, On | Off |
| | Xbox direct: detail on main motor | 0% to 100%, in steps of 5 (shown while Xbox direct rumble is On) | 50% |
| | Xbox direct: hit accents | 0% to 100%, in steps of 5 (shown while Xbox direct rumble is On) | 50% |
| | Xbox direct: trigger rumble | 0% to 100%, in steps of 5 (shown while Xbox direct rumble is On) | 20% |
| | Controller menu button | None, Home, Back left (GL), Back right (GR), Touchpad | Home |
| | Keyboard | Auto (ignores the keyboard while a controller is connected), On, Off (ignores it too, except in the menu with no controller connected); F1 and the enabled Insert shortcut always open the menu. A Steam Deck played in Desktop Mode outside Steam wants Auto: Steam Input's Desktop layout sends its stick and buttons to the game as the arrow keys, Enter, Esc and Tab | On |
| | Mouse camera | As the stick, Native, Off | Native |
| | Mouse sensitivity | 0.10 to 5.00, in steps of 0.10 | 1.00 |
| | Mouse aim sensitivity | 25% to 400% of Mouse sensitivity, in steps of 5; with Mouse camera on Native | 100% (as the camera) |
| | Invert mouse vertical | Off, On | Off |
| | Invert mouse horizontal | Off, On | Off |
| | Walk mode | Hold, Toggle | Hold |
| | Walk speed | 15% to 90%, in steps of 5 | 45% |
| | Menu shortcut | Insert or F1; F1 only; Insert, F1 or Esc | Insert, F1 or Esc |
| | Compact menu key | Any key: select it, press the key (Delete there clears it: no key). Makes the menu compact, and full again (a controller's Y does too). A key the menu already uses (Enter, Esc, Backspace, Tab, Space, Delete, the arrows, W, A, S, D, Q, E, Home, End, Page Up, Page Down, a left click) keeps its job in the menu and makes nothing compact | Right Shift |
| | Command palette key | None, F2 to F9: the key opens the command palette, the commands your mods offer, over the game | None |
| NFC | NFC tag | None, then the tag files of your NFC folder, by their names | None |
| | Tap tag | Holds the chosen tag to the game's reader | |
| | Remove tag | Takes it off the reader | |
| | Scan tag on controller | Reads a tag you own with the supported console's Pro Controller (USB) and saves it in your NFC folder | |
| Debug | Enable cheats | The only row of Debug's **Cheats** page while it is off: Off, On (while on, the cheats below it: Inventory, then your character's (Heart protection, Damage taken, Invincible, Movement speed, Switch age), **Movement** (No-clip flight, Double-tap to fly, Free camera, Mark position, Return to mark) and **World** (Time of day, Teleport)) | Off |
| | FPS counter | Off, FPS, Frame time, Graph, Breakdown, Dev | Off |
| | FPS counter position | Top right, Top left, Bottom right, Bottom left | Top right |
| | FPS counter size | Auto, Small, Medium, Large | Auto |
| | CPU, GPU, RAM and VRAM | Off, On: how busy the CPU and the GPU are and the memory in use, under the FPS counter at every level | Off |
| | FPS counter details | Opens the FPS counter details page: Version and hardware at every level (Off, On; Off), then a line each of the Dev level (VRAM, Textures, Draws, Dispatches, Render passes, Draws skipped, Texture uploads, Pipelines built, GPU slot waits, Queue submits, Write-backs) and the footer's CPU and GPU lines and its render lines: the resolution the 3D is drawn at and what upscales it (Off, On; On each) | Version and hardware off, every line on |
| | Autosave | On or Off. Turning Enable cheats on turns it off; turn it on again if you want it. Off skips supported autosaves, including the verified map transitions. You can still save manually. | On |
| | Player: Damage taken | Half, Normal, Double, Quadruple (on the Cheats page, live, while Enable cheats is on; Half rounds damage up to a quarter heart; Heart protection wins) | Normal |
| | Developer: Save my pipeline list | Saves a zip of the pipelines your play built into Downloads ([send your pipeline list](reporting-and-contributing.md#send-your-pipeline-list)) | |
| | Developer: Frame pacing | Off, On | Off; a quality preset turns it on |
| | Developer: Threaded rendering | Auto, On, Off (after a restart). Auto is On with 4 or more processor cores for the game, the recorder thread alone with fewer or when buffer pools have no mirrors, Off where it is not safe | Auto |
| | Developer: Descriptor reuse | Off, On (changes at once) | On |
| | Developer: Sampler cache | Off, On (changes at once) | Off |
| | Developer: Robust buffers | Auto, Off, On (after a restart) | Auto |
| | Developer: Present queue | Off, On (after a restart) | Off |
| | Developer: Skip Upscaler Wait | Off, On: the game starts its next frame while the upscaler finishes the last one (more FPS with an upscaler; best left on; does nothing on graphics cards without their own memory and on Intel GPUs; changes at once; `HOS_FRAME_SKIP_TAIL=0` turns it off for a run) | On |
| | Developer: Game queue priority | Off, Low (after a restart). Low asks a low GPU priority for the game's own work with NVIDIA's driver on Windows and frame generation at 2x or more at the start: its frames can be more even, but the game is much slower while another program uses the GPU. Nothing is asked elsewhere | Off |
| | Developer: ASTC as RGBA8 | Off, On (after a restart) | Off |
| | Developer: Intel shader compiles | Auto, Side by side, One at a time (after a restart; Intel graphics on Windows only) | Auto |
| | Developer: Intel quick compute builds | Off, On (changes at once; Intel graphics on Windows only) | On |
| | Developer: Mod inspector corner line | Off, On: a line in the screen's corner, always shown: the mods' script time and their faults (the mod inspector, <kbd>F8</kbd>, is the Mods tab's) | Off |
| | Input recording: Record input | Records your input from the game's next update until you press it again: the controller, motion, the mouse camera, and the cheats' teleports and switches. The file goes in your folder, `recordings/`. For tests and bug reports | |
| | Input recording: Play recording | Opens a page: Stop playback while one plays, Last recording, then your recordings, newest first. your character is taken to a recording's age and map and put where it started; your controller does nothing for the game until it ends or you stop it, and the menu turns compact so you can watch | |
| | Input recording: Drift correction | Off, Every update, Every second, Every 5 s: how often a replay puts your character and the camera back on the recording while they are within 1 m of it | Every update |

The **Graphics** tab ends with links to its pages: **HDR**, **Post-processing**, **Detail**, **Accessibility** and
**GPU and memory**; each link shows what its page is set to. On the **Gameplay** tab, the menu's own size, theme and
languages are under **Interface**.

### The Debug tab

The **Debug** tab is for testing. Its **Cheats** page has **Enable cheats**; turned on, it shows
the cheats: flight through walls, a free camera, teleport, the time of day, the inventory and others. Turning cheats on
also turns **Autosave** off. Cheats that mods bring are on their pages of the Mods tab. The tab's **Developer** page
holds workarounds to try when a helper asks you to, and its **FPS counter** rows show your frame rate.

## About some settings

- **Colour vision:** in **Graphics → Accessibility**, choose **Off**, **Protan (red-green)**,
  **Deutan (red-green)** or **Tritan (blue-yellow)**. The setting takes effect immediately and is remembered.
  It shifts colour differences while preserving brightness. The three modes are fixed presets and their
  usefulness varies by player and scene.

- **Quality preset** sets Render resolution, Window scaling filter, Sharpness, Frame pacing, Game speed, Profile and
  Shadow resolution for a card with that much memory. It leaves Frame generation as you chose it, and the Upscaler
  too, except that **Auto (this PC)** picks one. DLSS, FSR 4 and XeSS reach 100% only as DLAA or native AA, which a
  preset does not choose, so one that asks for 100% gives them 92%. A DLAA or native AA already chosen stays at full size
  on the presets other than **Auto (this PC)**, which picks the Upscaler itself.
  Changing most other rows yourself sets it to Custom.
- **Simulated turf** defaults to the **Game's** renderer, which uses the original turf shaders and buffers.
  Select **Longshot** to show the **Turf preset**, **Density**, **Reach**, and **Fade start** controls. Both renderers can
  be selected during play. The first switch may pause briefly as the turf shaders are prepared.
  **Density** sets how many blades a full-size patch can hold. Low uses Density 30, Reach 20, and Fade start 0%.
  Default uses 55, 41, and 0%. High uses 150, 50, and 20%. Max uses 150, 100, and 43%. Off sets Density to 0 and keeps
  Reach and Fade start. Selecting Game's keeps your Longshot settings for later.
  **Reach** sets how far from your character the turf extends. **Fade start** sets where turf begins to thin, from 0% to 43% of Reach.
  The taper reaches zero at Reach.
  The fade can steepen by itself where the GPU would otherwise run out of room. **Grass distance** controls the short
  decorative blades separately.
- **Auto (this PC)** chooses for the PC it runs on: the memory tier from the card's video memory (Minimum on an
  integrated GPU, a Steam Deck or a card without mesh shaders), DLSS on an NVIDIA RTX card or FSR 4 on an AMD RDNA 4 card (RX 9000)
  where the build has them. In the first minute of play it lowers the Render resolution a step while frames are missed
  with the GPU busy, or raises it while the cap holds with the GPU under half busy: at most two steps. It chooses again
  when the card or the screen changes; `longshot_log.txt`'s `Auto (this PC)` lines say what it chose and why.
- **The scaling rows**, in the picture's order: **Output resolution** is the size of the whole frame, HUD included. The
  **Upscaler** fills it from the 3D, whose share is the **Render resolution**. **Off** is no upscaler at all, not even
  the game's own: the fastest choice and the roughest edges (only what **Anti-aliasing** gives them). For DLAA
  or an upscaler's native anti-aliasing, turn **Dynamic resolution** off and set **Render resolution** to 100%.
  **Sharpness** sharpens the 3D right after the Upscaler, before the HUD is drawn, so never the HUD, menus or movies.
  The **Window scaling filter** then scales the frame to your window. For the sharpest picture, set the Output
  resolution to your screen's size: the filter row then shows "Not needed (window = output)". NVIDIA DLSS, AMD FSR 4 and
  Intel XeSS need files of their makers' ([optional upscalers](advanced.md#optional-upscalers)); AMD FSR 3.1 is in every
  build.
  For a non-AI alternative to the game's own upscaler, choose **Off** on the Upscaler row and select a smaller Render
  resolution. This stretches the picture with a linear filter; its appearance and performance differ from the game's network.
  On many graphics cards that are not NVIDIA's, the Steam Deck's among them, the game's networks for 67% and 50% cannot
  run. The **Game's own** upscaler then enlarges the picture with AMD's FSR 1 in their place, which keeps edges cleaner
  than a plain stretch.
  **MAKO Scaler** also leaves the game's network out and works from one frame at a time: it enlarges it with a
  sharper filter than Off's and its own sharpening, set by **Sharpness** (50 to 80% is a good start). It adds no
  anti-aliasing of its own (only what **Anti-aliasing** gives smooths edges), so edges can shimmer, more at low Render resolutions
  and in generated frames. It works with HDR, Dynamic resolution and frame generation (FSR 3.1 FG or Built-in FG), and
  does not touch the HUD.
- **Aspect ratio** lists the shapes of your screen's resolutions, your monitor's own marked "(monitor's)", and **Output
  resolution** that shape's sizes, your screen's own marked "(native)". A size larger than your screen is drawn at that
  size and scaled down. For a size the menu doesn't offer, type it in **Custom output size** (`<width>x<height>`, each
  side a multiple of 8, from 640x360 up to 7680x2160's pixels, between 5:4 and 48:9); the menu says why it refuses one.
  For three 16:9 monitors, use `5760x1080` or `7680x1440` with a window that spans all three.
- **Visual FPS target** (shown when **Frame generation** is **Auto**) caps the rate Auto aims for (**Display Hz**,
  **60**, **72**, **90**, or **120**, never above the display's own refresh). Auto also steps its made-frame cap down
  automatically if the GPU or display pacing becomes overloaded and skips interpolation across sudden single-frame
  hitches.
- **Frame generation by** chooses who makes the extra frames: **DLSS FG** (NVIDIA DLSS Frame Generation, RTX 40 and
  newer, the default where it runs: up to 6x on an RTX 50, 2x on an RTX 40), **FSR 3.1 FG** (AMD's, on any GPU, the
  default elsewhere) or **Built-in FG**. In a Windows game built with NVIDIA Streamline, DLSS FG's frames at a fixed
  multiplier with NVIDIA DLSS or DLAA as the Upscaler are made and shown through it, at a more even interval; NVIDIA's loader has to be there before the game
  opens its window, so turning them on or off asks for a restart (named **Frame generation (Streamline)**). The choice
  then reads **DLSS FG (Streamline)** (the FPS counter, shorter, says DLSS FG). With V-Sync On or Auto, the frames shown are then held
  just under the screen's refresh, as NVIDIA's driver holds them with G-SYNC (116 FPS at 120 Hz), so at 2x on a 120 Hz
  screen the game renders 58 FPS, not 60, and on a 60 Hz screen 29.5, with low latency. With V-Sync Off they are not
  held: the game renders more frames, and the picture can tear. **Frame pacing** (Debug tab) shows those frames at an even interval: less
  stutter, up to a frame of delay. **Present queue** (Debug tab) can make them more even with V-Sync Off on some cards,
  but lost the GPU on others: if the game then crashes before you reach the menu, turn the row off for one start with
  [a `LONGSHOT_SET` line](advanced.md#switches-longshot_envtxt) (`system/developer:present_queue=false`). **Game queue priority** (Debug tab) at **Low** can make them
  more even too, with NVIDIA's driver on Windows, but the game then slows down a lot while another program (a video, a
  stream, another game) uses the GPU; with it at Low, turning Frame generation on or off waits for the next start, except
  while NVIDIA Streamline makes DLSS FG's frames, where Fixed to Off changes at once.
- **DLSS FG through** chooses who runs DLSS FG's frames where both can: **Streamline** (the default) or **NGX**, NVIDIA's
  own library, as in a game without Streamline. The row shows only with Streamline's files and NGX's `nvngx_dlssg.dll`
  both in place, with Frame generation by at DLSS FG. A change applies after a restart (named **DLSS FG through**): until
  then, the one the game started with makes the frames, and the row's line says which makes them after it. At Frame
  generation's Auto, or with an Upscaler other than NVIDIA DLSS or DLAA, Streamline does not run, so the row is locked
  and its line says why. The log says which one runs: `vk: Streamline started for DLSS Frame Generation`, or `vk: Streamline: not
  started: the DLSS FG through setting chooses NVIDIA's NGX`. A game folder without NGX's `nvngx_dlssg.dll` uses Streamline
  even with NGX saved; and where NGX was chosen but does not make the frames, the row stays, so you can choose
  Streamline again.
- **Game frame rate cap** limits the frames the game renders: with a cap of 60 and Frame generation at 2x, the output
  reaches 120 FPS. A cap above 60 is experimental: the game keeps real time, but some cutscenes and bosses count frames
  and can misbehave. **Uncapped** renders as fast as the PC can; with V-Sync on, the display's refresh still holds it.
  Not every screen follows the cap. Menus (the title screen and file select, the pause menu, the game over screen and the
  menu) run at the display's refresh rate, whether that is above or below the cap. Movies play at 60. A loading
  screen runs at the cap, 60 at most.
  The 30 and 45 FPS caps keep the game at real-time speed, even when Game speed is Per frame.
- **V-Sync:** Auto is mailbox where the driver has it (no tearing, no wait), else On, or Off on Windows. On waits for
  each refresh; Off shows each frame at once and can tear.
- **HDR:** Expanded expands the game's SDR picture; Native is the game's own HDR, with the **HDR tone mapper** row.
  With PsychoV35 the game's scene is also drawn at higher precision, so skies and the sun's glow have no bands (with frame
  generation on, its frames keep them until its own 10-bit fix).
  On Windows, if the game stays SDR, the HDR row's help says why ([HDR stays SDR](common-issues.md#windows-hdr-is-on-but-the-game-stays-sdr)).
- **CRT filter** adds scanlines and a phosphor mask to the finished SDR picture, HUD included; **CRT lines** is its
  virtual line count. Native HDR leaves it out.
- **Anisotropic filtering** keeps the ground sharp at a slant; 16x costs little on most cards, and Game's is the
  console's own. **Shadow resolution** sets the sun's shadow maps: Auto picks by the card's memory (the game's 1600 up
  to 6 GB, High at 8 GB, Highest from 12 GB). Highest is 3072 pixels a side at 16:9, the game's own
  highest. On a picture wider than 16:9 the view covers more ground at the sides, so Highest grows with it (4512 at 21:9,
  5120 at 32:9) to keep the shadows as sharp as at 16:9. On Highest the nearest shadows shimmer less while the camera turns or
  you walk: the shadow map near your character stays put in the world instead of following the view. The steady fit is
  a little coarser than the game's own fit standing still, so below Highest the game's fit is kept.
- **Grass distance** sets how far the short grass blades reach: the starting forest's tufts and the moss on its stones. The game
  picks patches within 22 m of your character (30 m in the water region) and thins blades by distance from the camera, from 12 m to about
  20 m. 2x, 3x and 4x extend their radius and fades by that factor. Game's, the default, keeps the console's reach. The
  change applies at once.
  This row does not change the large-scale turf controlled by **Simulated turf**.
- **Volumetric Fog**, under **Graphics → Detail** below **Simulated turf**, controls the two environment-palette volumetric layers. **Game's** changes nothing. **Less close Fog** sets
  Ground scattering to 300% of each area's original value. **Clear Ground** and **Clear Sky** disable one complete layer, while
  **Fully clear** disables both. These named presets apply globally. **Custom** reveals the manual Ground and Sky
  sections and a **Use global settings** switch. With it on, one Custom profile applies everywhere; with it off, each
  visited area has its own Custom profile. Those profiles save automatically with the rest of the profile's settings.
  **Near density multiplier** and **Far density multiplier** scale each palette's effective values from x0.0 to x20.0 in 0.1 steps.
  At x1.0 they use the game's amount, and x0.0 removes that density. Neither
  density describes all visible haze. **Noise strength** scales each palette's cloud-like variation from 0.0% to 300.0% in 1.0 percentage-point steps; 0%
  makes that layer uniform, 100% retains the game's amount and 300% triples it. **Scattering strength** and
  **Emission attenuation** scale the area's original values from 0% to 500% in 10 percentage-point steps. At 100%
  they match the original palette, even when one Custom profile is shared across areas. Scattering preserves the palette's
  balance between haze and light shafts. Higher emission attenuation reduces the layer's glow. **Absorption** uses a
  0.0-to-3.0 scale in 0.1 steps. Higher values remove more light and can darken the entire scene. Each slider's **Game's** stop sits
  just left of zero and uses the palette's original value. The layer reset returns its controls to **Game's**.
  Older profiles keep their absolute Scattering strength and Emission attenuation until you adjust those sliders or
  reset their layer. The affected rows show **Previous value**, and changing a row switches that setting to percentages
  in the global profile or the current area's profile.
  Set **Layer enabled** to
  **Off** for complete removal of one layer. The master switch takes precedence and can remove gameplay fog such as the
  Lost Woods' black exits. Placed mist effects and local fog volumes are separate from these Ground and Sky controls.
  After starting the game, resource discovery can take a little while before Custom values first apply.
- **Ray tracing** (experimental; Graphics tab, Detail): ambient occlusion and sun shadows traced in place of the game's own, shadows
  from the lamps nearby (lanterns, torches, the fairy), which the game lights without any (their darkness is an estimate), light
  bounced into the shade on top of its baked light, and reflections of the scene where the game shows its environment map.
  The row shows only on a GPU with Vulkan ray queries (the graphics card's driver must offer them), and from NVIDIA only on
  an RTX card: on the others the driver traces in software. It sets the rows of the **Ray tracing settings** page at
  once: Low the ambient occlusion (Low) and the sun shadows, Medium adds global illumination and reflections, High every
  part; these levels are provisional until measured. It costs a lot of GPU time: ambient occlusion (Ultra), sun shadows,
  global illumination and reflections (Max roughness) together took the GPU from 9 ms to 17.4 ms a frame, about 8.5 ms more,
  at 4K with DLAA on an RTX 5090. All are Off by default and change at once. The first time global
  illumination or reflections are switched on, the game's lighting is patched in the background: it looks as before until
  that is done, a minute or so. **Ray-traced lantern lights** makes the lanterns' glowing bulbs, and flat surfaces the game draws
  glowing (windows, signs, panes), real lights that light and shadow their surroundings, on top of the game's baked glow; it goes
  through global illumination's light, so it needs that row on, and shows at night (by day the bulbs are out). With Ray-traced
  reflections on as well, the lights also give glossy surfaces (water, metal, polished floors) a highlight. Torches and
  campfires are not lights of this row yet.
- **GPU device** matters on a PC with more than one graphics card: Auto prefers a dedicated one. The card you choose is
  remembered as that card, not its place in the list.
- **Threaded rendering:** On draws the picture on threads of its own (a render thread and a recorder thread) while the
  game goes on to its next frame, for a higher frame rate on a processor with cores to spare; it can still show
  flashes. Auto counts the processor's cores for the game: both threads with 4 or more, the recorder thread alone with
  fewer, Off where it is not safe. On integrated GPUs (whose buffer pools are not mirrored by default), Auto keeps the
  render thread off and runs the recorder thread alone. The count is
  of the cores the game may run on: a launcher or tool that limits the game to some logical processors limits it too (two
  cores' four threads count as 2). Where the cores can't be read, it counts logical processors. It applies after a restart.
- **Robust buffers** drops a read past a buffer's end instead of stopping the GPU: Auto is on, on every card.
  **ASTC as RGBA8** is the [AMD texture workaround](common-issues.md#amd-blocky-textures-solid-rectangles-in-the-sky-or-dark-courtyard-surfaces).
  **Intel shader compiles** (Intel graphics on Windows): One at a time is the safe choice; Side by side builds faster
  on many cores but can crash in Intel's driver. Auto is side by side on the Arc B-series with driver 101.9154 or newer,
  and for the graphics pipelines the build prepares on every Intel GPU with driver 101.9175 or newer.
- **FPS counter** (Debug, after Cheats) has five levels: **FPS**; **Frame time** (with the 1% low, green at the cap's rate, amber under it,
  red under two thirds of it); **Graph** (the last 4 seconds, red marks over frames that took twice the cap's time);
  **Breakdown** (where each frame's time went: the game, the renderer, the waits); **Dev** (the renderer's own numbers,
  for bug reports). Its footer shows the version, CPU, GPU and driver, then the resolution the 3D was drawn at and what
  upscaled and anti-aliased it, as the last frame drew them. **FPS counter details** turns the Dev level's lines on or off
  and can show the footer at every level. The counter is the system mod *FPS counter*: turning it off in the Mods tab
  takes the counter and its rows away.
- **Game speed:** Per frame slows the game whenever it is below 60 fps; Real time keeps normal speed down to 15 fps.
- **Field of view** changes the gameplay camera's angle: 100% is the game's. Cutscenes, the HUD and movies keep theirs.
  It sets what the 16:9 part of the picture shows, so a value looks the same on every screen, and a wider or narrower
  screen adds to it. Lower it for a closer view.
- **Skip title screen** loads your most recent save at the start, once you have saved once. It presses A for you on the
  title screen, its file list and its Yes, each as soon as the game waits there; the game itself loads the save. Where
  the game does not tell its screens (another version of it, or none told by 45 s), it presses A every couple of
  seconds instead. With no save yet the title screen stays, so a new game can start. It waits while this menu is open.
  When the launcher starts the game on a save you picked, the game goes to that save the same way, whether this row
  is on or off, and the row stays as you set it. If that save is not there, the title screen's file list is left for
  you to choose from.
- **Game language** is saved with your other settings (`game_language` in your profile's `settings.toml`), read at the next start. An
  update keeps it, and so does a new version for that profile; the launcher's Game language on the Profiles page sets
  the same one. Until you choose one, the game is in the language its build was made in. **Menu language** is this
  menu's: its translations are machine-made, and corrections are welcome.
- **Bug report** saves what a report needs in a new folder ([what is in it](reporting-and-contributing.md#report-a-bug)).
- **Speaker layout:** Auto is 5.1 when the output device has 5.1 speakers, else stereo. Mono puts both channels in both
  ears. **Microphone** is what the game hears when its own microphone option is on; **Test microphone**
  shows its level.
- **Controller speaker** (a page on the Audio tab) plays chosen kinds of the game's sounds on a DualSense's own speaker:
  the companion's voice and flight, targeting, the instrument, pick-ups, items, fairies, the menus' sounds, the Stone of Agony,
  the low-health alarm, fishing and bottles, each Off, Controller only (no longer on the TV) or Controller + TV, with a
  volume for the speaker. **Controller sync** lines the two up: below 0 the TV's copy of the Controller + TV sounds waits
  for a controller that plays later, above 0 the controller waits for a TV that plays later. With headphones in the
  controller's jack, **Controller headphones** decides: All sound (as on the console) plays the whole game on them
  and the TV is silent, Controller sounds sends them only what would play on the speaker, Off leaves them out; they have
  their own volume. On a cable, while an instrument's sound plays on the speaker the vibration is at half, as the motors would shake it into
  crackling. With **DualSense HD Haptics** on, its taps play on the speaker together with these sounds; off, the speaker
  plays these sounds alone. On a USB cable (Windows), Windows must identify its sound card as belonging to the
  controller; the speaker is unavailable over the cable when the two cannot be matched. On Linux the card is found by its
  name: with several DualSense cards and Vibration off, none is chosen. Over Bluetooth the speaker works with **DualSense HD
  Haptics** on; headphones in the jack and a Controller sync above 0 are for the cable. Several DualSenses on the same
  kind of connection play the same sounds; with some on a cable and some on Bluetooth, the cabled ones do. The sounds are told apart by the archives of your own copy of the game, read at
  the start.
- **Mouse camera:** Native turns the camera with the mouse one to one, as in a PC game: the camera that follows your character,
  and also the aim (the bow, the slingshot, the hookshot, first person), the aim while locked on, the lock-on's own turn,
  riding the horse and the event and talk cameras you can turn. The aim starts at the pitch the view had. As the stick uses
  the mouse in the right stick's place (<kbd>-</kbd> and <kbd>=</kbd> change the sensitivity in game); Off leaves the
  mouse out. A controller's right stick keeps working beside either. **Mouse aim sensitivity** is how far the aims turn
  for a mouse movement, in percent of Mouse sensitivity: at 100% they turn as far as the camera does. While an input
  recording is made or played, the aims take the mouse as the stick, so a replay turns them as the recording did.
  **Disable camera centering** stops the game turning the camera toward your movement; with Mouse camera on Native it
  also keeps the aim's direction when you stop aiming, instead of swinging the camera back behind your character.
- **Camera speed** is how fast the right stick and the camera keys turn the camera, in percent of the game's own.
- **Stick dead zone:** how far a stick moves before it counts. Lower it for a precise stick, raise it for one that
  drifts.
- **Stick range:** how far a stick is pushed before the game counts it as fully tilted. Some controllers report a
  little less than the whole way on a full push, and your character rolls only from a full tilt, so they keep running
  instead.
  If that happens, lower it to 90%. 100%, the default, passes the stick on as the controller reports it.
- **Vibration:** Auto plays the best each controller can (a DualSense its voice coils, on a cable or over Bluetooth;
  an Xbox One or Series controller all four motors; a Switch Pro Controller its HD rumble; a Steam Controller (2026) its
  grips, still experimental; any other its two motors); Basic plays the two motors on every controller.
  **Test vibration** says what plays the controller you used last. **DualSense HD Haptics** (on) adds the DualSense's
  speaker and its L2/R2 to that: soft taps from the speaker, and a kick in a trigger you hold when something hits.
  **DualSense game-aware triggers** (on) makes R2 follow what your character holds on ZR: the bow and slingshot draw as you pull,
  the Hookshot has a notch to aim at, the Megaton Hammer is heavy and strikes, Din's Fire hums. It changes only what you
  feel, never what the game reads.
- **DualSense light bar and mic light** (on): the bar flashes red when your character is hit and breathes orange at one heart or
  less (after either it is blue); the microphone light breathes when the controller's battery is at 20 % or less.
- **Hookshot: squeeze to fire** and **Hookshot: let go to cancel** (both off) change how the Hookshot and Longshot on ZR
  work: squeezing an analog right trigger all the way fires without letting go; letting go of a held aim lowers it.
- **Touchpad opens Map and Pause** (off): the left half of a DualSense or DualShock 4 touchpad presses Minus, the right
  half Plus, and the touchpad no longer opens the menu.
- **Lift weak rumble** makes faint vibration easier to feel, and **Xbox direct rumble** (off) mixes the game's vibration
  straight onto an Xbox pad's four motors. On an Xbox console that row is what uses the triggers' motors: with it off
  the game's vibration plays on the two in the grips, and **Lift weak rumble** does nothing.
- **Motion** (a page on the Controls tab): the gyroscope aims where the game uses motion, with Switch Pro controllers,
  pads in Switch mode, DualSense and DualShock 4. With Steam Input on, also the Steam Controller (2026), the DualSense
  (and Edge) and the Steam Deck's own controls (Windows, Linux and SteamOS), whose motion Longshot reads beside Steam:
  Steam keeps your layout for the buttons and sticks, and Longshot turns the controller's gyro on even when that layout
  doesn't use it. With several of them on, the one whose buttons or sticks you used last aims. Set the pad down for a
  second if the aim creeps.
- **Walk mode** and **Walk speed:** while the Walk key is held (<kbd>Caps Lock</kbd> unless you change it), the movement
  keys tilt the stick only Walk speed of the way. With Toggle, one press walks and the next runs.
- **Sprint** (Controls tab, off by default): your character runs the game's own run, the one after a roll, without the
  roll. By default (its **Sprint: Toggle** checkbox on the Keyboard and Controller pages on), press <kbd>Shift</kbd>, or
  on a controller press the left stick in, and run: the sprint lasts until you stop (a few frames standing still, or a
  second and a half after a press made standing still, to start moving), or until you attack, target with ZL, use an
  item, talk, swim, climb or ride, or press it again. A roll, a jump or a turn, a U-turn too, keeps it. Opening the menu
  or the game's pause, or switching to another window, does not end it: back in the game, you have the same second and
  a half to move on. With the Toggle checkbox off, hold <kbd>Shift</kbd> or the left stick pressed in while you move
  instead; let go and you move as before.
  Sprint never presses A: you run past people, signs and pots without talking, reading or picking up, and A rolls or acts
  as usual, sprinting or not. In a conversation or a cutscene the left stick's press is the game's again (it hides the
  text box) and starts no sprint. Sprint is disabled while the instrument is waiting for a note. Turning the row on moves <kbd>Shift</kbd> from B
  to Sprint (B goes to <kbd>V</kbd>, when no control has V) and the left stick's press from LS to Sprint; turning it off
  puts them back. Controls you rebound yourself are left alone, and the Keyboard and Controller pages' **Sprint** rows rebind it.

### Discord status

**Discord status** shows "Playing Longshot" with where your character is, their age, hearts, tokens and pieces of
heart, and the time played, while the Discord app runs on this PC. It is a built-in mod: its switch is its row on the
Mods tab (on unless you turn it off), and its settings are on the Gameplay tab's **Discord status** page:

- **Status text:** the status's two lines, a template (below).
- **Picture:** the large picture, by the name of an art asset in the Discord application (1 to 32 letters, digits, `_`
  and `-`), taken as written: not a link, not a template. Default: `longshot`.
- **Picture's text:** shown on hover, a template as the status text's, on one line: what follows `{break}` is left out.
- **Discord application id:** the application the status is shown as, its bold name and its art. Default: Longshot's.
- **Let mods set my Discord status** (off): other mods you allowed to may put their own lines in your status.

The template's fields: `{location}`, `{age}`, `{map}` (the game's own name for it), `{hearts}`, `{max_hearts}`,
`{rupees}`, `{skulltulas}`, `{heart_pieces}`, `{version}` (v4.0.0), `{build}` (nothing on a release), `{commit}` and
`{release}` (all of it, as the menu shows it). `{break}` starts the second line. `{location|...}` shows what is inside
only when there is a location, `{!location|...}` only when there is none (any field works, and they nest); an empty
field takes its brackets and spaces with it. Write a brace as `{{`. An empty status text shows only the picture and the
time.

## Controls

Use a controller, or the keyboard and mouse. On the keyboard, <kbd>W</kbd> <kbd>A</kbd> <kbd>S</kbd> <kbd>D</kbd> move
(hold <kbd>Caps Lock</kbd> to walk), the arrow keys (or <kbd>I</kbd> <kbd>J</kbd> <kbd>K</kbd> <kbd>L</kbd>) turn the
camera, and <kbd>E</kbd> is A (it selects **New Game** on the title screen).

The menu's **Controls** tab is in three sections. **General** applies to every way of playing: the **Controls**
page of bindings, Camera speed, camera centering and Sprint. **Controller** changes a controller only, such as its sticks,
vibration and Motion. **Keyboard + Mouse** changes those alone, such as Mouse camera and Walk speed, which is how far
the movement keys tilt the stick while you walk.

**Plus (the game's pause) is <kbd>Tab</kbd>**, and the pad's Start is Plus.

**Toggle HUD** starts unbound. Assign a key or controller input on the **Controls** page to hide or show the gameplay HUD
during the current session. The dungeon's small-key count follows the minimap's placement and visibility. The full map
stays available with its own small-key count and the Boss Key icon when owned. While assigned, the shortcut takes priority
over any gameplay action on the same key or button.

**Restart or quit** from the power button at the banner's right end, beside the version: click it, or press
<kbd>E</kbd> past the last tab (Right on the tab bar's last tab), then <kbd>Enter</kbd>; choose Restart or Quit, each
asked first.

**Change a binding** on the Controls tab's **Controls** page, then **Keyboard** or **Controller**: each control is a
row, its name, then its two keys (or its two gamepad inputs), then **Reset**. On the Keyboard page choose a key's box,
press <kbd>Enter</kbd> (or the bottom face button), then the new key; <kbd>Esc</kbd> cancels, and <kbd>Delete</kbd> on
a box puts that control's defaults back. On the Controller page each input is a list of the gamepad's inputs. **Reset**
restores that control's default gamepad and keyboard bindings and its Toggle's default (on for Sprint, off for the
buttons); it is disabled when the row already matches its defaults. **Reset to defaults** at the bottom of either page
restores all controls together. Both resets ask for confirmation. If a new binding is already in use, the menu names
the input and the affected control, and asks: Rebind removes the old assignment and applies the new one. A control's
**Toggle** checkbox, under its row, makes a Switch button stay held from one press to the next (off by default), and
Sprint run from a press until you stop or the next press instead of while held (on by default), when the Controls
tab's Sprint setting is On. The five note rows (the
instrument's notes) are unset until you bind them to inputs of your own.

**Mouse in the game's menus (Windows):** the title screen, the pause menu, the map and the save dialogs free the mouse.
Point at an entry and left-click to choose it (A), right-click to go back (B); a click on a button prompt at the bottom
right (Select, Back, Default Settings ...) presses its button; the wheel turns the pause menu's pages,
and the map screen's on Key Items or over its tabs, scrolls lists and zooms the map, and dragging pans the map.

**Item carousel (Windows):** while <kbd>Q</kbd> or <kbd>R</kbd> (L or R) is held, the wheel turns the row of items a
notch at a time, and moving the mouse leaves the choice where it is.

**Rumble:** a Switch Pro Controller plays the game's HD rumble as the console does (on Linux it needs Steam's
udev rules, the `steam-devices` package on most distributions). A third-party pad in Switch mode that turns it into
weak rumble or none gets the plain motor rumble with the line `HOS_HD_RUMBLE=0` in
[`longshot_env.txt`](advanced.md#switches-longshot_envtxt).

**Linux:** the DualSense's, Steam Controller's and Switch Pro's fine haptics need access to the controller itself, which
your distribution's `steam-devices` package gives (install it, then reconnect the controller). Without it the Controls
page says what plays instead.

**DualSense haptics:** a DualSense on a USB cable plays the game's own fine vibration on its voice coils, through
RenHDrum, which is built into the game. With **DualSense HD
Haptics** on (the default) its speaker taps and its triggers kick back too; turn it off for the voice coils alone.
With **DualSense game-aware triggers** (also on) R2 follows the item on ZR.

**The supported console's Pro Controller over USB or Bluetooth (Windows):** the game reads it itself, with its motion
sensor and rumble. Choose its own Layout preset for its buttons and icons; its Home button opens this menu (**Controller
menu button**). Close Steam and any bridge program first: only one program can have the controller. Over Bluetooth
(a PC with Bluetooth LE), hold its **SYNC** button, the small one beside the USB port, with the game running until its
lights move: the game pairs it with this PC, and from then on any button wakes it. Don't pair it in Windows' Bluetooth
settings, which can't use it. A controller paired with a console stays the console's until you hold SYNC.

**GameCube controllers through the official adapter (Windows):** the official Wii U / Switch adapter (WUP-028) works once
Windows uses the WinUSB driver for it, the same one Dolphin asks for: in [Zadig](https://zadig.akeo.ie/), choose
**Options → List All Devices**, pick **WUP-028**, choose **WinUSB** and press **Replace Driver**. Each controller in its
four ports is a pad of its own; A, B, X and Y are the game's A, B, X and Y, Start is Plus, Z is R, and the L and R
triggers are ZL and ZR. The controller has no L or Minus button: bind those to another input on the Controls page. A
wired controller rumbles when the adapter's second (grey) plug is in too. Close Dolphin or any program that reads the
adapter first: only one program can have it.

**NFC tags:** where the game asks for a figure's tag, the menu's **NFC** tab gives it one. The tags are dumps of tags you
own (`.bin`, or a Flipper Zero's `.nfc`) in `%LOCALAPPDATA%\Longshot\nfc` on Windows or `~/.local/share/longshot/nfc` on
Linux; the Longshot Launcher's NFC page adds and removes them. Choose one in **NFC tag** and press **Tap tag**. A real
tag held on that Pro Controller over USB is read too, and **Scan tag on controller** saves one. No tag is ever
written.

<details>
<summary>Writing the controls in your settings file yourself</summary>

With the game closed, your profile's `settings/settings.toml` keeps the controls you changed under `[lines]`:

```toml
[lines]
pad_a = "0"
key_a = "69,13"
```

`pad_<button>` is a gamepad input by position: 0 bottom face button, 1 right, 2 left, 3 top, 4 Select or Back, 5 Home,
6 Start, 7 and 8 the stick presses, 9 and 10 the shoulder buttons, 11 to 14 the D-pad (up, down, left, right), 15 and
16 the triggers, -1 none. `key_<button>` is one or two
[Windows key codes](https://learn.microsoft.com/windows/win32/inputdev/virtual-key-codes) in decimal (69 is
<kbd>E</kbd>, 13 <kbd>Enter</kbd>), 0 none; the mouse's buttons are 1 (left), 2 (right), 4 (middle), 5 and 6 (side
buttons). The buttons are `a` `b` `x` `y` `l` `r` `zl` `zr` `plus` `minus` `ls` `rs` `left` `up` `right` `down`; for
keys only, the left stick's and the camera's directions and walking: `move_up` `move_down` `move_left` `move_right`
`cam_up` `cam_down` `cam_left` `cam_right` `walk`; and the five notes, which also take a `pad_` line:
`note_l` `note_r` `note_a` `note_y` `note_x`; and `sprint`, which takes both lines (none by default; the Sprint row
gives it Shift and the left stick's press). A button the file leaves out keeps its default. A `toggle_<button>` line set to 1 turns
that button's Toggle on (not for `plus`, `minus`, the stick directions, `walk` or the notes; `toggle_sprint` set to 0
holds Sprint instead, on by default).

</details>

## Change one thing at a time

When something looks or runs wrong, change a single setting and compare the same place in the game. To report a
performance problem, follow [Report slow performance](performance-report.md).
