// The About page's credits: the third-party parts Longshot ships, one a folder of third_party/ (each folder's
// PROVENANCE.md says where it comes from and its licence; tests/test_menu_credits.py keeps the two the same). Tracy is
// left out: only developer builds have it.
import type { SettingsHostUpscaler } from "longshot/settings-host";

export interface Credit {
  /** Its folder in third_party/. */
  readonly folder: string;
  readonly name: string;
  readonly licence: string;
  readonly url: string;
}

export const CREDITS: readonly Credit[] = [
  { folder: "crt_shaders", name: "libretro slang-shaders (CRT filters)", licence: "Public domain, MIT and GPL-2.0-or-later", url: "https://github.com/libretro/slang-shaders" },
  { folder: "fidelityfx", name: "AMD FidelityFX SDK, FSR API headers", licence: "MIT", url: "https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK" },
  { folder: "fidelityfx-sdk", name: "AMD FidelityFX SDK", licence: "MIT", url: "https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK" },
  { folder: "fonts", name: "Atkinson Hyperlegible Next and Libertinus (the menu's fonts)", licence: "SIL Open Font License 1.1", url: "https://github.com/googlefonts/atkinson-hyperlegible-next" },
  { folder: "kenney_input", name: "Kenney Input Prompts", licence: "CC0", url: "https://kenney.nl/assets/input-prompts" },
  { folder: "kenney_input_keyboard", name: "Kenney Input Prompts: Keyboard & Mouse", licence: "CC0", url: "https://kenney.nl/assets/input-prompts" },
  { folder: "mako", name: "MAKO (its spatial upscaler)", licence: "GPL-3.0-or-later", url: "https://github.com/eugeniosegala/MAKO" },
  { folder: "mesa-spirv-to-dxil", name: "Mesa's SPIR-V to DXIL compiler", licence: "MIT", url: "https://gitlab.freedesktop.org/mesa/mesa" },
  { folder: "openxr", name: "Khronos OpenXR headers", licence: "Apache-2.0 OR MIT", url: "https://github.com/KhronosGroup/OpenXR-SDK" },
  { folder: "opus", name: "libopus", licence: "BSD-3-Clause", url: "https://opus-codec.org" },
  { folder: "oxc-formatter", name: "oxc formatter", licence: "MIT", url: "https://github.com/oxc-project/oxc" },
  { folder: "oxc-runtime", name: "@oxc-project/runtime", licence: "MIT", url: "https://github.com/oxc-project/oxc" },
  { folder: "quickjs-ng", name: "QuickJS-ng", licence: "MIT", url: "https://github.com/quickjs-ng/quickjs" },
  { folder: "renhdrum", name: "RenHDrum", licence: "MIT OR Apache-2.0", url: "https://github.com/trzz1214/RenHDrum" },
  { folder: "reshade_fx", name: "ReShade FX", licence: "BSD-3-Clause", url: "https://github.com/crosire/reshade" },
  { folder: "sdl2", name: "SDL", licence: "zlib", url: "https://www.libsdl.org" },
  { folder: "shaderc", name: "shaderc, glslang and SPIRV-Tools (mods' screen effects)", licence: "Apache-2.0, BSD-3-Clause and MIT", url: "https://github.com/google/shaderc" },
  { folder: "stb", name: "stb_truetype and stb_rect_pack (as Dear ImGui ships them)", licence: "MIT and Public domain", url: "https://github.com/nothings/stb" },
  { folder: "stb_image", name: "stb_image", licence: "MIT", url: "https://github.com/nothings/stb" },
  { folder: "streamline", name: "NVIDIA Streamline headers", licence: "MIT", url: "https://github.com/NVIDIA-RTX/Streamline" },
  { folder: "xess", name: "Intel XeSS SR API headers", licence: "MIT", url: "https://github.com/intel/xess" },
  { folder: "zbic", name: "zbic", licence: "GPL-2.0", url: "https://github.com/kinnay/zbic" },
  { folder: "zstd", name: "zstd", licence: "BSD-3-Clause", url: "https://github.com/facebook/zstd" },
];

/** The vendors' marks the About page shows, each while its upscaler is the one in use (`settingsHost.state().upscaler`). */
export interface Mark {
  readonly upscaler: SettingsHostUpscaler;
  readonly line: string;
}

export const MARKS: readonly Mark[] = [
  { upscaler: "dlss", line: "NVIDIA DLSS. NVIDIA, the NVIDIA logo and DLSS are trademarks of NVIDIA Corporation." },
  { upscaler: "fsr", line: "AMD FidelityFX Super Resolution (FSR). AMD, FidelityFX and FSR are trademarks of Advanced Micro Devices, Inc." },
  { upscaler: "xess", line: "Intel XeSS. Intel and XeSS are trademarks of Intel Corporation." },
];
