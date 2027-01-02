// The menu's tests, on the fake game (Longshot.exe mod test game/mods/menu; cargo test -p modtool runs them too), its
// settings page hosted as the Insert menu hosts it (game.ui.host) and read from UI's trees (game.ui). The layout tests
// give the menu the rows the system mods declare (game.menu.systemSettings: their manifests, each row placed by its
// `place`) and check each tab and page the menu lays out against them: every row, heading and link, in the order
// laidOut gives (held to PLACED, the order the menu had when the layout named the rows), with its label and its input's
// kind, each section keeping a row on every PC, and each system mod's place naming a tab, section and anchor the menu
// has. The docs tests hold the settings page's table (docs/user/graphics-and-controls.md, game.menu.settingsTable) to
// the layout: a line for each row, in its order. The others check the values, the texts in the menu's language, the
// questions asked first (the renderer's restart question and the Output resolution preview's countdown, from its
// status), the Microphone level line, the bindings and what goes back to the game.

import { BIND, MENU_OWN, RESOLUTION_PERCENT, UPSCALER, askingOf, fitHelp, isFullScaleUpscaler, laidOut, pageLines,
  resolutionChoices, snapRenderResolution, swapOf, tabShown, upscalerEngines, upscalerLabels, valuesOf } from "../src/view.ts";
import { textsOf } from "../src/shared.ts";
import { PAGES, TABS } from "../src/layout.ts";
import type { Entry, Panel } from "../src/layout.ts";
import log from "longshot/log";

type Decl = { page: string; kind: string; key: string; label: string; opens: string; [k: string]: unknown };
type Game = any;
type Assert = any;
type Node = any;

const MENU = "system/menu";

// (each row's input kind as the menu draws it, when every row has the fake renderer's state: a slider is a Slider, with
//  its own value texts when they are not its numbers; a toggle, a button and a link are the kit's Pressables)
const INPUT: Record<string, string> = { toggle: "Pressable", choice: "Choice", slider: "Slider", button: "Pressable",
  link: "Pressable", text: "TextInput", keybind: "Keybind" };

/** A line of a tab or page as laid out: a row by its key, or the layout's own entry (a heading, a link, a line). */
type Line = string | Entry;

/** The menu's tabs and pages. */
const PANELS: readonly Panel[] = [...TABS, ...PAGES];

/** A tab's or page's lines as laidOut gives them from the system mods' rows (`decls`), in order: a row its key, a
 *  heading, link or line the layout's entry. */
function linesOf(decls: readonly Decl[], page: string): Line[] {
  const own = new Map(PANELS.flatMap((p) => p.entries.map((e) =>
    ["heading" in e ? `h:${p.key}:${e.heading}` : "link" in e ? `l:${e.link}` : `l:${e.own}`, e] as const)));
  return laidOut(decls as any, (x) => x, page).filter((d) => d.page === page && d.kind !== "tab" && d.kind !== "page")
    .map((d) => d.mod !== MENU_OWN ? d.key : own.get(d.kind === "heading" ? `h:${page}:${d.key}` : `l:${d.key}`)!);
}

/** The rows the game gives the menu: the system mods' declarations (game.menu.systemSettings, their manifests'), each
 *  given a range its kind has. Kept for the helpers below by the last test to read them, with each tab's and page's
 *  lines. */
let system: Decl[] = [];
let lines = new Map<string, Line[]>();
function menuDecls(game: Game): Decl[] {
  system = (game.menu.systemSettings() as Decl[])
    .map((d) => ({ ...d, lo: 0, hi: d.kind === "toggle" ? 1 : d.kind === "slider" ? 2 : 3, step: 1 }));
  lines = new Map(PANELS.map((p) => [p.key, linesOf(system, p.key)]));
  return system;
}

/** The row keys laid out on the tabs and pages (menuDecls's). */
const namedKeys = (): string[] => [...lines.values()].flat().filter((e): e is string => typeof e === "string");

/** A row's declaration by its key. */
const declOf = (key: string): Decl | undefined => system.find((d) => d.key === key);

/** A tab or page of the layout by its key, with its lines as laid out (menuDecls's). */
const panelOf = (key: string): { key: string; label: string; entries: readonly Line[] } => {
  const p = PANELS.find((x) => x.key === key)!;
  return { key: p.key, label: p.label, entries: lines.get(key) ?? [] };
};

/** The page's nodes, depth first (the hosted settings root's). */
const page = (game: Game): Node[] => game.ui.nodes("settings");

/** The focus keys of the menu's inputs as drawn, in the tree's order. */
function drawnKeys(game: Game): string[] {
  // (not the banner's power menu: the tab bar's, its own test; nor the sections' titles, nor the search over the page)
  return page(game).map((n) => n.props?.focusKey)
    .filter((k): k is string => typeof k === "string" && k !== "@power" && !k.startsWith("@section:")
      && !k.startsWith("@search"));
}

/** The page's texts, in order. */
const texts = (game: Game): string[] => page(game).filter((n) => n.kind === "Text").map((n) => n.text as string);

/** Whether `want` are among `all` in that order. */
function inOrder(all: readonly string[], want: readonly string[]): boolean {
  let at = 0;
  for (const t of all)
    if (at < want.length && t === want[at])
      at++;
  return at === want.length;
}

/** The controls of the keys alone (the stick's and the camera's directions, Walk), and those with no Toggle column
 *  (Plus, Minus and the rows past the Switch's buttons but Sprint): host_sys::bindings' has_pad and has_toggle. */
const KEYS_ONLY = /^bind_(move_|cam_|walk$)/;
const TOGGLE = /^bind_(a|b|x|y|ls|rs|l|r|zl|zr|left|up|right|down|sprint)$/;

/** The focus keys a row should have (a binding's by the host's rules for its control, on the Keyboard page (`bind`
 *  "keys") or the Controller page ("pad"): its inputs, its Reset, then its Toggle's checkbox under it). */
function keysOfRow(d: Decl, bind: "keys" | "pad" = "keys"): string[] {
  const key = d.key;
  if (d.kind === "binding") {
    if (bind === "pad" && KEYS_ONLY.test(key))
      return [];
    return [...(bind === "pad" ? [`${key}:pad${BIND.pad[0]}`, `${key}:pad${BIND.pad[1]}`]
      : [`${key}:key${BIND.keys[0]}`, `${key}:key${BIND.keys[1]}`, `${key}:reset`]),
      ...(TOGGLE.test(key) ? [`${key}:toggle`] : [])];
  }
  if (d.kind === "line")
    return [];
  return [key];
}

/** The Play recording page's rows: the host's recordings, none in the fake (its empty line shown instead). */
/** A choice a button picks from: no row of its own (its button's page lists it). */
const isPicked = (k: string) => system.some((d) => d.picks === k);

const isRecording = (k: string) => k === "stop_playback" || k === "last_recording" || /^recording_\d+$/.test(k);

/** The focus keys a tab or page of the layout should have, in its order: its rows (each one the renderer has), its
 *  links; the empty recordings line while the fake host has no recordings. */
function wantKeys(page: string): string[] {
  const out: string[] = [];
  // (the Keyboard and Controller pages: the Controls page's bindings and its Reset to defaults alone; the Controls
  //  page: the rest)
  const bind = page === "controls_keys" ? "keys" : page === "controls_pad" ? "pad" : undefined;
  const isBind = (e: Line) => typeof e === "string" && (e === "bindings_reset" || declOf(e)?.kind === "binding");
  for (const e of panelOf(bind ? "controls_page" : page).entries) {
    if (page === "controls_page" && isBind(e))
      continue;
    if (e === "restart" || e === "quit")
      continue;   // (the banner's power menu's)
    if (bind && (!isBind(e) || typeof e !== "string")) {
      continue;
    } else if (bind) {
      out.push(...keysOfRow(declOf(e)!, bind));
      continue;
    }
    if (typeof e === "string" && (isRecording(e) || isPicked(e) || e === "dlss5" || e === "dlss_fg_through" || e === "drs_min_scale")) {
      continue;   // (DLSS 5, DLSS FG through, and DRS minimum are hidden where they cannot run / on Game's own, as in the fake: their own tests)
    } else if (typeof e !== "string" && "own" in e && e.own === "no_recordings") {
      out.push(e.own);
    } else if (typeof e === "string") {
      const d = declOf(e);
      if (d)
        out.push(...keysOfRow(d));
    } else if ("link" in e && (!e.shownWith || e.whateverValue)) {   // (a link shown with a row on: its own test, DLSS 5's)
      out.push(e.link);
    }
  }
  return out;
}

/** The section titles a tab or page shows, in order: a heading with a row after it. */
function wantSections(page: string): string[] {
  const out: string[] = [];
  let pending: string | null = null;
  for (const e of panelOf(page).entries) {
    if (typeof e !== "string" && "heading" in e) {
      pending = e.label;
      continue;
    }
    const bindRow = page === "controls_page" && typeof e === "string"
      && (e === "bindings_reset" || declOf(e)?.kind === "binding");   // (on the Keyboard and Controller pages)
    if (pending && !bindRow && (typeof e !== "string" || declOf(e))) {
      out.push(pending);
      pending = null;
    }
  }
  return out;
}

/** The links of the layout: (the tab or page it is on, the link). */
function links(): { from: string; link: string; opens: string; label: string }[] {
  // (a link shown only with a row on, DLSS 5 settings: its own test)
  return PANELS.flatMap((p) => p.entries.flatMap((e) =>
    "link" in e && !e.shownWith ? [{ from: p.key, link: e.link, opens: e.opens, label: e.label }] : []));
}

/** The renderer's declarations given (a text a literal, or `{ key, vars }`: made from a format), the menu open on them. */
async function started(game: Game, decls: readonly Record<string, unknown>[]) {
  game.menu.declare(decls).open(true);
  game.ui.host(MENU);
  // (the declarations are read in a frame of their own, the page's rows the frame after: drawn by the third at most)
  await game.frames(2);
  // (the declarations read in a frame of their own: the page's rows and its drawing at the frames after)
  for (let f = 0; f < 30 && (shows(game, /^(Loading…|Chargement…)$/) || !game.ui.findAll({ kind: "Tabs" }).length); f++)
    await game.frames(1);
  await drawn(game);
}

/** Frames enough for a change the menu did not make (the renderer's own) to be pushed and drawn. */
const reread = (game: Game) => game.frames(3);

/** The layout's tab `key` shown (the menu opens on its first, Graphics). */
const showTabOf = (game: Game, key: string) => showTab(game, TABS.findIndex((t) => t.key === key));

async function showTab(game: Game, index: number) {
  game.ui.change(game.ui.find({ kind: "Tabs" }), index);
  await drawn(game);
}

/** Two frames, then more until the page is drawn whole: a big page takes a few frames (the reconciler renders 2 ms of
 *  a frame at most), done once two frames in a row commit nothing */
async function drawn(game: Game) {
  await game.frames(2);
  // (two frames in a row with no commit and nothing left to render: a page switched to reads its declarations in a
  //  frame of its own first, and a big page renders over a few flushes)
  let quiet = 0;
  for (let i = 0; i < 60 && quiet < 2; i++) {
    const c = game.ui.commits;
    await game.frames(1);
    quiet = game.ui.commits === c && !game.ui.pending ? quiet + 1 : 0;
  }
}

/** In the keys' mode, every control in a labelled row (a Box, at most three up, its first child a Text) lights that
 *  row as the focus walks down the page; with the pointer, no row is lit, the hovered control alone. */
async function rowsLight(game: any, assert: any, where: string, surface: string) {
  const byId = () => new Map(game.ui.nodes(surface).map((n: any) => [n.id, n]));
  const labelledRow = (id: number): number | null => {
    const m = byId();
    let at = (m.get(id) as any)?.parent;
    for (let d = 0; d < 3 && at; d++) {
      const n: any = m.get(at);
      if (!n)
        return null;
      const kids = n.children ?? [];
      if (n.kind === "Box" && kids.length >= 2 && kids.length <= 4 && kids[0]?.kind === "Text") {
        // (a row: its label on the control's line, not a section's title over it)
        const l = game.ui.layout(kids[0].id), c = game.ui.layout(id);
        const mid = l.y + l.height / 2;
        return mid >= c.y && mid <= c.y + c.height ? n.id : null;
      }
      at = n.parent;
    }
    return null;
  };
  let checked = 0;
  for (let i = 0; i < 40; i++) {
    game.ui.nav("down");
    await game.frames(1);
    const f = game.ui.focused().control;
    if (f === null)
      continue;
    const row = labelledRow(f);
    if (row !== null) {
      checked++;
      const m = byId();
      assert.ok(game.ui.litRow() !== null, `${where}: control ${f} (${(m.get(f) as any)?.kind} ${(m.get(f) as any)?.props?.focusKey}) in a labelled row ${row} (${JSON.stringify(((m.get(row) as any)?.children ?? []).map((c: any) => c.kind))}): the row lit; pointer ${game.ui.focused().pointer}`);
    }
  }
  const f0 = game.ui.focused().control;
  const any = f0 === null ? null : game.ui.nodes(surface).find((n: any) => n.id === f0);
  if (any) {
    game.ui.hover(any);
    await game.frames(1);
    assert.equal(game.ui.litRow(), null, `${where}: the pointer: no row lit`);
    game.ui.nav("down");
    await game.frames(1);
  }
  return checked;
}

/** A row's drawn input, by its focus key. */
const input = (game: Game, key: string): Node => game.ui.find({ focusKey: key });

/** Pressed (its confirm), and a frame for the mod to hear it and draw again. */
async function press(game: Game, key: string) {
  game.ui.activate(input(game, key));
  await drawn(game);
}

/** The focus walked down to a row. */
async function focusOn(game: Game, key: string) {
  for (let i = 0; i < 120 && game.ui.focused().control !== input(game, key).id; i++) {
    game.ui.nav("down");
    await game.frames(1);
  }
  if (game.ui.focused().control !== input(game, key).id)
    throw new Error(`the keys do not reach ${key}`);
}

/** A row's link opened as the player opens it: the focus on it, Enter. */
async function openLink(game: Game, key: string) {
  await focusOn(game, key);
  game.ui.nav("confirm");
  await drawn(game);
}

/** The focused control's focus key. */
const focusedKey = (game: Game): string | undefined => {
  const f = game.ui.focused().control;
  return page(game).find((n) => n.id === f)?.props?.focusKey;
};

/** The shown page's Scroll. */
const scrollOf = (game: Game): Node => game.ui.findAll({ kind: "Scroll" })[0]!;

/** A Section's title's key, by its label. */
const titleOf = (game: Game, label: string): Node => game.ui.find({ kind: "Pressable", label });

/** A text shown on the page. */
const shows = (game: Game, text: string | RegExp): boolean => page(game).some((n) => n.kind === "Text"
  && (typeof text === "string" ? n.text === text : text.test(n.text)));

/** The script's ceilings (ms): a frame of the open menu with a row that changed, and each frame as a tab or page is
 *  switched to (its rows read whole, then drawn: the reconciler renders 2 ms a frame at most, the batch's commit after
 *  it). The game's budget is 5 ms a callback.
 *
 *  How a ceiling is applied: game.scriptTime is the runtime's own count of the mod's script time each frame, on the
 *  OS's thread CPU clock (not the wall's: time the thread is not running is not counted). A cost is reduced from its
 *  samples first (steady: the median of STEADY_FRAMES frames; a start or a switch: the least of SAMPLES, each its most
 *  frame), then compared with `ceiling * game.cpuScale`. cpuScale (testing_game/cpu_ref.rs) is how much slower this
 *  PC runs a fixed piece of work now than the dev PC did quiet, when the ceilings were set (least of 9 runs, on the
 *  thread CPU clock, at least 1): a busy or slower PC raises it, so 2.95 ms passes 2.5 at a scale of 1.18 or more. The
 *  log line prints the scale, so a pass near the ceiling shows by how much it was scaled. */
const STEADY_MS = 1;
/** An idle frame's (the menu open, nothing changed): nothing is rendered or read, the script hardly runs. */
const IDLE_MS = 0.1;
/** A tab shown again, its most costly frame: its rows drawn a slice a frame (24 components a slice under the fake
 *  game; the game's own slice is 0.5 ms of CPU, so there a frame stays under 1 ms). */
const SWITCH_MS = 4.5;
/** A tab's first showing (a generation's), its most costly frame: its declarations read and laid out, its rows read,
 *  then drawn a slice a frame. The declarations' read (one native call) is the frame that costs most. */
const FIRST_MS = 5.5;
const START_MS = 8;
/** A tab made ready shown: all the script of it together, every frame of the switch (it was 12.3 ms for Graphics, drawn
 *  over 9 frames, before the tabs were kept drawn). */
const SHOW_MS = 2;

/** The most script CPU (ms) in the frames since `from` (an index of game.scriptTime's frames). */
function mostSince(game: Game, from: number): number {
  return Math.max(0, ...(game.scriptTime.frames as number[]).slice(from));
}

/** The middle of the frames' script CPU since `from`: a steady state's, one slow frame of a busy PC (paging, another
 *  job) left out, a real slowdown of every frame not. */
function medianSince(game: Game, from: number): number {
  const f = [...(game.scriptTime.frames as number[]).slice(from)].sort((a, b) => a - b);
  return f.length ? f[f.length >> 1] : 0;
}

/** Times measured again (the least kept): a cost is the code's at its least, what a busy PC adds is not (the first
 *  measure is a warm-up: the engine compiling the code, left out). A real 2x slowdown is 2x in every sample. */
const SAMPLES = 5;

/** The steady frames measured (their median kept): enough that a few slow ones of a busy PC move it little. */
const STEADY_FRAMES = 60;


// (the settings page's table, docs/user/graphics-and-controls.md: a line for each row of these tabs and the Controls
//  page, in the layout's order; the Debug tab's lines end it, unchecked here but for Damage taken)
const TABLE_PAGES = ["graphics", "graphics_hdr", "graphics_post", "graphics_detail", "graphics_accessibility",
  "graphics_gpu", "audio", "gameplay", "controls", "controls_page", "nfc"];
// (Restart and Quit are actions with no choice to list; the menu's own lines by their labels)
const ACTIONS = new Set(["Restart", "Quit"]);
const OWN_LABELS: Record<string, string> = { microphone_level: "Microphone level" };
// (the lines with no default: actions and the meter)
const NO_DEFAULT = new Set(["Motion", "Controller speaker", "Controls", "Keyboard", "Controller", "Discord status", "Bug report", "Tap tag", "Remove tag",
  "Scan tag on controller", "Rescan ReShade presets", "Microphone level"]);

/** The table's lines ([tab, option, choices, default]), up to the Debug tab's unless `debug`. */
function tableLines(game: Game, debug = false): string[][] {
  const lines = game.menu.settingsTable() as string[][];
  const at = lines.findIndex((c) => c[0] === "Debug");
  return debug || at < 0 ? lines : lines.slice(0, at);
}

/** The labels of a page's rows and links in the layout's order (the bindings' grid has lines of its own; a row no
 *  system mod declares, none). */
function tableRows(page: string, decls: ReadonlyMap<string, Decl>): string[] {
  const out: string[] = [];
  for (const e of panelOf(page).entries) {
    if (typeof e === "string") {
      const d = decls.get(e);
      if (d && d.kind !== "binding")
        out.push(d.label);
    } else if ("link" in e) {
      out.push(e.label);
    } else if ("own" in e) {
      out.push(OWN_LABELS[e.own] ?? e.own);
    }
  }
  return out;
}

/** Each tab's and page's lines as the menu laid them out from the system mods' rows when layout.ts named each row
 *  (the menu mod's commit before rows went by their places alone), and still: a row by its key, a heading "# key", a
 *  link "> key", one of the menu's own lines "= key". A row moved on purpose is moved here too. */
const PLACED: Record<string, readonly string[]> = {
  graphics: [
    "quality_preset", "# resolution", "ultrawide", "output_res", "custom_output_size", "handheld_profile", "dlss",
    "dlss_model", "fsr4_model", "dlss_pre_bloom", "game_aa", "dynamic_resolution", "drs_min_scale", "resolution", "sharpness", "dlss5",
    "> dlss5_settings", "# framegen", "frame_generation", "frame_generation_multiplier", "frame_generation_target",
    "frame_generation_by", "dlss_fg_through", "frame_rate_cap", "frame_rate_cap_custom", "nvidia_reflex", "amd_anti-lag_2", "# screen",
    "fullscreen",
    "fullscreen_monitor", "fullscreen_mode", "crt_filter", "crt_lines", "ultrawide_menus", "fill_title_screen", "hud_layout", "hud_health_x", "hud_health_y",
    "hud_health_scale", "hud_buttons_x", "hud_buttons_y", "hud_buttons_scale", "hud_minimap_x", "hud_minimap_y",
    "hud_minimap_scale", "reset_hud_placement", "vsync", "upscaling", "# more", "> graphics_hdr", "> graphics_post",
    "> graphics_detail", "> graphics_accessibility", "> graphics_gpu",
  ],
  // (the Graphics tab's other sections, a page each)
  graphics_hdr: [
    "hdr", "hdr_paper_white", "hdr_peak_brightness", "hdr_contrast", "hdr_tone_mapper",
  ],
  graphics_post: [
    "reshade_preset", "reshade_user_pick", "reshade_rescan",
  ],
  graphics_detail: [
    "anisotropic_filtering", "grass_distance", "shadow_resolution", "shadow_steady_fit", "tree_shadow_smoothing",
    "tree_shadow_radius", "character_shadow_bias", "sun_shadow_bias", "> sim_turf_settings", "> fog_settings", "ray_tracing_preset",
    "> ray_tracing_settings",
  ],
  graphics_accessibility: [
    "colour_vision",
  ],
  graphics_gpu: [
    "gpu_device", "headset", "texture_budget_mb", "target_pool_mb", "memory_mb", "ws_floor_mb",
  ],
  audio: [
    "volume", "mute_in_background", "output_device", "audio_output", "> controller_speaker", "microphone",
    "microphone_gain", "test_microphone", "= microphone_level",
  ],
  gameplay: [
    "game_speed", "fast_forward_trigger", "fast_forward_speed",
    "pause_in_background", "field_of_view", "text_speed", "text_size", "skip_title_screen", "save_autosaves",
    "area_name_banner", "skip_opening", "> discord_settings", "bug_report", "record_gameplay", "restart", "quit", "# interface",
    "menu_size", "compact_menu", "menu_theme", "game_language", "menu_language",
  ],
  controls: [
    "# general", "> controls_page", "camera_speed", "disable_camera_centering", "sprint", "# controller",
    "controller_in_background", "stick_dead_zone", "stick_range", "invert_camera_x", "invert_camera_y", "invert_aim_x",
    "invert_aim_y", "ocarina_controls", "vibration",
    "rumble_strength", "test_vibration", "dualsense_hd_haptics", "dualsense_hd_triggers", "dualsense_light_bar", "touchpad_map_pause", "hookshot_deep_fire", "hookshot_cancel", "> motion", "dualsense_crisp_notes", "rumble_low_boost", "xbox_rumble_direct", "xbox_rumble_detail", "xbox_rumble_accents", "xbox_trigger_mix",
    "controller_menu_button",
    "# keyboard_mouse", "keyboard", "mouse_camera", "mouse_sensitivity", "mouse_aim_sensitivity",
    "invert_mouse_vertical",
    "invert_mouse_horizontal", "walk_mode", "walk_speed", "menu_shortcut", "compact_menu_key", "command_palette_key",
  ],
  nfc: [
    "nfc_tag", "tap_tag", "remove_tag", "scan_tag",
  ],
  debug: [
    "> cheats", "fps_counter", "fps_counter_position", "fps_counter_size", "fps_counter_load", "benchmark", "> fps_details", "autosave:",
    "skip_cinematics", "> developer", "# input_recording", "record_input", "> play_recording", "drift_correction",
  ],
  developer: [
    "save_pipeline_list", "game_queue_priority", "frame_pacing", "threaded_rendering", "descriptor_reuse",
    "sampler_cache", "robust_buffers", "present_queue", "skip_upscaler_wait", "astc_as_rgba8", "intel_shader_compiles",
    "intel_quick_compute_builds", "overlay", "pause_menu_button",
  ],
  // (the cheats, on Debug's Cheats page, grouped; the inventory's pages after it)
  cheats: [
    "debug_tools", "> inventory", "# link", "heart_protection", "damage_taken", "invincible", "movement_speed", "switch_age",
    "# movement", "no-clip_flight", "double-tap_to_fly", "free_camera", "mark_position", "return_to_mark", "# world", "set_time",
    "clock_hour", "teleport", "teleport_to",
  ],
  inventory: [
    "> inv_equipment", "> inv_items", "> inv_masks", "> inv_upgrades", "> inv_quest",
  ],
  inv_equipment: [
    "# swords", "inv_kokiri_sword", "inv_master_sword", "inv_giants_knife", "inv_biggorons_sword", "# shields",
    "inv_deku_shield", "inv_hylian_shield", "inv_mirror_shield", "# outfit", "inv_goron_tunic",
    "inv_zora_tunic", "inv_iron_boots", "inv_hover_boots",
  ],
  inv_items: [
    "# ammunition", "inv_deku_sticks", "inv_deku_nuts", "inv_bombs", "inv_bombchus", "inv_deku_seeds",
    "inv_arrows", "inv_magic_beans", "# tools", "inv_slingshot", "inv_bow", "inv_hookshot", "inv_boomerang",
    "inv_hammer", "inv_lens_of_truth", "inv_ocarina", "inv_empty_bottles", "inv_letter", "# magic",
    "inv_fire_arrow", "inv_ice_arrow", "inv_light_arrow", "inv_dins_fire", "inv_farores_wind",
    "inv_nayrus_love",
  ],
  inv_masks: [
    "inv_mask_keaton", "inv_mask_skull", "inv_mask_spooky", "inv_mask_bunny", "inv_mask_goron", "inv_mask_zora",
    "inv_mask_gerudo", "inv_mask_truth",
  ],
  inv_upgrades: [
    "inv_gauntlets", "inv_scale", "inv_wallet", "inv_rupees", "inv_quiver", "inv_bullet_bag", "inv_bomb_bag", "inv_stick_bag",
    "inv_nut_bag", "inv_magic_meter", "inv_double_defense",
  ],
  inv_quest: [
    "# stones_medallions", "inv_stone_forest", "inv_stone_fire", "inv_stone_water", "inv_medal_forest",
    "inv_medal_fire", "inv_medal_water", "inv_medal_shadow", "inv_medal_spirit", "inv_medal_light", "# songs",
    "inv_song_lullaby", "inv_song_eponasong", "inv_song_sariasong", "inv_song_sunsong",
    "inv_song_timesong", "inv_song_stormsong", "inv_song_forestminuet", "inv_song_firebolero",
    "inv_song_waterserenade", "inv_song_shadownocturne", "inv_song_spiritrequiem", "inv_song_lightprelude",
    "# other", "inv_stone_of_agony", "inv_gerudos_card", "inv_skulltula_tokens",
  ],
  motion: [
    "motion_controls", "motion_sensitivity_x", "motion_sensitivity_y", "invert_motion_x", "invert_motion_y",
    "motion_deadzone",
  ],
  controller_speaker: [
    "pad_speaker_volume", "pad_speaker_sync", "pad_speaker_headphones", "pad_speaker_headphone_volume",
    "pad_speaker_navi_voice", "pad_speaker_navi_sound", "pad_speaker_target", "pad_speaker_ocarina",
    "pad_speaker_pickup", "pad_speaker_item", "pad_speaker_fairy", "pad_speaker_ui", "pad_speaker_agony",
    "pad_speaker_low_health", "pad_speaker_fishing", "pad_speaker_bottle",
  ],
  fps_details: [
    "version_and_hardware_at_every_level", "vram_line", "textures_line", "draws_line", "dispatches_line",
    "render_passes_line", "draws_skipped_line", "texture_uploads_line", "pipelines_built_line", "gpu_slot_waits_line",
    "queue_submits_line", "write-backs_line", "cpu_and_gpu_lines", "render_lines",
  ],
  dlss5_settings: [
    "dlss5_preset", "dlss5_resolution", "dlss5_detail", "dlss5_colour", "dlss5_style", "dlss5_strengths",
    "dlss5_intensity", "dlss5_local_structure", "dlss5_local_tone", "dlss5_skin", "dlss5_auto_mask",
    "dlss5_highlight", "dlss5_model",
  ],
  recordings: [
    "stop_playback", "last_recording", "= no_recordings",
  ],
  sim_turf_settings: [
    "sim_turf_actor_renderer", "sim_turf_actor_preset", "sim_turf_actor_blades", "sim_turf_actor_reach",
    "sim_turf_actor_fade_start",
  ],
  fog_settings: [
    "fog_volumetric_off", "fog_preset", "fog_use_global_settings", "# fog_ground",
    "fog_ground_enabled", "fog_ground_near_density", "fog_ground_far_density", "fog_ground_noise",
    "fog_ground_scattering_percent", "fog_ground_absorption", "fog_ground_emission_percent", "fog_reset_ground", "# fog_sky",
    "fog_sky_enabled", "fog_sky_near_density", "fog_sky_far_density", "fog_sky_noise",
    "fog_sky_scattering_percent", "fog_sky_absorption", "fog_sky_emission_percent", "fog_reset_sky",
  ],
  ray_tracing_settings: [
    "rt_ambient_occlusion", "rt_sun_shadows", "rt_lamp_shadows", "rt_global_illumination", "rt_lantern_lights",
    "rt_reflections", "rt_reflections_roughness",
  ],
  discord_settings: [
    "text", "image", "imageText", "appId", "modsMaySet",
  ],
  controls_page: [
    "layout_preset", "button_prompts", "> controls_keys", "> controls_pad", "# bindings", "bind_a", "bind_b", "bind_x", "bind_y", "bind_l", "bind_r",
    "bind_zl", "bind_zr", "bind_plus", "bind_minus", "bind_ls", "bind_rs", "bind_up", "bind_down", "bind_left",
    "bind_right", "bind_move_up", "bind_move_down", "bind_move_left", "bind_move_right", "bind_cam_up",
    "bind_cam_down", "bind_cam_left", "bind_cam_right", "bind_walk", "bind_sprint", "bind_note_l", "bind_note_r",
    "bind_note_a", "bind_note_y", "bind_note_x", "bind_toggle_hud", "bindings_reset",
  ],
};

/** A laid-out line as PLACED writes it. */
const tagOf = (e: Line): string => typeof e === "string" ? e : "heading" in e ? `# ${e.heading}` : "link" in e
  ? `> ${e.link}` : `= ${e.own}`;

/** A Mods tab for the search: a player's mod with settings, permissions, a key, a command and a HUD root; cheats of a
 *  folder that is a mod and of one that is not; and two of Longshot's own. */
const FOUND = {
  mods: [
    { id: "system/core", name: "Longshot core", system: true, required: true,
      page: { permissions: [{ name: "ui.settings" }] } },
    // (the fake game declares the menu's rows as system/menu-test's: the mod whose settings they are)
    { id: "system/menu-test", name: "HDR", system: true,
      page: { settings: [{ key: "hdr_paper_white", label: "HDR paper white", kind: "slider", lo: 80, hi: 400,
        default: 200 }] } },
    { id: "local/plain-test", name: "Plain Test", page: { permissions: [{ name: "ui.settings" }], settings: [
      { key: "wobble", label: "Wobble amount", help: "How much it jiggles.", kind: "slider", hi: 10 },
      { key: "sparkle", label: "Sparkles", kind: "toggle" },
    ] } },
    { id: "local/codes", name: "Codes", cheatsFolder: "codes", page: null },
  ],
  cheats: [{ name: "Moon jump", folder: "codes" }, { name: "Loose rupees", folder: "other" }],
  keybinds: [{ modId: "local/plain-test", action: "spin", label: "Spin", key: "F6", setting: true }],
  commands: [{ modId: "local/plain-test", id: "spawn", label: "Spawn keese" }],
  hud: [{ modId: "local/plain-test", key: "meter", label: "Meter" }],
};

/** The system mods' settings that are no row of the menu, and why: each looked at when it is added. (A hidden setting,
 *  `hidden = true`, is none: the menu is never handed it, and its manifest refuses it a place.) */
const NOT_ROWS: Record<string, string> = {};
/** The kinds the menu has no input for when they have no place: a mod's keybind is rebound on the Mods tab's Keybinds
 *  page, every mod's together (a placed one, the Compact menu key, is a row of its own). */
const NOT_ROW_KINDS = new Set(["keybind"]);

export default {
  "layout: every tab draws its rows, headings and links in the menu's own order, each with its label": async (game: Game,
    assert: Assert) => {
    const decls = menuDecls(game);
    await started(game, decls);
    assert.deepEqual(game.ui.find({ kind: "Tabs" }).props.options, TABS.map((t) => t.label), "the layout's tabs");
    for (const [i, tab] of TABS.entries()) {
      await showTab(game, i);
      if (tab.key === "mods") {
        assert.equal(game.ui.findAll({ kind: "Slot", name: "mods" }).length, 1,
          "the Mods tab's body is the slot system/mods-tab fills");
        continue;
      }
      const own = tab.key === "debug" ? ["@about"] : [];   // (the menu mod's own About page, the Debug tab's last line)
      assert.deepEqual(drawnKeys(game), [...wantKeys(tab.key), ...own], `the ${tab.key} tab's inputs and their order: ${JSON.stringify(drawnKeys(game))}`);
      assert.ok(inOrder(texts(game), wantSections(tab.key)), `the ${tab.key} tab's sections`);
      for (const e of panelOf(tab.key).entries) {
        const d = typeof e === "string" ? declOf(e) : undefined;
        if (!d || !INPUT[d.kind] || isPicked(d.key) || d.key === "dlss5" || d.key === "dlss_fg_through" || d.key === "drs_min_scale"
          || d.key === "restart" || d.key === "quit")
          continue;   // (Restart and Quit: the banner's power menu's)
        const n = input(game, d.key);
        assert.equal(n.kind, INPUT[d.kind], `${d.key}'s input`);
        // (every input names its row: a button with a word of its own (Test microphone: Start test) shows the word, its
        //  label beside it)
        assert.equal(n.props.label, d.label, `${d.key}'s label`);
      }
      for (const l of links().filter((x) => x.from === tab.key))   // (its row's value after it, when it shows one)
        assert.ok(game.ui.text(input(game, l.link)).startsWith(l.label), `${l.link}: a link, its page's title`);
    }
  },

  "layout: each tab and page lays its rows out where they were (PLACED), each row by its place": async (game: Game,
    assert: Assert) => {
    menuDecls(game);
    for (const p of PANELS)
      assert.deepEqual(panelOf(p.key).entries.map(tagOf), PLACED[p.key] ?? [],
        `the ${p.key} ${TABS.includes(p) ? "tab" : "page"}`);
    assert.deepEqual(Object.keys(PLACED).filter((k) => !PANELS.some((p) => p.key === k)), [],
      "PLACED's tabs and pages");
  },

  "layout: every system mod's setting is a row on a tab or page, once, its place naming what the menu has": async (
    game: Game, assert: Assert) => {
    // (a setting with no place, or a place naming a tab, heading or anchor the menu has not, was nowhere or at a page's
    //  end: Discord's rows, four shadow tuning rows and the mod inspector's Corner line were missing that way)
    const decls = menuDecls(game);
    const named = namedKeys();
    assert.equal(new Set(named).size, named.length, "each key once");
    const on = new Map(PANELS.map((p) => [p.key, new Set(panelOf(p.key).entries.flatMap((e) =>
      typeof e === "string" ? [e] : "link" in e ? [e.link] : "own" in e ? [e.own] : []))]));
    for (const d of decls) {
      if (d.key in NOT_ROWS)
        continue;
      // (a row of a section a page holds (`from`), or placed by one there, is laid out on that page)
      const holder = PANELS.find((p) => p.from && p.from.tab === d.page && panelOf(p.key).entries.includes(d.key));
      const panel = holder ?? PANELS.find((p) => p.key === d.page);
      if (!panel || d.page === "mods") {
        assert.ok(false, `${d.mod}: ${d.key}'s place's tab ${JSON.stringify(d.page)} is no tab or page of the menu`);
        continue;
      }
      if (d.section && d.section !== holder?.from?.section)
        assert.ok(panel.entries.some((e) => "heading" in e && e.heading === d.section),
          `${d.mod}: ${d.key}'s section ${JSON.stringify(d.section)} is no heading of ${d.page}`);
      for (const anchor of [d.after, d.before])
        if (typeof anchor === "string")
          assert.ok(on.get(panel.key)?.has(anchor),
            `${d.mod}: ${d.key}'s anchor ${JSON.stringify(anchor)} is no row of ${panel.key}`);
      assert.ok(on.get(panel.key)?.has(d.key), `${d.mod}: ${d.key}: laid out on ${panel.key}`);
    }
    for (const u of game.menu.unplacedSettings() as { mod: string; key: string; kind: string }[])
      assert.ok(u.key in NOT_ROWS || NOT_ROW_KINDS.has(u.kind), `${u.mod}: ${u.key} has no place: no tab shows it`);
    for (const k of Object.keys(NOT_ROWS))
      assert.ok([...decls, ...game.menu.unplacedSettings()].some((d: { key: string }) => d.key === k),
        `NOT_ROWS: ${k} is no system mod's setting any more: take it off`);
    assert.ok(links().some((l) => l.link === "controls_page"), "the Controls page's link is controls_page");
  },

  "docs: the settings page's table has a line for each row of the tabs, in the layout's order": async (game: Game,
    assert: Assert) => {
    const decls = new Map(menuDecls(game).map((d) => [d.key, d]));
    const lines = tableLines(game);
    assert.ok(lines.length > 40, `the table read: ${lines.length} lines`);
    const listed = new Set(lines.map((c) => c[1]));
    const rows = TABLE_PAGES.flatMap((p) => tableRows(p, decls));
    assert.ok(rows.length > 40 && rows.includes("Quality preset"), "the layout's rows read");
    assert.deepEqual(rows.filter((r) => !listed.has(r) && !ACTIONS.has(r)), [], "rows with no line in the table");
    const shown = new Set(rows);
    assert.deepEqual(lines.map((c) => c[1]).filter((o) => !shown.has(o)), [], "lines for rows the menu no longer has");
    // (the Controls page's rows are listed among the Controls tab's)
    const page = new Set(tableRows("controls_page", decls));
    const order = TABLE_PAGES.filter((p) => p !== "controls_page").flatMap((p) => tableRows(p, decls))
      .filter((r) => !ACTIONS.has(r) && !page.has(r));
    assert.deepEqual(lines.map((c) => c[1]).filter((o) => !page.has(o)), order, "the layout's order");
    for (const c of lines) {
      assert.equal(c.length, 4, `${c[1]}: four cells`);
      assert.ok(c[2] && (c[3] || NO_DEFAULT.has(c[1])), `${c[1]}: its choices and its default`);
    }
  },

  "docs: Damage taken is listed on the Debug tab, where its mod places it": async (game: Game, assert: Assert) => {
    let tab = "";
    const found: string[][] = [];
    for (const c of tableLines(game, true)) {
      tab = c[0] || tab;
      if (c[1].includes("Damage taken"))
        found.push([tab, c[1], c[3]]);
    }
    assert.deepEqual(found, [["Debug", "Player: Damage taken", "Normal"]], "its line");
    const d = (game.menu.systemSettings() as Decl[]).find((x) => x.key === "damage_taken");
    assert.ok(d && d.page === "cheats" && (d.choices as string[]).includes("Normal"), "system/damage places it on Debug's Cheats page");
  },

  "layout: every section keeps a row on every PC": async (game: Game, assert: Assert) => {
    // (a row with needs, shownIf or choiceNeeds can be hidden, and one no mod declares is a mod's that may be off: a
    //  section of only such rows would show its title over nothing on a GPU without them)
    const decls = new Map(menuDecls(game).map((d) => [d.key, d]));
    const always = (k: string) => { const d = decls.get(k); return !!d && !d.needs && !d.shownIf && !d.choiceNeeds; };
    // (the Cheats page's and the inventory's rows all show with Enable cheats: a section of theirs with none shown is
    //  left out, as are the fog sections outside the Custom preset)
    for (const p of PANELS) {
      if (p.key === "cheats" || p.key.startsWith("inv_") || p.key === "fog_settings")
        continue;
      const entries = panelOf(p.key).entries;
      entries.forEach((e, i) => {
        if (typeof e === "string" || !("heading" in e))
          return;
        const end = entries.findIndex((x, j) => j > i && typeof x !== "string" && "heading" in x);
        const under = entries.slice(i + 1, end < 0 ? undefined : end);
        const rows = under.filter((x): x is string => typeof x === "string");
        // (links alone: More graphics settings, whose pages each have rows)
        assert.ok(rows.some(always) || (!rows.length && under.some((x) => typeof x !== "string" && "link" in x)),
          `${p.key}: the section ${e.label} has a row always shown`);
      });
    }
  },

  "layout: Volumetric Fog shows its layer rows and headings only in Custom": async (game: Game, assert: Assert) => {
    const decls = menuDecls(game);
    const page = "fog_settings";
    const placed = laidOut(decls as any, (x) => x, page);
    const visible = (custom: boolean) => pageLines(placed, page, (key) => ({
      value: key === "fog_preset" && custom ? 5 : 0,
      shown: custom || !declOf(key)?.shownIf,
      fixed: false, text: "", hint: "", locked: "",
    })).map((line) => "heading" in line ? `# ${line.heading.key}` : line.row.key);

    for (const key of PLACED.fog_settings.slice(2).filter((key) => !key.startsWith("#")))
      assert.equal(declOf(key)?.shownIf, "fog_preset", `${key} is conditional on the fog preset`);
    assert.deepEqual(visible(false), ["fog_volumetric_off", "fog_preset"]);
    assert.deepEqual(visible(true), PLACED.fog_settings);
  },

  "layout: Custom fog sliders step from Game's through zero to numeric overrides": async (game: Game, assert: Assert) => {
    // The fake host's systemSettings lists menu placement. Give its sliders their numeric declaration data.
    const decls = menuDecls(game).map((d) => {
      if (d.page !== "fog_settings" || d.kind !== "slider") return d;
      const density = d.key.endsWith("_density");
      const noise = d.key.endsWith("_noise");
      const absorption = d.key.endsWith("_absorption");
      const step = noise || absorption ? 1 : 10;
      const lo = absorption ? -11 : -step;
      return { ...d, lo, hi: density ? 2000 : noise ? 300 : absorption ? 30 : 500,
        step, default: lo, defaultText: "Game's", unit: density ? "x" : absorption ? undefined : "%" };
    });
    const sliders = decls.filter((d) => d.page === "fog_settings" && d.kind === "slider");
    assert.equal(sliders.length, 12);
    await started(game, decls);
    game.menu.setRow("fog_preset", { value: 5 }).setRow("fog_use_global_settings", { value: 1 });
    await showTabOf(game, "graphics");
    await openLink(game, "graphics_detail");
    await openLink(game, "fog_settings");

    for (const d of sliders) {
      const { kind, value } = input(game, d.key);
      assert.equal(kind, "Slider", `${d.key} renders a slider`);
      assert.equal(value, -d.step, `${d.key} starts one step to the left of zero`);
    }
    assert.ok(texts(game).filter((value) => value === "Game's").length >= sliders.length);

    // (the percentage rows' values have texts of their own, their textWhen's Previous value: each shown as the game
    // words it, its options' "0%", never a number without its "%")
    for (const [key, step, zero] of [["fog_ground_near_density", 10, "x0.0"], ["fog_ground_noise", 1, "0.0%"],
      ["fog_ground_scattering_percent", 10, "0%"], ["fog_ground_absorption", 1, "0.0"],
      ["fog_ground_emission_percent", 10, "0%"]] as const) {
      await focusOn(game, key);
      game.ui.nav("right");
      await drawn(game);
      assert.equal(input(game, key).value, 0, `one step on ${key} reaches zero`);
      assert.ok(texts(game).includes(zero), `the menu displays ${zero}`);
      game.ui.nav("right");
      await drawn(game);
      assert.equal(input(game, key).value, step, `a second step on ${key} sets ${step}`);
    }
  },

  "layout: old Custom fog overrides show their previous value": async (game: Game, assert: Assert) => {
    const legacy = ["fog_ground_scattering", "fog_ground_emission", "fog_sky_scattering", "fog_sky_emission"];
    const decls = menuDecls(game).map((d) => legacy.some((key) => d.key === `${key}_percent`)
      ? { ...d, lo: -10, hi: 500, step: 10, default: -10, defaultText: "Game's", unit: "%" } : d);
    // The old profile's hidden absolute settings are facts for the percentage rows' real textWhen rules.
    await started(game, [...decls, ...legacy.map((key) => ({ key, page: "", kind: "slider", label: key,
      lo: -1, hi: 50, step: 1, default: -1, hidden: true }))]);
    game.menu.setRow("fog_preset", { value: 5 }).setRow("fog_use_global_settings", { value: 1 });
    for (const key of legacy) game.menu.setRow(key, { value: 20 });
    await showTabOf(game, "graphics");
    await openLink(game, "graphics_detail");
    await openLink(game, "fog_settings");

    assert.equal(texts(game).filter((text) => text === "Previous value").length, 4);
    game.menu.setRow(legacy[0]!, { value: -1 });
    await reread(game);
    await drawn(game);
    assert.equal(texts(game).filter((text) => text === "Previous value").length, 3);
    game.menu.setRow(legacy[0]!, { value: 20 });
    await reread(game);
    await drawn(game);
    assert.equal(texts(game).filter((text) => text === "Previous value").length, 4);
    for (const [index, key] of legacy.entries()) {
      await focusOn(game, `${key}_percent`);
      game.ui.nav("right");
      await drawn(game);
      assert.equal(input(game, `${key}_percent`).value, 0);
      assert.equal(texts(game).filter((text) => text === "Previous value").length, 3 - index);
    }
  },

  "layout: a row goes where its place says": async (game: Game, assert: Assert) => {
    // (laidOut alone: before or after a row or link, several there by their order; at its section's end, by its order;
    //  no section the page's top; an anchor not on the page, or anchors in a loop, no anchor; a section the page has
    //  not, its end; a page the menu has not, nowhere)
    void game;
    const row = (page: string, key: string, place: Record<string, unknown> = {}) => ({ key, page, section: "",
      kind: "toggle", label: key, help: "", lo: 0, hi: 1, step: 1, default: 0, choices: [], opens: "", verb: "",
      confirm: "", unit: null, mod: "system/x", after: null, before: null, order: 0, flags: { restart: false,
        presetExempt: false, stopsAtEnds: false, wraps: false, commitOnRelease: false, hints: false, game: true,
        live: false }, ...place }) as any;
    const out = laidOut([
      row("controls", "invert_camera_y"),
      row("controls", "sprint", { before: "controls_page", order: 240 }),
      row("controls", "walk_mode", { before: "controls_page", order: 220 }),
      row("controls", "menu_shortcut", { after: "controls_page" }),
      row("controls", "loop_a", { after: "loop_b" }),
      row("controls", "loop_b", { after: "loop_a" }),
      row("graphics", "crt_filter", { section: "screen", order: 10 }),
      row("graphics", "vsync", { section: "screen" }),
      row("graphics", "crt_lines", { after: "crt_filter" }),
      row("graphics", "quality_preset"),
      row("graphics", "hdr", { section: "hdr" }),
      row("graphics", "late", { section: "no_such_heading" }),
      row("gameplay", "area_name_banner", { after: "no_such_row" }),
      row("gameplay", "fps_counter_size"),
      row("nowhere", "lost"),
    ], (x) => x);
    const keys = (page: string) => out.filter((d) => d.page === page).map((d) => d.key);
    assert.deepEqual(keys("controls"), ["invert_camera_y", "loop_a", "loop_b", "general", "walk_mode", "sprint",
      "controls_page", "menu_shortcut", "controller", "motion", "keyboard_mouse"],
      "before and after a link, each in its order; a loop at the top's end");
    assert.deepEqual(keys("graphics"), ["quality_preset", "resolution", "dlss5_settings", "framegen", "screen", "vsync",
      "crt_filter", "crt_lines", "more", "graphics_hdr", "graphics_post", "graphics_detail",
      "graphics_accessibility", "graphics_gpu", "late"],
      "the page's top, its sections' ends in order (the headings are the layout's), a row after a row");
    assert.deepEqual(keys("graphics_hdr"), ["hdr"], "a section a page holds: its rows on that page");
    assert.equal(out.find((d) => d.key === "crt_lines")?.section, "screen", "an anchored row in its anchor's section");
    assert.equal(out.find((d) => d.key === "late")?.section, "more", "a section the page has not: the page's end");
    assert.deepEqual(keys("gameplay"), ["area_name_banner", "fps_counter_size", "discord_settings", "interface"],
      "an anchor not on the page: none (Discord status's link, before Bug report, at the top's end by its order)");
    assert.ok(!out.some((d) => d.key === "lost"), "a page the menu has not: not shown");
    assert.deepEqual(out.filter((d) => d.kind === "tab").map((d) => d.key), TABS.map((t) => t.key), "the tabs first");
  },

  "cost: the Graphics tab's full rows, read again and redrawn, and each tab and page switched to, stay under the ceilings":
  { timeout: 20000, run: async (game: Game, assert: Assert) => {
    // (the system mods' rows and, as the area mods' settings add, 200 more on a page of their own: read at the start)
    const extra: Decl[] = Array.from({ length: 200 }, (_, i) => ({ page: "@areas", kind: i % 2 ? "toggle" : "choice",
      key: `area_${i}`, label: `Area setting ${i}`, opens: "", help: `What area setting ${i} does.`, lo: 0,
      hi: i % 2 ? 1 : 3, step: 1 }));
    const decls = [...menuDecls(game), ...extra];
    await started(game, decls);
    // (the start: the declarations read in a frame of their own, then the shown tab's rows. The first is the warm-up;
    //  the menu closed and opened again SAMPLES times, the least kept)
    const opens: number[] = [];
    for (let k = 0; k < SAMPLES; k++) {
      game.menu.open(false);
      await game.frames(2);
      const from = game.scriptTime.frames.length;
      game.menu.open(true);
      game.ui.host(MENU);
      await drawn(game);
      opens.push(mostSince(game, from));
    }
    const boot = Math.min(...opens);
    await showTab(game, 0);
    await game.frames(5);
    // (steady: one row changed each frame, pushed and drawn again)
    const toggle = decls.find((d) => d.page === "graphics" && d.kind === "toggle");
    assert.ok(toggle, "the Graphics tab has a toggle");
    game.menu.status({ micState: 0 });
    const steadyFrom = game.scriptTime.frames.length;
    for (let i = 0; i < STEADY_FRAMES; i++) {
      game.menu.setRow(toggle!.key, { value: i % 2 });
      await game.frames(1);
    }
    const steady = medianSince(game, steadyFrom);
    // (idle: the menu open on the same page, nothing changed)
    await game.frames(2);
    const idleFrom = game.scriptTime.frames.length;
    await game.frames(STEADY_FRAMES);
    const idle = medianSince(game, idleFrom);
    // (each tab switched to, first shown and shown again, then each page a link opens: read, then drawn)
    const tabs = TABS;
    let serial = 0;
    const fresh = () => [{ ...decls[0]!, label: `${decls[0]!.label} ${++serial}` }, ...decls.slice(1)];
    const switches: string[] = [];
    let switchMost = 0;
    const least = new Map<string, number>();
    const keep = (what: string, ms: number) => least.set(what, Math.min(least.get(what) ?? Infinity, ms));
    // (each tab first shown: declared again with a label changed, a new generation, so it is read and laid out anew;
    //  then shown again, laid out as before)
    const firsts = new Map<string, number>();
    for (let k = 0; k <= SAMPLES; k++) {   // (k 0: the warm-up, not kept)
      for (const [i, tab] of tabs.entries()) {
        await showTab(game, (i + 1) % tabs.length);   // (away, then to it)
        game.menu.declare(fresh());
        let from = game.scriptTime.frames.length;
        await showTab(game, i);
        await game.frames(2);
        if (k > 0)
          firsts.set(tab.key, Math.min(firsts.get(tab.key) ?? Infinity, mostSince(game, from)));
        await showTab(game, (i + 1) % tabs.length);
        from = game.scriptTime.frames.length;
        await showTab(game, i);
        await game.frames(2);
        if (k > 0)
          keep(tab.key, mostSince(game, from));
      }
    }
    for (const link of links()) {
      const tab = tabs.findIndex((t) => t.key === link.from);
      if (tab < 0)
        continue;
      for (let k = 0; k <= SAMPLES; k++) {
        await showTab(game, tab);
        const from = game.scriptTime.frames.length;
        await press(game, link.link);
        await game.frames(2);
        if (k > 0)
          keep(link.opens, mostSince(game, from));
        game.ui.activate(game.ui.find({ focusKey: "@back" }));
        await drawn(game);
      }
    }
    for (const [what, ms] of least) {
      switches.push(`${what} ${ms.toFixed(2)}`);
      switchMost = Math.max(switchMost, ms);
    }
    const firstMost = Math.max(0, ...firsts.values());
    const cpuScale = game.cpuScale;   // (measured now, beside the samples: one value for every ceiling)
    // (in the test's log, for the job's: the numbers whatever the outcome, and the scale the ceilings are multiplied by)
    log.info(`menu cost: start ${boot.toFixed(2)} ms at least of ${SAMPLES} (${opens.map((o) => o.toFixed(2)).join(", ")}) (ceiling ${START_MS}); steady ${steady.toFixed(2)} ms (median of ${STEADY_FRAMES}) (ceiling ${STEADY_MS}); idle ${idle.toFixed(3)} ms (ceiling ${IDLE_MS}); switched to: ${switches.join(", ")} `
      + `ms (ceiling ${SWITCH_MS}); first shown: ${[...firsts].map(([w, ms]) => `${w} ${ms.toFixed(2)}`).join(", ")} ms `
      + `(ceiling ${FIRST_MS}); each ceiling x${cpuScale.toFixed(2)} (cpuScale)`);
    // (a debug build's script engine is several times slower than the release's: the ceilings hold in an optimised one)
    if (!game.optimized)
      return;
    // (the start: the declarations' read and the first flush, which the game gives a start's longer budget)
    assert.ok(boot < START_MS * cpuScale, `the start's script CPU ${boot.toFixed(2)} ms, under ${(START_MS * cpuScale).toFixed(2)} ms`);
    assert.ok(steady < STEADY_MS * cpuScale, `a steady frame's script CPU ${steady.toFixed(2)} ms, under ${(STEADY_MS * cpuScale).toFixed(2)} ms`);
    assert.ok(idle < IDLE_MS * cpuScale, `an idle frame's script CPU ${idle.toFixed(3)} ms, under ${(IDLE_MS * cpuScale).toFixed(2)} ms`);
    assert.ok(firstMost < FIRST_MS * cpuScale, `a tab's first showing's script CPU ${firstMost.toFixed(2)} ms, under ${(FIRST_MS * cpuScale).toFixed(2)} ms`);
    assert.ok(switchMost < SWITCH_MS * cpuScale, `a switch's script CPU ${switchMost.toFixed(2)} ms, under ${(SWITCH_MS * cpuScale).toFixed(2)} ms`);
  } },

  "speed: a tab switched to is drawn whole in its first frame, its sections open or shut, at its first visit and after": {
    timeout: 60000, run: async (game: Game, assert: Assert) => {
    const decls = menuDecls(game);
    await started(game, decls);
    const all = () => page(game).map((n) => n.props?.focusKey).filter((k): k is string => typeof k === "string" && k !== "@power");
    /** Tab `i` switched to: the frames until it is the one shown, those after until it is whole, and the script's ms. */
    const measure = async (i: number) => {
      const from = game.scriptTime.frames.length;
      game.ui.change(game.ui.find({ kind: "Tabs" }), i);
      let wait = 0, first: string[] = [];
      const seen: string[][] = [];
      for (let f = 0, quiet = 0; f < 200 && quiet < 3; f++) {
        const c = game.ui.commits;
        await game.frames(1);
        quiet = game.ui.commits === c && !game.ui.pending ? quiet + 1 : 0;
        if (game.ui.find({ kind: "Tabs" }).props.selected !== i) {
          wait++;
          quiet = 0;
          continue;
        }
        if (!seen.length)
          first = all();
        seen.push(all());
      }
      const last = JSON.stringify(seen.at(-1));
      const whole = seen.findIndex((s) => JSON.stringify(s) === last);
      const ms = (game.scriptTime.frames as number[]).slice(from);
      return { wait: wait + 1, whole, rows: first.length, of: seen.at(-1)?.length ?? 0,
        ms: ms.reduce((a, b) => a + b, 0), most: Math.max(...ms) };
    };
    let serial = 0;
    const fresh = () => [{ ...decls[0]!, label: `${decls[0]!.label} ${++serial}` }, ...decls.slice(1)];
    const out: string[] = [];
    // (each switch's least, as the costs above, but measured again, SAMPLES times at most, only while one is over the
    //  limit; where it is drawn is asked of every one)
    const least = new Map<string, number>();
    const worst = () => Math.max(...least.values());
    for (let k = 0; k < SAMPLES && (k === 0 || worst() >= SHOW_MS * game.cpuScale); k++) {
      for (const shut of [false, true]) {
        for (const key of ["graphics", "controls", "gameplay", "debug"]) {
          const i = TABS.findIndex((t) => t.key === key);
          await showTab(game, i);
          const turn = (sections: readonly any[]) => {
            for (const n of sections)
              game.ui.activate(n);
            return sections.map((n) => n.props.focusKey);
          };
          const open = shut ? turn(page(game).filter((x) => x.props?.focusKey?.startsWith("@section:") && x.props.selected)) : [];
          await game.frames(30);
          await showTabOf(game, "nfc");
          game.menu.declare(fresh());   // (a new generation)
          await game.frames(60);
          const first = await measure(i);
          await showTabOf(game, "nfc");
          const again = await measure(i);
          for (const [what, m] of [["first", first], ["again", again]] as const) {
            assert.equal(m.wait, 1, `${key}, ${shut ? "shut" : "open"}, ${what}: shown at the next frame`);
            assert.equal(m.rows, m.of, `${key}, ${shut ? "shut" : "open"}, ${what}: whole in its first frame`);
            const name = `${key} ${shut ? "shut" : "open"} ${what}`;
            least.set(name, Math.min(least.get(name) ?? Infinity, m.ms));
            out.push(`${key} ${shut ? "shut" : "open"} ${what}: shown at frame ${m.wait} with ${m.rows}/${m.of}, whole ${m.whole} later, ${m.ms.toFixed(1)} ms (most ${m.most.toFixed(2)})`);
          }
          turn(page(game).filter((x) => open.includes(x.props?.focusKey)));   // (open again, for the next sample)
        }
      }
    }
    for (const l of out)
      log.info(`menu switch: ${l}`);
    log.info(`menu switch: ${page(game).length} nodes; x${game.cpuScale.toFixed(2)} (cpuScale)`);
    // (its script whole, every frame of the switch together)
    const scale = game.cpuScale;
    assert.ok(worst() < SHOW_MS * scale, `a switch's script ${worst().toFixed(2)} ms, under ${(SHOW_MS * scale).toFixed(2)} ms`);
  } },

  "every control ends inside the page's scroll, its right inset kept, with the scrollbar shown and hidden": async (
    game: Game, assert: Assert) => {
    await started(game, menuDecls(game));
    for (const mode of ["keys", "pointer"]) {
      if (mode === "pointer")
        game.ui.hover(game.ui.findAll({ kind: "Choice" })[0]!);
      else
        game.ui.nav("down");
      await game.frames(2);
      const scroll = game.ui.layout(game.ui.findAll({ kind: "Scroll" })[0]!);
      const right = scroll.x + scroll.width;
      for (const kind of ["Choice", "Slider", "TextInput", "Keybind", "Pressable"]) {
        for (const n of game.ui.findAll({ kind })) {
          const b = game.ui.layout(n);
          if (b.width <= 0 || b.y > scroll.y + scroll.height || b.y + b.height < scroll.y)
            continue;
          assert.ok(b.x + b.width <= right - 12, `${mode}: ${kind} ${String(n.props?.focusKey)} ends at ${b.x + b.width}, the scroll at ${right}`);
        }
      }
    }
  },

  "a held scroll, an open dropdown, the pointer moving and typing cost the script almost nothing a frame (the engine's)":
  async (game: Game, assert: Assert) => {
    await started(game, [...menuDecls(game),
      { page: "graphics", kind: "text", key: "cost_name", label: "Name", opens: "" }]);
    await game.frames(5);
    const cost: string[] = [];
    // (each one's least, as the costs above, but measured again, SAMPLES times at most, only while one is over the
    //  limit: its most costly frame is the script's every time, a busy PC's once)
    const least = new Map<string, number>();
    const worst = () => Math.max(...least.values());
    const measure = async (what: string, step: (f: number) => void, frames: number) => {
      const from = game.scriptTime.frames.length;
      for (let f = 0; f < frames; f++) {
        step(f);
        await game.frames(1);
      }
      const most = mostSince(game, from + 1), median = medianSince(game, from + 1);
      cost.push(`${what} ${median.toFixed(3)}/${most.toFixed(3)}`);
      least.set(what, Math.min(least.get(what) ?? Infinity, most));
    };
    for (let k = 0; k < SAMPLES && (k === 0 || worst() >= 2 * game.cpuScale); k++) {
      // (a dropdown open (the first Choice, in view at the top), its cursor moved)
      const choice = game.ui.findAll({ kind: "Choice" })[0];
      game.ui.click(choice);
      await game.frames(1);
      assert.ok(game.ui.dropdown(), "a dropdown open");
      await measure("dropdown", (f) => game.ui.nav(f % 2 ? "down" : "up"), 20);
      game.ui.nav("back");
      await game.frames(1);
      // (the D-pad held down the Graphics tab: the focus and the scroll move in the engine, no line is drawn again)
      await measure("held scroll", () => game.ui.nav("down"), 40);
      // (the pointer moving over the rows: hover is the engine's)
      const rows = game.ui.findAll({ kind: "Pressable" }).slice(0, 10);
      await measure("hover", (f) => game.ui.hover(rows[f % rows.length]), 20);
      // (typing into a text row: the engine's editor; the script hears only its submit)
      game.ui.click(input(game, "cost_name"));
      await game.frames(1);
      await measure("typing", () => game.ui.type("a"), 20);
      game.ui.nav("back");
      await game.frames(1);
      // (typing into the search, the results listed as it narrows: the script's, and held to the same. Up to it: it is
      //  the page's first thing, scrolled away with the rows)
      for (let i = 0; i < 120 && focusedKey(game) !== "@search"; i++) {
        game.ui.nav("up");
        await game.frames(1);
      }
      await game.frames(30);
      game.ui.click(input(game, "@search"));
      await game.frames(1);
      const words = "shadow";
      // (a letter a frame, then the pages read and made searchable one at a time while the results show; then a letter
      //  more, every page searched)
      // (and a long Mods tab: 40 mods of 8 settings each and a folder of 120 cheats)
      game.modsTab.put({
        mods: Array.from({ length: 40 }, (_, i) => ({ id: `local/cost-${i}`, name: `Cost mod ${i}`,
          page: { permissions: [{ name: "ui.settings" }], settings: Array.from({ length: 8 }, (_, k) => ({
            key: `s${k}`, label: `Setting ${k} of ${i}`, help: `What setting ${k} of cost mod ${i} does.`,
            kind: "toggle" })) } })),
        cheats: Array.from({ length: 120 }, (_, i) => ({ name: `Cheat ${i}`, folder: "many" })),
      });
      await game.frames(5);
      await measure("search", (f) => { if (f < words.length) game.ui.type(words[f]!); }, 240);
      assert.ok(drawnKeys(game).some((k) => k.startsWith("@result:")) && !shows(game, "Searching…"),
        `the search listed its results: ${drawnKeys(game)}`);
      await measure("narrowing", (f) => { if (f === 1) game.ui.type("s"); }, 10);
      game.ui.nav("back");
      await game.frames(1);
    }
    const cpuScale = game.cpuScale;
    log.info(`menu frame cost (median/most ms): ${cost.join(", ")}; x${cpuScale.toFixed(2)} (cpuScale)`);
    assert.ok(worst() < 2 * cpuScale, `every frame's script under ${(2 * cpuScale).toFixed(2)} ms: ${cost.join(", ")}`);
  },

  "layout: every page a link opens draws its rows under Back, and Back comes up again": async (game: Game,
    assert: Assert) => {
    await started(game, menuDecls(game));
    assert.ok(PAGES.length >= 6, "the menu's pages");
    for (const l of links()) {
      // (a page another page links (the Keyboard and Controller pages, the Controls page's): that page first)
      const via = links().find((x) => x.opens === l.from);
      const at = TABS.findIndex((t) => t.key === (via ? via.from : l.from));
      if (at < 0)
        continue;
      await showTab(game, at);
      if (via)
        await press(game, via.link);
      await press(game, l.link);
      const p = panelOf(l.opens);
      assert.ok(shows(game, p.label), `the page ${p.key}'s title`);
      assert.deepEqual(drawnKeys(game), ["@back", ...wantKeys(p.key)], `the page ${p.key}`);
      assert.ok(inOrder(texts(game), wantSections(p.key)), `the page ${p.key}'s sections`);
      await press(game, "@back");
      if (via)
        await press(game, "@back");   // (Back goes to the page that linked it, then to the tab)
      assert.equal(game.ui.findAll({ kind: "Tabs" }).length, 1, `Back from ${p.key}: the tabs again`);
    }
  },

  "DLSS 5: its settings link shows while DLSS 5 is shown and On, and opens its page, the preset at the top": async (
    game: Game, assert: Assert) => {
    // (main's gpu/vk/settings/dlss5.cpp rows, the graphics mod's settings now: DLSS 5 on the Graphics tab after Sharpness,
    // the rest on the DLSS 5 settings page; settings_host hides them where DLSS 5 cannot run, and locks the preset
    // while there is no Custom set and the strengths away from Applied)
    const decls = [
      { page: "graphics", kind: "choice", key: "dlss", label: "Upscaler", opens: "", default: 2,
        choices: ["Game's", "DLSS", "DLAA", "FSR 3.1", "FSR 4", "FSR 4 AA", "Off"] },
      { page: "graphics", kind: "slider", key: "sharpness", label: "Sharpness", opens: "", lo: 0, hi: 100, step: 10, unit: "%" },
      { page: "graphics", kind: "toggle", key: "dlss5", label: "DLSS 5", opens: "" },
      { page: "graphics", kind: "toggle", key: "vsync", label: "V-Sync", opens: "" },
      ...["dlss5_preset", "dlss5_resolution", "dlss5_detail", "dlss5_style", "dlss5_strengths", "dlss5_intensity",
        "dlss5_skin", "dlss5_model"]
        .map((key) => ({ page: "dlss5_settings", kind: /preset|style|strengths|model/.test(key) ? "choice" : "slider", key,
          label: key, opens: "", lo: 0, hi: 2, step: 1, choices: key === "dlss5_preset" ? ["Default", "Custom"] : [] })),
    ];
    await started(game, decls);
    const graphics = () => drawnKeys(game);
    assert.ok(inOrder(graphics(), ["sharpness", "dlss5", "vsync"]), "DLSS 5 after Sharpness");
    assert.ok(!graphics().includes("dlss5_settings"), "DLSS 5 Off: no link to its page");
    game.menu.setRow("dlss5", { value: 1 });
    await reread(game);
    assert.ok(inOrder(graphics(), ["dlss5", "dlss5_settings", "vsync"]), `On: its link right after it: ${graphics()}`);
    const link = game.ui.text(input(game, "dlss5_settings"));
    assert.ok(link.startsWith("DLSS 5 settings") && /(Default|Custom)$/.test(link),
      `a link, its page's title and its preset: ${link}`);
    game.menu.setRow("dlss5_preset", { value: 0, locked: "Change a row below to make your Custom set." });
    await press(game, "dlss5_settings");
    assert.ok(shows(game, "DLSS 5 settings"), "the page's title");
    // (the header: $space.5 between Back's button (44 wide) and the title, at both densities)
    for (const compact of [false, true]) {
      if (compact) {
        game.ui.nav("compact");
        await game.frames(8);
      }
      const back = game.ui.layout(game.ui.find({ focusKey: "@back" }));
      const title = game.ui.layout(game.ui.findAll({ kind: "Text" }).find((n) => n.text === "DLSS 5 settings")!);
      const gap = (title.x - (back.x + back.width)) / back.width;
      assert.ok(Math.abs(gap - 24 / 44) < 0.03 && Math.abs(title.y + title.height / 2 - (back.y + back.height / 2)) < 2,
        `compact ${compact}: Back, 24 apart, then the title on its line: ${JSON.stringify([back, title])}`);
    }
    game.ui.nav("compact");
    await game.frames(8);
    assert.deepEqual(drawnKeys(game), ["@back", "dlss5_preset", "dlss5_resolution",
      "dlss5_detail", "dlss5_style", "dlss5_strengths", "dlss5_intensity", "dlss5_skin", "dlss5_model"],
      "the preset first, the model last");
    assert.equal(input(game, "dlss5_preset").props.disabled, true, "no Custom set: the preset waits");
    assert.equal(input(game, "dlss5_intensity").props.disabled, true,
      `Model strengths away from Applied (the game's lock): the strengths wait: ${JSON.stringify(input(game, "dlss5_intensity").props)}`);
    assert.notEqual(input(game, "dlss5_detail").props.disabled, true);
    await press(game, "@back");
    game.menu.setRow("dlss5_strengths", { value: 2 });
    await reread(game);
    await press(game, "dlss5_settings");
    assert.notEqual(input(game, "dlss5_intensity").props.disabled, true, "at Applied: sent");
    await press(game, "@back");
    game.menu.setRow("dlss", { value: 6 });
    await reread(game);
    assert.ok(!graphics().includes("dlss5") && !graphics().includes("dlss5_settings"),
      "an Upscaler DLSS 5 does not run behind (Off): neither its row nor its link");
  },

  "Teleport: its row opens a page of one button a place, and a press there goes to that place": async (game: Game,
    assert: Assert) => {
    await started(game, menuDecls(game));
    await showTabOf(game, "debug");
    await press(game, "cheats");
    assert.ok(!drawnKeys(game).includes("teleport_to"), "the list of places is no row of its own");
    await press(game, "teleport");
    const keys = drawnKeys(game);
    assert.deepEqual(keys.slice(0, 3), ["@back", "teleport:0", "teleport:1"], "a button a place, in order");
    await press(game, "teleport:2");
    assert.deepEqual(game.menu.asked, ["set teleport_to 2", "press teleport"], "the place set, then Teleport pressed");
    await press(game, "@back");
    assert.ok(drawnKeys(game).includes("teleport"), "Back: the Cheats page and its row again");
  },

  "Inventory: the Cheats page's row opens its categories, a category's rows a checklist that sets them": async (
    game: Game, assert: Assert) => {
    await started(game, menuDecls(game));
    game.menu.setRow("debug_tools", { value: 1 });
    await showTabOf(game, "debug");
    await press(game, "cheats");
    await press(game, "inventory");
    assert.deepEqual(drawnKeys(game), ["@back", "inv_equipment", "inv_items", "inv_masks", "inv_upgrades",
      "inv_quest"], "a link a category");
    assert.ok(shows(game, "0 / 11"), `each with how many Link has, of how many: ${JSON.stringify(texts(game))}`);
    await press(game, "inv_equipment");
    assert.equal(input(game, "inv_kokiri_sword").kind, "Pressable", "a thing had or not: a checkbox");
    // (asked lists the test's own setRow too: what the mod asked is what comes after)
    const before = (game.menu.asked as string[]).length;
    await press(game, "inv_kokiri_sword");
    assert.deepEqual((game.menu.asked as string[]).slice(before), ["set inv_kokiri_sword 1"], "checked: given");
    await press(game, "@back");
    assert.ok(shows(game, "1 / 11"), "counted again");
    await press(game, "inv_upgrades");
    assert.equal(input(game, "inv_quiver").kind, "Choice", "a tiered thing: its level");
    await press(game, "@back");
    await press(game, "inv_items");
    assert.equal(input(game, "inv_bombs").kind, "Slider", "a countable thing: its count");
  },

  "Time of day: its row shows the hour of the choice it picks from, its page that hour checked": async (game: Game,
    assert: Assert) => {
    await started(game, menuDecls(game));
    game.menu.setRow("clock_hour", { value: 2 });
    await showTabOf(game, "debug");
    await press(game, "cheats");
    assert.ok(game.ui.text(input(game, "set_time")).includes("02:00"),
      `the hour on the row: ${game.ui.text(input(game, "set_time"))}`);
    await press(game, "set_time");
    assert.equal(focusedKey(game), "set_time:2", "the hour now focused as the list opens");
    const before = (game.menu.asked as string[]).length;
    await press(game, "set_time:3");
    assert.deepEqual((game.menu.asked as string[]).slice(before), ["set clock_hour 3", "press set_time"],
      "the hour set, then the button pressed");
  },

  "Graphics: its other sections are pages of their own, a link showing what the page holds": async (game: Game,
    assert: Assert) => {
    await started(game, menuDecls(game));
    game.menu.setRow("hdr", { value: 1 });
    await reread(game);
    assert.ok(!drawnKeys(game).includes("hdr") && !drawnKeys(game).includes("colour_vision"), "not on the tab");
    const link = game.ui.text(input(game, "graphics_hdr"));
    assert.ok(link.startsWith("HDR") && link.length > 3, `HDR's value on its link: ${link}`);
    await press(game, "graphics_hdr");
    assert.deepEqual(drawnKeys(game), ["@back", "hdr", "hdr_paper_white", "hdr_peak_brightness", "hdr_contrast",
      "hdr_tone_mapper"], "the HDR page's rows");
    await press(game, "@back");
    await press(game, "graphics_detail");
    await press(game, "sim_turf_settings");
    assert.ok(drawnKeys(game).includes("sim_turf_actor_renderer"), "a page under a page");
    await press(game, "@back");
    assert.ok(drawnKeys(game).includes("anisotropic_filtering"), "Back: the Detail page");
  },

  "search: finds a setting on any page by its name, and takes you to it": async (game: Game, assert: Assert) => {
    await started(game, menuDecls(game));
    assert.notEqual(focusedKey(game), "@search", "the menu's focus starts on a row, not the search");
    const type = async (text: string) => {
      game.ui.change(input(game, "@search"), text);
      // (the pages are read and made searchable one at a time, a few frames each, results listed from those done: every
      //  page's before they are looked at)
      await game.frames(300);
      await drawn(game);
    };
    const results = () => drawnKeys(game).filter((k) => k.startsWith("@result:")).map((k) => k.slice(8));
    await type("paper white");
    assert.equal(results()[0], "hdr_paper_white", `its name first, on a page of the Graphics tab: ${results()}`);
    await press(game, "@result:hdr_paper_white");
    assert.deepEqual(results(), [], "the results gone");
    assert.equal(focusedKey(game), "hdr_paper_white", "on its row, focused");
    assert.ok(drawnKeys(game).includes("@back"), "on the HDR page");
    // (a page under another tab, found from here by a word of its key)
    await type("frame pacing");
    assert.ok(results().includes("frame_pacing"), `under Debug's Developer page: ${results()}`);
    await press(game, "@result:frame_pacing");
    assert.equal(game.ui.find({ kind: "Tabs" }).props.selected, TABS.findIndex((x) => x.key === "debug"));
    assert.equal(focusedKey(game), "frame_pacing");
    await type("zzzz");
    assert.ok(shows(game, "Nothing matches."));
    game.ui.nav("back");
    await drawn(game);
    assert.equal(input(game, "@search").value, "", "Back: the search over");
    assert.ok(drawnKeys(game).includes("frame_pacing"), "and the page as it was");
  },

  "search: finds a choice by its options' names and hints, and a word with or without its hyphen": async (
    game: Game, assert: Assert) => {
    await started(game, menuDecls(game));
    const results = () => drawnKeys(game).filter((k) => k.startsWith("@result:")).map((k) => k.slice(8));
    const type = async (text: string) => {
      game.ui.change(input(game, "@search"), text);
      await game.frames(300);   // (every page read and made searchable)
      await drawn(game);
    };
    const upscaler = declOf("dlss")!;
    const only = (word: string, where: readonly string[]) => {
      assert.ok(where.some((t) => t.includes(word)), `${word} is the Upscaler's`);
      assert.ok(!upscaler.label.includes(word) && !String(upscaler.help).includes(word), `${word}: not its label or help`);
    };
    only("MAKO", upscaler.choices as string[]);
    await type("mako");
    assert.ok(results().includes("dlss"), `an option's name: ${results()}`);
    only("Qualcomm", upscaler.choiceHints as string[]);
    await type("qualcomm");
    assert.ok(results().includes("dlss"), `an option's hint: ${results()}`);
    await type("antialiasing");
    assert.ok(results().includes("dlss"), `written without the hyphen: ${results()}`);
  },

  "search: the field scrolls away with its page, and keeps the focus as results take the rows' place": async (
    game: Game, assert: Assert) => {
    await started(game, menuDecls(game));
    const field = () => input(game, "@search");
    // (a box's place is as laid out, before its Scroll's offset)
    const view = () => game.ui.layout(scrollOf(game));
    const bottom = () => game.ui.layout(field()).y + game.ui.layout(field()).height - game.ui.scroll(scrollOf(game)).offset;
    const out = () => bottom() <= view().y + 1;
    assert.ok(!out(), "at the top of the page, in view");
    for (let i = 0; i < 40; i++) {
      game.ui.nav("down");
      await game.frames(1);
    }
    await game.frames(30);   // (the scroll eases)
    assert.ok(out(), `scrolled away with the rows: ${bottom()} in ${JSON.stringify(view())}`);
    for (let i = 0; i < 90 && focusedKey(game) !== "@search"; i++) {
      game.ui.nav("up");
      await game.frames(1);
    }
    assert.equal(focusedKey(game), "@search", "Up reaches it again");
    await game.frames(30);
    assert.ok(!out(), "in view again");
    // (typed into with the keyboard, the results coming under it: the same control, still typed into)
    const id = field().id;
    game.ui.click(field());
    await game.frames(1);
    game.ui.type("v");
    // (the pages are searched a step a frame: the results come a few frames on)
    const found = async (key: string) => {
      for (let i = 0; i < 90 && !drawnKeys(game).some((k) => k.startsWith(key)); i++)
        await game.frames(1);
      await drawn(game);
    };
    await found("@result:");
    assert.ok(drawnKeys(game).some((k) => k.startsWith("@result:")), `results: ${drawnKeys(game)}`);
    assert.equal(game.ui.focused().control, id, "the field keeps the focus");
    game.ui.type("s");
    await found("@result:vsync");
    assert.equal(field().value, "vs", "and is still typed into");
    assert.ok(drawnKeys(game).includes("@result:vsync"), `V-Sync under the field: ${drawnKeys(game)}`);
    // (and with the on-screen keyboard, by the controller: the focus stays on the key pressed)
    game.ui.nav("back");
    game.ui.nav("back");
    await drawn(game);
    assert.equal(field().value, "", "the search over");
    for (let i = 0; i < 90 && focusedKey(game) !== "@search" && focusedKey(game) !== "@search:keys"; i++) {
      game.ui.nav("up");
      await game.frames(1);
    }
    if (focusedKey(game) === "@search")
      game.ui.nav("right");
    assert.equal(focusedKey(game), "@search:keys", "the keyboard's button");
    game.ui.nav("confirm");
    await drawn(game);
    game.ui.nav("down");
    const key = focusedKey(game);
    assert.ok(key !== undefined && key.startsWith("@search:key:"), `a key: ${key}`);
    game.ui.nav("confirm");
    await drawn(game);
    assert.equal(field().value.length, 1, "typed");
    assert.equal(focusedKey(game), key, "the focus stays on the key as the results come");
    game.ui.nav("confirm");
    await drawn(game);
    assert.equal(field().value.length, 2, "and again");
  },

  "search: the keyboard's button shows keys that type into it": async (game: Game, assert: Assert) => {
    await started(game, menuDecls(game));
    await press(game, "@search:keys");
    for (const c of ["v", "s", "y"])
      await press(game, `@search:key:${c}`);
    assert.equal(input(game, "@search").value, "vsy");
    await press(game, "@search:key:@delete");
    assert.equal(input(game, "@search").value, "vs");
    await drawn(game);
    assert.ok(drawnKeys(game).includes("@result:vsync"), `V-Sync found: ${drawnKeys(game)}`);
  },

  "search: finds mods and what they hold, and takes the Mods tab to each, its control focused": async (game: Game,
    assert: Assert) => {
    game.addMod("../mods-tab");
    game.modsTab.put(FOUND);
    await started(game, menuDecls(game));
    const modsTab = TABS.findIndex((x) => x.key === "mods");
    const results = () => drawnKeys(game).filter((k) => k.startsWith("@result:")).map((k) => k.slice(8));
    const type = async (text: string) => {
      // (from whichever tab is shown: its page's search)
      game.ui.change(input(game, "@search"), text);
      for (let i = 0; i < 400 && (shows(game, "Searching…") || i < 120); i++)
        await game.frames(1);
      await drawn(game);
    };
    const inTab = () => game.ui.nodes("slot");
    // (the control focused in the Mods tab, by its focus key: the tab's tree is its own)
    const focusedThere = () => inTab().find((n: Node) => n.id === game.ui.focused().control)?.props?.focusKey;
    // (chosen as the player chooses it: the focus on it, Enter; from Graphics unless `from` says otherwise)
    const go = async (query: string, result: string, from: string | null = "graphics") => {
      if (from)
        await showTabOf(game, from);
      await type(query);
      assert.ok(results().includes(result), `${query}: ${result} in ${JSON.stringify(results())}`);
      await focusOn(game, `@result:${result}`);
      game.ui.nav("confirm");
      await drawn(game);
      await game.frames(40);   // (the tab's page drawn, and its ask for the focus over)
      assert.equal(game.ui.find({ kind: "Tabs" }).props.selected, modsTab, `${query}: the Mods tab`);
      game.modsTab.edits();
    };
    const confirmed = async () => {
      game.ui.nav("confirm");
      await drawn(game);
      return game.modsTab.edits();
    };

    await type("plain test");
    assert.equal(results()[0], "@mods:mod:local/plain-test", `the mod first: ${results()}`);
    assert.ok(game.ui.text(input(game, "@result:@mods:mod:local/plain-test")).includes("Mods"), "its path");
    await go("local/plain", "@mods:mod:local/plain-test");   // (by its id)
    assert.equal(focusedThere(), "@switch", "its page, on its switch");
    assert.deepEqual(await confirmed(), ["switch local/plain-test off"]);

    await go("jiggles", "@mods:setting:local/plain-test:wobble");   // (by its help)
    assert.equal(focusedThere(), "@setting:wobble");
    await go("sparkl", "@mods:setting:local/plain-test:sparkle");
    assert.equal(focusedThere(), "@setting:sparkle");
    assert.deepEqual(await confirmed(), ["setting local/plain-test sparkle true"]);
    // (Back goes up the Mods tab, as from a page opened there)
    game.ui.nav("back");
    await drawn(game);
    assert.ok(inTab().some((n: Node) => n.props?.focusKey === "local/plain-test"), "Back: the list");

    await go("moon jump", "@mods:cheat:0");
    assert.equal(focusedThere(), "@cheat:0", "a cheat on its mod's page");
    assert.deepEqual(await confirmed(), ["cheat 0 on"]);
    await go("loose rupees", "@mods:cheat:1");
    assert.equal(focusedThere(), "@cheat:1", "a folder no mod's: on the list");

    await go("spawn keese", "@mods:command:local/plain-test:spawn");
    assert.equal(focusedThere(), "@command:0");
    assert.deepEqual(await confirmed(), ["command local/plain-test spawn null"]);
    await go("spin", "@mods:keybind:local/plain-test:spin");
    assert.equal(focusedThere(), "@keybind:0");
    await go("meter", "@mods:hud:local/plain-test:meter");
    assert.equal(focusedThere(), "@hud:0");
    await go("hud layout", "@mods:line:@hud");
    assert.equal(focusedThere(), "@hud", "the list's own line");
    await go("keybinds", "@mods:line:@keybinds");
    assert.equal(focusedThere(), "@keybinds");

    await go("permissions plain", "@mods:permissions:local/plain-test");
    assert.equal(focusedThere(), "@permissions");
    // (a required mod's switch cannot be pressed: the next thing that can)
    await go("longshot core", "@mods:mod:system/core");
    assert.equal(focusedThere(), "@permissions");

    // (a section the player shut is opened round the control)
    await go("wobble", "@mods:setting:local/plain-test:wobble");
    game.ui.activate(inTab().find((n: Node) => n.props?.focusKey === "@section:Settings"));
    await drawn(game);
    await go("wobble", "@mods:setting:local/plain-test:wobble");
    assert.equal(focusedThere(), "@setting:wobble", "the section opened");
    // (from the Mods tab itself, a page of it open; and the same result twice running)
    await go("wobble", "@mods:setting:local/plain-test:wobble", null);
    assert.equal(focusedThere(), "@setting:wobble");
    await go("wobble", "@mods:setting:local/plain-test:wobble", null);
    assert.equal(focusedThere(), "@setting:wobble");
    // (the search ended without choosing: the control it led to before does not take the focus again)
    await type("zzzz");
    assert.ok(shows(game, "Nothing matches."));
    game.ui.nav("back");
    await drawn(game);
    assert.equal(input(game, "@search").value, "", "Back: the search over");
    assert.ok(inTab().some((n: Node) => n.props?.focusKey === "@setting:wobble"), "and the page as it was");

    // (a setting that is a row of the menu is found as that row alone)
    await showTabOf(game, "graphics");
    await type("paper white");
    assert.ok(results().includes("hdr_paper_white"), `${results()}`);
    assert.ok(!results().includes("@mods:setting:system/menu-test:hdr_paper_white"), `once: ${results()}`);
  },

  "Ray tracing settings shows with the Ray tracing row at Off too, and opens its page": async (game: Game,
    assert: Assert) => {
    const decls = [
      { page: "graphics", section: "detail", kind: "choice", key: "ray_tracing_preset", label: "Ray tracing", opens: "",
        lo: 0, hi: 4, step: 1, choices: ["Off", "Low", "Medium", "High", "Custom"] },
      { page: "graphics", kind: "toggle", key: "vsync", label: "V-Sync", opens: "" },
      { page: "ray_tracing_settings", kind: "toggle", key: "rt_sun_shadows", label: "Ray-traced sun shadows", opens: "" },
    ];
    await started(game, decls);
    // (the Detail section is a page of its own, the Graphics tab's link to it)
    await press(game, "graphics_detail");
    assert.ok(inOrder(drawnKeys(game), ["ray_tracing_preset", "ray_tracing_settings"]),
      `Off: its link after it all the same: ${drawnKeys(game)}`);
    await press(game, "ray_tracing_settings");
    assert.ok(shows(game, "Ray tracing settings"), "the page's title");
    assert.ok(drawnKeys(game).includes("rt_sun_shadows"), "the page's rows");
  },

  "the Play recording page says none yet while there is none, and its press records one": async (game: Game,
    assert: Assert) => {
    // (the page's rows are the host's recordings: none yet)
    await started(game, [{ page: "debug", kind: "button", key: "record_input", label: "Record input", opens: "" }]);
    await showTab(game, TABS.findIndex((t) => t.key === "debug"));
    await press(game, "play_recording");
    await reread(game);
    assert.deepEqual(drawnKeys(game), ["@back", "no_recordings"], "only the empty line");
    assert.ok(shows(game, "No recordings yet"));
    await press(game, "no_recordings");
    assert.deepEqual(game.menu.asked, ["record 1"], "Record input's press: a recording started");
    game.menu.setRecordings({ files: ["recordings/20261121-131333-HyruleField_Child.jsonl"] });
    await reread(game);
    assert.deepEqual(drawnKeys(game), ["@back", "recording_1"], "a recording: the empty line goes");
    assert.ok(shows(game, "21 Nov 13:13 \u00b7 HyruleField Child"), "named by its date and map");
    game.menu.setRecordings({ files: ["recordings/20261121-131333-HyruleField_Child.jsonl"], playAnswer: -2 });
    await press(game, "recording_1");
    await reread(game);
    assert.deepEqual(game.menu.asked.slice(1), ["play recordings/20261121-131333-HyruleField_Child.jsonl 1"],
      "played with Drift correction's default, every update");
    // (a playback started: the press closes the menu, which opens again on the page it kept)
    game.menu.setRecordings({ files: ["recordings/20261121-131333-HyruleField_Child.jsonl"] });
    await press(game, "recording_1");
    game.menu.open(false);
    await reread(game);
    game.menu.setRecordings({ files: ["recordings/20261121-131333-HyruleField_Child.jsonl"], mode: 2, started: true,
      frame: 60, end: 600, path: "recordings/20261121-131333-HyruleField_Child.jsonl" });
    await reread(game);
    game.menu.open(true);
    await reread(game);
    assert.deepEqual(drawnKeys(game), ["@back", "stop_playback", "last_recording", "recording_1"],
      "opened again while it plays: Stop playback shown");
    // (while it plays: Stop playback first, then the last recording (the one playing) and the folder's)
    game.menu.setRecordings({ files: ["recordings/20261121-131333-HyruleField_Child.jsonl"], mode: 2, started: true,
      frame: 60, end: 600, path: "recordings/20261121-131333-HyruleField_Child.jsonl" });
    await reread(game);
    assert.deepEqual(drawnKeys(game), ["@back", "stop_playback", "last_recording", "recording_1"],
      "Stop playback shown while one plays");
    assert.ok(shows(game, "Stop playback"));
  },

  "Back on a page is its @back control's; on the tabs it is the menu's own": async (game: Game, assert: Assert) => {
    await started(game, [{ page: "motion", kind: "choice", key: "motion_controls", label: "Motion controls", opens: "" }]);
    await showTab(game, TABS.findIndex((t) => t.key === "controls"));
    await press(game, "motion");
    game.ui.nav("back");
    await drawn(game);
    assert.equal(game.ui.findAll({ kind: "Tabs" }).length, 1, "Back pressed the page's @back");
  },

  "Back from a link's page gives the focus to that link: Enter opens it again": async (game: Game, assert: Assert) => {
    await started(game, [{ page: "motion", kind: "choice", key: "motion_controls", label: "Motion controls", opens: "" }]);
    await showTab(game, TABS.findIndex((t) => t.key === "controls"));
    await openLink(game, "motion");
    game.ui.nav("back");
    await drawn(game);
    assert.equal(focusedKey(game), "motion", "the link come back from has the focus");
    game.ui.nav("confirm");
    await drawn(game);
    assert.ok(game.ui.findAll({ kind: "Tabs" }).length === 0 || shows(game, "Motion controls"),
      "Enter opened its page again (the focus was on the link, not lost)");
    assert.ok(shows(game, "Motion controls"), "its page");
  },

  "a tab or page switched to is the page before or the new one whole, at every frame": async (game: Game, assert: Assert) => {
    // (a page is drawn out of sight over as many frames as it takes, then shown: no row appears after another)
    const decls = menuDecls(game);
    await started(game, decls);
    const tabs = TABS;
    const keysOf = (tab: Panel) => tab.key === "mods" ? [] : [...wantKeys(tab.key), ...(tab.key === "debug" ? ["@about"] : [])];
    const watch = async (what: string, before: string[], after: string[]) => {
      for (let f = 1; f <= 8 || (game.ui.pending && f <= 80); f++) {
        await game.frames(1);
        const drawn = drawnKeys(game);
        if (JSON.stringify(drawn) !== JSON.stringify(before))
          assert.deepEqual(drawn, after, `${what}, frame ${f}: the new page whole: ${JSON.stringify(drawn)}`);
      }
      assert.deepEqual(drawnKeys(game), after, `${what}: drawn`);
    };
    let at = 0;
    for (const [i, tab] of [...tabs.entries()].slice(1)) {
      game.ui.change(game.ui.find({ kind: "Tabs" }), i);
      await watch(`${tabs[at]!.key} to ${tab.key}`, keysOf(tabs[at]!), keysOf(tab));
      at = i;
    }
    const link = links().find((l) => tabs.some((t) => t.key === l.from))!;
    const home = keysOf(tabs.find((t) => t.key === link.from)!);
    await showTab(game, tabs.findIndex((t) => t.key === link.from));
    game.ui.activate(input(game, link.link));
    await watch(`the page ${link.opens}`, home, ["@back", ...wantKeys(link.opens)]);
    game.ui.activate(input(game, "@back"));
    await watch(`Back from ${link.opens}`, ["@back", ...wantKeys(link.opens)], home);
  },

  "a row's texts are its declaration's: labels, choices, values, help and why it is locked": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "graphics", section: "resolution", kind: "choice", key: "output_res", label: "Ausgabe", opens: "",
        choices: ["Nativ", "1080p", "4K"], help: "Die Größe." },
      { page: "graphics", kind: "toggle", key: "vsync", label: "VSync", opens: "" },
      { page: "graphics", kind: "slider", key: "fov", label: "Sichtfeld", opens: "", lo: 60, hi: 120, step: 10, unit: "°" },
    ]);
    game.menu.setRow("output_res", { value: 1, locked: "" });
    game.menu.setRow("vsync", { value: 1, locked: "Nicht auf diesem PC." });
    game.menu.setRow("fov", { value: 90 });
    await reread(game);
    assert.ok(shows(game, "Resolution and upscaling"), "the layout's heading over its row");
    const res = input(game, "output_res");
    assert.deepEqual(res.props.options, ["Nativ", "1080p", "4K"]);
    assert.equal(res.value, 1);
    assert.equal(res.props.help, "Die Größe.");
    const vsync = input(game, "vsync");
    assert.equal(vsync.props.selected, true);
    assert.equal(vsync.props.disabled, true, "locked: why in its help");
    assert.equal(vsync.props.help, "Nicht auf diesem PC.");
    const fov = input(game, "fov");
    assert.equal(fov.kind, "Slider", "its texts are its numbers and the unit its declaration gives");
    assert.equal(fov.props.unit, "°");
    assert.equal(fov.value, 90);
  },

  "the player's changes go back to the renderer by key": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "toggle", key: "vsync", label: "VSync", opens: "" },
      { page: "graphics", kind: "choice", key: "aa", label: "AA", opens: "", lo: 0, hi: 2, choices: ["Off", "FXAA", "TAA"] },
      { page: "graphics", kind: "button", key: "apply", label: "Apply", opens: "" },
      { page: "graphics", kind: "text", key: "custom_res", label: "Custom size", opens: "" },
    ]);
    game.ui.activate(input(game, "vsync"));
    game.ui.change(input(game, "aa"), 2);
    game.ui.activate(input(game, "apply"));
    game.ui.submit(input(game, "custom_res"), "1600x900");
    await game.frames(2);
    // (each by its key and in the player's order; a text set and a press in one frame reach the renderer as the
    //  service hands them over, the sets first: their order between them is no promise)
    const asked = game.menu.asked as string[];
    assert.deepEqual(asked.filter((a) => a.startsWith("set ")), ["set vsync 1", "set aa 2", "set custom_res 1600x900"]);
    assert.deepEqual(asked.filter((a) => a.startsWith("press ")), ["press apply"]);
    assert.equal(asked.length, 4, "nothing else");
  },

  "a row's help, its hint and why it is locked fit the help box together in any language (#3101)": async (
    game: Game, assert: Assert) => {
    // (Game frame rate cap in Russian: its help is 918 bytes (strings/ru.json), its frame generation hint at 180 Hz
    //  153; the UI takes a help of 1024 bytes at most, and the menu faulted making the row until it was stopped)
    const help = "Limits frames rendered by the game. Generated frames are additional. Changes at once. Past 60 is "
      + "experimental: the game keeps real time, but some cutscenes and bosses can misbehave (Gohma, the intro's "
      + "narration). 60 is the safe choice. Uncapped: as fast as the PC can, still at real time; with V-Sync on, the "
      + "display's refresh rate is the limit. Sub-60 caps (30-59 FPS) use real-time game speed, even when Game speed "
      + "is Per frame.";
    const hint = "> 60 -> 180 FPS (3x): ровный ритм. Фиксированный 3x снижает задержку ввода, если ПК держит 60 FPS.";
    const why = "Недоступно на этом ПК: этот параметр задаёт рендерер, а выбранный апскейлер его не поддерживает.";
    const bytes = (s: string) => {
      let n = 0;
      for (const ch of s) {
        const c = ch.codePointAt(0)!;
        n += c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
      }
      return n;
    };
    game.menu.setLang("ru");
    await started(game, [
      { page: "graphics", section: "framegen", kind: "choice", key: "frame_rate_cap", label: "Game frame rate cap",
        opens: "", choices: ["30", "60", "180"], help, hintWhen: [{ text: hint }] },
      { page: "graphics", section: "framegen", kind: "toggle", key: "vsync", label: "VSync", opens: "", help },
    ]);
    game.menu.setRow("vsync", { value: 1, locked: why });
    await reread(game);
    assert.deepEqual(game.faults, [], "the menu makes its rows, no fault");
    const cap: string = input(game, "frame_rate_cap")?.props.help ?? "";
    assert.ok(bytes(cap) <= 1024, `the help box's text is 1024 bytes at most: ${bytes(cap)}`);
    assert.ok(cap.startsWith("Ограничивает кадры, которые рисует игра."), `the help first, in Russian: ${cap}`);
    assert.ok(cap.endsWith("\n\n" + hint), `the line about its value whole, after it: ${cap}`);
    const vsync: string = input(game, "vsync")?.props.help ?? "";
    assert.ok(bytes(vsync) <= 1024 && vsync.endsWith("\n\n" + why), `why it is locked whole, last: ${vsync}`);
    game.menu.setLang("en");
    await reread(game);
    assert.equal(input(game, "frame_rate_cap")?.props.help, help + "\n\n" + hint,
      "in English it fits: the help and the hint as they are");
  },

  "a help box's text is cut to its bytes on a character, 3 and 4 bytes ones too, the hint whole (#3101)": async (
    _game: Game, assert: Assert) => {
    // (no space to cut on: the "…" (3 bytes) and the blank line before the hint (2) counted to the byte; 922 bytes
    //  of room for the help: 306 characters of 3 bytes, then the "…")
    assert.equal(fitHelp("界".repeat(400), ["a".repeat(100)]), "界".repeat(306) + "…\n\n" + "a".repeat(100),
      "a help of 3-byte characters cut to the room the hint leaves");
    assert.equal(fitHelp("😀".repeat(300), []), "😀".repeat(255) + "…", "4-byte characters (UTF-16 pairs) kept whole");
    assert.equal(fitHelp("Help.", ["Я".repeat(600)]), "Я".repeat(510) + "…",
      "a hint too long alone: the help left out, the hint cut at its end");
    assert.equal(fitHelp("Help.", ["", "Locked."]), "Help.\n\nLocked.", "what fits as it is, the empty lines left out");
  },

  "a declaration's texts are shown in the menu's language": async (game: Game, assert: Assert) => {
    game.menu.setLang("fr");
    await started(game, [
      { page: "gameplay", kind: "button", key: "leave", label: "Quit", opens: "", confirm: "Quit the game?" },
    ]);
    await showTabOf(game, "gameplay");
    assert.ok(shows(game, "Quitter"), `a label by its key, its English text (strings/fr.json): ${JSON.stringify(texts(game))}`);
    game.menu.setLang("en");
    await reread(game);
  },

  "About lists the credits, and a vendor's mark only while its upscaler is in use": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "debug", label: "Debug", opens: "" },
      { page: "debug", kind: "toggle", key: "frame_pacing", label: "Frame pacing", opens: "" },
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "choice", key: "dlss", label: "Upscaler", opens: "", lo: 0, hi: 8 },
    ]);
    // (the renderer's upscaler by its id: the Upscaler row's text, in any language or wording, says nothing)
    game.menu.setRow("dlss", { value: 3 });
    game.menu.upscaler("fsr");
    await showTab(game, TABS.findIndex((t) => t.key === "debug"));
    await press(game, "@about");
    assert.ok(shows(game, "Credits"), "the credits");
    assert.ok(shows(game, "QuickJS-ng: MIT. https://github.com/quickjs-ng/quickjs"), "a part with its licence");
    assert.ok(shows(game, /^AMD FidelityFX Super Resolution/), "FSR's mark");
    assert.ok(!shows(game, /^NVIDIA DLSS\./), "no other vendor's");
    for (const [id, mark] of [["dlss", /^NVIDIA DLSS\./], ["xess", /^Intel XeSS\./]] as const) {
      game.menu.upscaler(id);
      await press(game, "@back");
      await press(game, "@about");
      assert.ok(shows(game, mark), id + "'s mark");
      assert.ok(!shows(game, /^AMD FidelityFX Super Resolution/), "not FSR's while " + id + " runs");   // (not the SDK's credit)
    }
    game.menu.upscaler(null);
    await press(game, "@back");
    await press(game, "@about");
    assert.ok(!shows(game, "Upscaler"), "no upscaler: no mark");
  },

  "a row with a question asks it first, and only a yes acts": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "gameplay", label: "Gameplay", opens: "" },
      { page: "gameplay", kind: "button", key: "leave", label: "Quit", opens: "", confirm: "Quit the game?" },
      { page: "gameplay", kind: "button", key: "reset", label: "Reset", opens: "", confirm: "Reset them?" },
    ]);
    await showTabOf(game, "gameplay");
    await press(game, "leave");
    assert.ok(shows(game, "Quit"), "its title");
    assert.ok(shows(game, "Quit the game?"));
    assert.equal(input(game, "@no").props.autoFocus, true, "Cancel is chosen first");
    await press(game, "@no");
    assert.deepEqual(game.menu.asked, []);
    await press(game, "reset");
    await press(game, "@yes");
    await press(game, "leave");
    await press(game, "@yes");
    assert.deepEqual(game.menu.asked, ["press reset", "press leave"]);
  },

  "the banner's power menu: E past the last tab reaches it, Enter opens it, Restart and Quit asked first, none on Gameplay":
  async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "gameplay", label: "Gameplay", opens: "" },
      { page: "gameplay", kind: "toggle", key: "skip_title_screen", label: "Skip title screen", opens: "" },
      { page: "gameplay", kind: "button", key: "restart", label: "Restart", opens: "", confirm: "Restart the game?" },
      { page: "gameplay", kind: "button", key: "quit", label: "Quit", opens: "", confirm: "Quit the game?" },
    ]);
    await showTabOf(game, "gameplay");
    assert.ok(!game.ui.query({ focusKey: "restart" }) && !game.ui.query({ focusKey: "quit" }), "not rows of Gameplay");
    const power = game.ui.find({ focusKey: "@power" });
    // (the tab bar's last stop: E from the last tab, Q back)
    const tabs = game.ui.find({ kind: "Tabs" });
    game.ui.change(tabs, (tabs.props?.options as string[]).length - 1);
    await drawn(game);
    game.ui.nav("tabNext");
    await game.frames(2);
    assert.equal(game.ui.focused().control, power.id, "E past the last tab: the power menu");
    game.ui.nav("tabPrev");
    await game.frames(2);
    assert.equal(game.ui.focused().control, tabs.id, "Q: the tab bar again");
    // (a ring: E from the power menu to the first tab, Q from the first tab to the power menu)
    game.ui.nav("tabNext");
    await game.frames(2);
    game.ui.nav("tabNext");
    await game.frames(2);
    assert.equal(game.ui.find({ kind: "Tabs" }).props.selected, 0, "E from it: the first tab");
    game.ui.nav("tabPrev");
    await game.frames(2);
    assert.equal(game.ui.focused().control, power.id, "Q on the first tab: the power menu");
    game.ui.nav("confirm");
    await game.frames(2);
    assert.equal(game.ui.dropdown()?.control, power.id, "Enter opens its menu");
    game.ui.pick(1);
    await game.frames(3);
    assert.ok(shows(game, "Quit the game?"), "Quit asked first");
    await press(game, "@yes");
    game.ui.click(game.ui.find({ focusKey: "@power" }));
    await game.frames(2);
    game.ui.pick(0);
    await game.frames(3);
    await press(game, "@yes");
    assert.deepEqual(game.menu.asked, ["press quit", "press restart"]);
  },

  "every tab and page: the keys light a labelled row whole, the pointer only its control": async (game: Game,
    assert: Assert) => {
    await started(game, menuDecls(game));
    let checked = 0;
    for (const [i, tab] of TABS.entries()) {
      if (tab.key === "mods")
        continue;   // (the Mods tab's own test, system/mods-tab)
      await showTab(game, i);
      checked += await rowsLight(game, assert, tab.key, "settings");
    }
    for (const l of links()) {
      const via = links().find((x) => x.opens === l.from);
      const at = TABS.findIndex((t) => t.key === (via ? via.from : l.from));
      if (at < 0)
        continue;
      await showTab(game, at);
      if (via)
        await press(game, via.link);
      await press(game, l.link);
      checked += await rowsLight(game, assert, l.opens, "settings");
      await press(game, "@back");
      if (via)
        await press(game, "@back");
    }
    assert.ok(checked > 50, `rows checked: ${checked}`);
  },

  "every page a link opens has the header, a Back button before its title; no tab's page has one": async (
    game: Game, assert: Assert) => {
    await started(game, menuDecls(game));
    for (const [i, tab] of TABS.entries()) {
      if (tab.key === "mods")
        continue;
      await showTab(game, i);
      assert.ok(!game.ui.query({ focusKey: "@back" }), `${tab.key}: no Back on a tab's page`);
    }
    for (const l of links()) {
      const via = links().find((x) => x.opens === l.from);
      const at = TABS.findIndex((t) => t.key === (via ? via.from : l.from));
      if (at < 0)
        continue;
      await showTab(game, at);
      if (via)
        await press(game, via.link);
      await press(game, l.link);
      assert.equal(drawnKeys(game)[0], "@back", `${l.opens}: Back first`);
      const back = input(game, "@back");
      assert.equal(back.props.label, "Back", `${l.opens}: its word`);
      // (its header: the button, then the page's title on the same line; the focus on the first row, Up to the button)
      const b = game.ui.layout(back);
      const title = page(game).find((n) => n.kind === "Text" && n.text === panelOf(l.opens).label
        && Math.abs(game.ui.layout(n).y + game.ui.layout(n).height / 2 - (b.y + b.height / 2)) < 1);
      assert.ok(title, `${l.opens}: its title on the button's line`);
      const at2 = game.ui.layout(title);
      assert.ok(at2.x > b.x + b.width && Math.abs(at2.x - (b.x + b.width) - 24 * b.width / 44) < 2 && b.width < 60, `${l.opens}: right after it`);
      assert.notEqual(focusedKey(game), "@back", `${l.opens}: the focus on its first row`);
      for (let i = 0; i < 3 && focusedKey(game) !== "@back"; i++)
        game.ui.nav("up");
      assert.equal(focusedKey(game), "@back", `${l.opens}: Up reaches Back`);
      await press(game, "@back");
      assert.ok(game.ui.query({ focusKey: l.link }), `${l.opens}: Back to its link's page`);
      if (via)
        await press(game, "@back");
    }
  },

  "frame_rate_cap lists Uncapped first, then ascending FPS, preserving legacy INI values": async (
    game: Game, assert: Assert) => {
    const d = menuDecls(game).find((x) => x.key === "frame_rate_cap")!;
    await started(game, [
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { ...d, page: "graphics", section: "", lo: -2, hi: 14 },
    ]);
    const c = input(game, "frame_rate_cap");
    assert.deepEqual(c.props.options, [
      "Uncapped", "30", "40", "45", "48", "50", "60 (the console's)", "72", "80", "90", "100", "120", "144", "165",
      "180", "240", "Custom",
    ]);
    // (each pick sets its option index in the fake declare harness (first=0): Uncapped=8, 30=1, 40=10, 45=0, Custom=9;
    //  on the real host, settings_host.rs adds first=-2 -> legacy INI values 6, -1, 8, -2, 7)
    const set: string[] = [];
    for (const at of [0, 1, 2, 3, 16]) {
      game.ui.change(input(game, "frame_rate_cap"), at);
      await game.frames(2);
      set.push((game.menu.asked as string[]).filter((x) => x.startsWith("set frame_rate_cap ")).at(-1) ?? "none");
    }
    assert.deepEqual(set, [
      "set frame_rate_cap 8",
      "set frame_rate_cap 1",
      "set frame_rate_cap 10",
      "set frame_rate_cap 0",
      "set frame_rate_cap 9",
    ]);
  },

  "Render resolution lists Auto, then lowest to highest; its values stay the game's, Left and Right step in the shown order":
    async (game: Game, assert: Assert) => {
    const { shownIf: _shownIf, ...d } = menuDecls(game).find((x) => x.key === "resolution")!;
    await started(game, [
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { ...d, page: "graphics", section: "", hi: 9 },
    ]);
    const c = input(game, "resolution");
    assert.deepEqual(c.props.options, ["Auto (dynamic)", "33%", "42%", "50%", "58%", "67%", "75%", "83%", "92%", "100%"]);
    // (the shown order's fourth is 50%, the value 4; the fifth, Right from it, 58%, the value 5; asked reads the value
    //  as it is when asked, so each is read after its own change)
    const set: string[] = [];
    for (const at of [3, 4]) {
      game.ui.change(input(game, "resolution"), at);
      await game.frames(2);
      set.push((game.menu.asked as string[]).filter((x) => x.startsWith("set resolution ")).at(-1) ?? "none");
    }
    assert.deepEqual(set, ["set resolution 4", "set resolution 5"]);
  },

  "Cheats: one row while they are off, the others at once when they are on; Autosave on Debug": async (game: Game,
    assert: Assert) => {
    // (each row's shownIf, as the fake game's rows take it)
    const decls = menuDecls(game).map((d) => d.page === "cheats" && d.key !== "debug_tools"
      ? { ...d, hideWhen: "debug_tools == 0" } : d);
    await started(game, decls);
    await showTabOf(game, "debug");
    assert.deepEqual(drawnKeys(game).slice(0, 8), ["cheats", "fps_counter", "fps_counter_position", "fps_counter_size",
      "fps_counter_load", "benchmark", "fps_details", "autosave:"], "the Cheats link first, the FPS counter's rows, then Autosave");
    const cheats = decls.filter((d) => d.page === "cheats");
    assert.ok(cheats.length >= 12, "the cheats");
    for (const d of cheats)
      assert.ok(!game.ui.query({ focusKey: d.key }), `${d.key}: not on Debug's page`);
    // (each other row is shown only with Enable cheats: its declaration says so)
    const others = cheats.filter((d) => d.key !== "debug_tools");
    for (const d of others)
      assert.match(JSON.stringify(d.shownIf ?? null), /debug_tools/, `${d.key}: shown with Enable cheats alone`);
    const show = async (on: boolean) => {
      game.menu.setRow("debug_tools", { value: on ? 1 : 0 });
      await drawn(game);
    };
    await show(false);
    await openLink(game, "cheats");
    assert.deepEqual(drawnKeys(game), ["@back", "debug_tools"], "off: Enable cheats alone");
    assert.equal(input(game, "debug_tools").props.label, "Enable cheats");
    assert.equal(focusedKey(game), "debug_tools", "and the focus on it");
    await show(true);
    const [enable, ...rest] = wantKeys("cheats");
    assert.deepEqual(drawnKeys(game), ["@back", enable, "inventory", ...rest],
      "on: the inventory's link and every cheat, without leaving the page");
    await focusOn(game, "free_camera");
    await show(false);
    assert.deepEqual(drawnKeys(game), ["@back", "debug_tools"], "off again");
    assert.equal(focusedKey(game), "debug_tools", "the focus from a row gone to the one left");
    game.ui.nav("back");
    await drawn(game);
    assert.equal(focusedKey(game), "cheats", "Back to the link");
  },

  "Menu theme lists Classic last; its saved values keep their meaning": async (game: Game, assert: Assert) => {
    await started(game, menuDecls(game));
    await showTabOf(game, "gameplay");
    const d = (game.menu.systemSettings() as Decl[]).find((x) => x.key === "menu_theme")!;
    assert.deepEqual(d.choices, ["Modern dark", "Classic", "Modern blue"], "the values: 1 is Classic, as players' files hold it");
    const c = () => input(game, "menu_theme");
    assert.deepEqual(c().props.options, ["Modern dark", "Modern blue", "Classic"], "as shown");
    for (const [value, shown] of [[0, 0], [1, 2], [2, 1]] as const) {
      game.menu.setRow("menu_theme", { value });
      await reread(game);
      assert.equal(c().value, shown, `the saved ${value} shows ${(c().props.options as string[])[shown]}`);
      game.ui.change(c(), shown);
      await game.frames(2);
      const set = (game.menu.asked as string[]).filter((x) => x.startsWith("set menu_theme ")).at(-1);
      if (set)
        assert.equal(set, `set menu_theme ${value}`, "chosen: the same value");
    }
  },

  "the Compact menu row: off at first, saved as a setting": async (game: Game, assert: Assert) => {
    await started(game, menuDecls(game));
    await showTabOf(game, "gameplay");
    const d = (game.menu.systemSettings() as Decl[]).find((x) => x.key === "compact_menu")!;
    assert.ok(d && d.kind === "toggle" && !d.default, "a toggle, off");
    game.ui.activate(input(game, "compact_menu"));
    await game.frames(2);
    assert.ok((game.menu.asked as string[]).includes("set compact_menu 1"), JSON.stringify(game.menu.asked));
  },

  "each tab and sub-page keeps its own scroll and its focused row": async (game: Game, assert: Assert) => {
    await started(game, menuDecls(game));
    const settle = () => game.frames(60);
    const offset = () => game.ui.scroll(scrollOf(game)).offset;
    await showTabOf(game, "gameplay");
    await focusOn(game, "menu_language");
    await settle();
    const first = offset();
    assert.ok(first > 50, `Gameplay scrolled: ${first}`);
    await showTabOf(game, "graphics");
    await focusOn(game, "vsync");
    await settle();
    const graphics = offset();
    assert.ok(graphics > 50 && Math.abs(graphics - first) > 1, `Graphics its own: ${graphics}`);
    await showTabOf(game, "gameplay");
    assert.ok(Math.abs(offset() - first) < 0.5, `Gameplay as it was, at its first frame: ${offset()}`);
    await showTabOf(game, "graphics");
    game.ui.nav("tabNext");
    await drawn(game);
    game.ui.nav("tabPrev");
    await drawn(game);
    assert.equal(focusedKey(game), "vsync", "the tab keys: the focus on the row it had");
    assert.ok(Math.abs(offset() - graphics) < 0.5, "and its scroll");
    // (a sub-page of a scrolled page: at its top the first time, then where it was; Back, the page as it was)
    await showTabOf(game, "controls");
    await openLink(game, "controls_page");
    await openLink(game, "controls_keys");
    assert.equal(offset(), 0, "first visited: its top");
    await focusOn(game, "bind_plus:key2");
    await settle();
    const keys = offset();
    assert.ok(keys > 100, `scrolled: ${keys}`);
    game.ui.nav("back");
    await drawn(game);
    assert.equal(focusedKey(game), "controls_keys", "Back: the link");
    game.ui.nav("confirm");
    await drawn(game);
    assert.ok(Math.abs(offset() - keys) < 0.5, `in again: where it was: ${offset()}`);
    assert.equal(focusedKey(game), "bind_plus:key2", "and its row");
    // (the menu closed and opened: the same page, where it was)
    game.menu.open(false);
    game.ui.host(null);
    await game.frames(2);
    game.menu.open(true);
    game.ui.host(MENU);
    await drawn(game);
    assert.equal(focusedKey(game), "bind_plus:key2", "opened again: its row");
  },

  "a section's title clicked toggles it and leaves the focus where it was; the keys' toggle keeps it": async (game: Game,
    assert: Assert) => {
    await started(game, menuDecls(game));
    for (const compact of [false, true]) {
      if (compact) {
        game.ui.nav("compact");
        await game.frames(20);
      }
      await showTabOf(game, "controls");
      const dev = () => titleOf(game, "Controller");
      await focusOn(game, "controls_page").catch(async () => { for (let i = 0; i < 60; i++) game.ui.nav("up"); game.ui.nav("down"); await game.frames(30); });
      const before = game.ui.focused().control;
      // (the rest at the top of its view, so that the title is in it)
      game.ui.click(dev());
      await game.frames(30);
      assert.ok(!dev().props.selected, "shut");
      assert.equal(game.ui.focused().control, before, "the focus where it was");
      game.ui.click(dev());
      await game.frames(30);
      assert.ok(dev().props.selected, "and open");
      // (the focus in the rows it shuts: the keys go on from the title)
      await focusOn(game, "controller_in_background");
      await game.frames(30);
      game.ui.click(dev());
      await game.frames(30);
      game.ui.nav("down");
      assert.equal(focusedKey(game), "@section:controls:Keyboard + Mouse", "on from the title it was shut under");
      game.ui.nav("up");
      assert.equal(game.ui.focused().control, dev().id, "back to the shut title");
      game.ui.nav("confirm");
      await game.frames(30);
      assert.ok(dev().props.selected && game.ui.focused().control === dev().id, "the keys' toggle keeps the focus");
    }
  },

  "a section's title and its caret are in the middle of its row, at both densities": async (game: Game, assert: Assert) => {
    await started(game, menuDecls(game));
    for (const compact of [false, true]) {
      if (compact) {
        game.ui.nav("compact");
        await game.frames(20);
      }
      await showTabOf(game, "controls");
      const row = titleOf(game, "Controller");
      const mid = (n: Node) => { const l = game.ui.layout(n); return l.y + l.height / 2; };
      const [text, icon] = row.children as Node[];
      for (const [what, n] of [["the text", text], ["the caret", icon]] as const)
        assert.ok(Math.abs(mid({ ...n, mod: row.mod }) - mid(row)) <= 0.5, `${compact ? "compact" : "full"}: ${what}: ${mid({ ...n, mod: row.mod })} in ${mid(row)}`);
    }
  },

  "Page Up and Page Down go by sections, Home and End by tabs, as Q and E": async (game: Game, assert: Assert) => {
    const PRIOR = 0x21, NEXT = 0x22, END = 0x23, HOME = 0x24;
    await started(game, menuDecls(game));
    for (const compact of [false, true]) {
      if (compact) {
        game.ui.nav("compact");
        await game.frames(20);
      }
      const where = compact ? "compact" : "full";
      await showTabOf(game, "graphics");
      for (let i = 0; i < 20; i++)
        game.ui.key(PRIOR);
      await game.frames(90);
      assert.equal(focusedKey(game), "quality_preset", `${where}: up to the page's first row`);
      const titles = wantSections("graphics");
      const view = () => game.ui.layout(scrollOf(game));
      for (const [i, title] of titles.entries()) {
        game.ui.key(NEXT);
        await game.frames(90);
        assert.equal(focusedKey(game), `@section:graphics:${title}`, `${where}: Page Down ${i + 1}`);
        const off = game.ui.scroll(scrollOf(game)).offset;
        const top = game.ui.layout(game.ui.focused().control).y - off - view().y;
        const next = titles[i + 1];
        if (next && top > 1)   // (as far as the page scrolls: the last ones)
          assert.ok(top < view().height, `${where}: ${title} in view: ${top}`);
      }
      game.ui.key(NEXT);
      await game.frames(90);
      assert.ok(!String(focusedKey(game)).startsWith("@section:"), `${where}: Page Down in the last section: the page's end`);
      const end = [focusedKey(game), game.ui.scroll(scrollOf(game)).offset];
      game.ui.key(NEXT);
      await game.frames(90);
      assert.deepEqual([focusedKey(game), game.ui.scroll(scrollOf(game)).offset], end, `${where}: the end stops`);
      game.ui.key(PRIOR);
      assert.equal(focusedKey(game), `@section:graphics:${titles.at(-2)}`, `${where}: Page Up`);
      game.ui.nav("down");
      assert.notEqual(focusedKey(game), `@section:graphics:${titles.at(-2)}`, `${where}: the arrows go on from it`);
      // (a page without sections: by a view)
      await showTabOf(game, "controls");
      await openLink(game, "controls_page");
      await openLink(game, "controls_keys");
      for (let i = 0; i < 30; i++)
        game.ui.key(PRIOR);
      await game.frames(90);
      const from = game.ui.scroll(scrollOf(game)).offset;
      game.ui.key(NEXT);
      await game.frames(120);
      const by = game.ui.scroll(scrollOf(game)).offset - from;
      const px = compact ? 0.625 : 1;
      assert.ok(Math.abs(by * px - view().height) < 2 && by > 50, `${where}: a view down: ${by * px} of ${view().height}`);
      // (Home and End, in a sub-page too)
      game.ui.key(END);
      await drawn(game);
      assert.equal(game.ui.find({ kind: "Tabs" }).props.selected, TABS.findIndex((t) => t.key === "nfc"), `${where}: End: the next tab`);
      game.ui.key(HOME);
      await drawn(game);
      assert.equal(game.ui.find({ kind: "Tabs" }).props.selected, TABS.findIndex((t) => t.key === "controls"), `${where}: Home: the one before`);
      await showTab(game, 0);
      game.ui.key(HOME);
      await drawn(game);
      assert.equal(focusedKey(game), "@power", `${where}: Home before the first tab: the power menu, as Q`);
      game.ui.key(END);
      await drawn(game);
      assert.equal(game.ui.find({ kind: "Tabs" }).props.selected ?? 0, 0, `${where}: End from it: the first tab`);
    }
    // (not while a dropdown is open)
    const choice = game.ui.findAll({ kind: "Choice" }).find((n: Node) => !n.props.banner);
    await focusOn(game, choice.props.focusKey);
    game.ui.nav("confirm");
    assert.ok(game.ui.dropdown(), "a dropdown open");
    for (const k of [PRIOR, NEXT, HOME, END])
      game.ui.key(k);
    assert.ok(game.ui.dropdown(), "the four keys leave it");
    assert.equal(game.ui.find({ kind: "Tabs" }).props.selected ?? 0, 0, "and the tab");
    game.ui.nav("back");
  },

  "the help card follows the pointer, and the focus again with the keys": async (game: Game, assert: Assert) => {
    await started(game, menuDecls(game));
    for (const compact of [false, true]) {
      if (compact) {
        game.ui.nav("compact");
        await game.frames(20);
      }
      await showTabOf(game, "audio");
      const [a, b] = drawnKeys(game).filter((k) => input(game, k).props.help).slice(0, 2) as [string, string];
      for (let i = 0; i < 40; i++)
        game.ui.nav("up");
      await focusOn(game, a);
      const help = (k: string) => input(game, k).props.help;
      assert.equal(game.ui.help().help, help(a), "the focused row's");
      game.ui.hover(input(game, b));
      assert.equal(game.ui.help().help, help(b), "the hovered row's");
      assert.equal(focusedKey(game), a, "the focus not moved");
      // (its label is its row too)
      const label = page(game).find((n) => n.kind === "Text" && n.text === input(game, b).props.label);
      game.ui.hover(label);
      assert.equal(game.ui.help().help, help(b), "its label: its row");
      game.ui.hover(null);
      assert.equal(game.ui.help().help, help(a), "off the rows: the focused row's");
      game.ui.hover(input(game, b));
      game.ui.nav("down");
      const f = focusedKey(game)!;
      assert.equal(game.ui.help().label, input(game, f).props.label, "a key: the focused row's");
    }
    await showTabOf(game, "controls");
    await openLink(game, "motion");
    const k = drawnKeys(game).filter((x) => x !== "@back" && input(game, x).props.help).at(-1)!;
    game.ui.hover(input(game, k));
    assert.equal(game.ui.help().help, input(game, k).props.help, "in a sub-page");
  },

  "compact: the card is a quarter of the screen wide and half as high, its page inside it, every row lit and reached": {
    timeout: 60000, run: async (game: Game, assert: Assert) => {
    await started(game, menuDecls(game));
    for (const [width, height] of [[1280, 720], [1920, 1080], [2560, 1440], [3440, 1440]] as const) {
      game.ui.host(MENU, "settings", { width, height });
      await game.frames(3);
      if (game.ui.menu().compact)
        game.ui.nav("compact");
      await game.frames(20);
      const full = game.ui.menu();
      game.ui.nav("compact");
      await game.frames(20);
      const m = game.ui.menu();
      const where = `${width}x${height}`;
      assert.ok(m.compact && Math.abs(m.card.width - width / 4) <= 1 && Math.abs(m.card.height - height / 2) <= 1,
        `${where}: ${JSON.stringify(m.card)}`);
      assert.ok(m.help.x > m.card.x + m.card.width && m.card.y + m.card.height < m.hints.y
        && m.help.y + m.help.height < m.hints.y, `${where}: the help card at the card's right, both over the controller bar`);
      assert.ok(m.card.x > 0 && m.card.x < width * 0.05 && m.card.y > height * 0.4 && m.card.x + m.card.width < width / 2,
        `${where}: at the bottom left, inside the margin`);
      assert.ok(m.banner.height < full.banner.height, `${where}: the banner lower`);
      // (layout's units: virtual px of the screen)
      const px = width / height >= 16 / 9 ? height / 1080 : width / 1920;
      for (const i of [0, TABS.findIndex((t) => t.key === "controls"), TABS.findIndex((t) => t.key === "debug")]) {
        await showTab(game, i);
        await game.frames(3);
        const scroll = game.ui.layout(game.ui.findAll({ kind: "Scroll" })[0]!);
        assert.ok(scroll.x * px >= m.card.x && (scroll.x + scroll.width) * px <= m.card.x + m.card.width + 1
          && (scroll.y + scroll.height) * px <= m.card.y + m.card.height + 1, `${where}: the page inside the card`);
        for (const kind of ["Choice", "Slider", "TextInput", "Keybind", "Pressable"])
          for (const n of game.ui.findAll({ kind })) {
            const b = game.ui.layout(n);
            if (n.props?.banner || b.width <= 0)
              continue;
            assert.ok(b.x >= scroll.x - 1 && b.x + b.width <= scroll.x + scroll.width + 1,
              `${where}: ${kind} ${String(n.props?.focusKey)} inside the page: ${JSON.stringify(b)}`);
          }
      }
    }
    game.ui.host(MENU);
    await game.frames(3);
    assert.ok(game.ui.menu().compact, "kept");
    for (const [i, tab] of TABS.entries()) {
      if (tab.key === "mods")
        continue;
      await showTab(game, i);
      await rowsLight(game, assert, `compact ${tab.key}`, "settings");
      const r = game.ui.reachable({ surface: "settings" });
      assert.deepEqual(r.missed.map((n: Node) => n.props?.focusKey ?? n.kind), [], `compact ${tab.key}: every control reached`);
    }
    game.ui.nav("compact");
    await game.frames(20);
    assert.ok(!game.ui.menu().compact, "and full again");
  } },

  "a section's title shuts its rows: the focus walks past them, kept shut when the tab is shown again": async (game: Game,
    assert: Assert) => {
    await started(game, menuDecls(game));
    await showTabOf(game, "controls");
    const title = () => game.ui.find({ label: "Controller", kind: "Pressable" });
    game.ui.activate(title());
    await game.frames(30);
    assert.ok(!game.ui.query({ focusKey: "stick_dead_zone" }), "its rows are not there: they cost nothing");
    await showTab(game, 0);
    await showTabOf(game, "controls");
    assert.ok(!title().props.selected, "still shut");
    game.ui.activate(title());
    await game.frames(30);
    assert.ok(title().props.selected && game.ui.query({ focusKey: "stick_dead_zone" }), "open again");
    assert.ok(game.ui.layout(input(game, "stick_dead_zone")).height > 20, "its rows there");
  },

  "a tab chosen again from one of its pages (a click, or Confirm on its title) goes back to the tab's top": async (
    game: Game, assert: Assert) => {
    await started(game, menuDecls(game));
    await showTabOf(game, "controls");
    await press(game, "controls_page");
    await press(game, "controls_keys");
    assert.ok(game.ui.query({ focusKey: "@back" }), "on the Keyboard page");
    assert.equal(game.ui.findAll({ kind: "Tabs" }).length, 1, "the tab bar still shown");
    await showTabOf(game, "controls");   // (its title clicked again)
    assert.ok(!game.ui.query({ focusKey: "@back" }) && game.ui.query({ focusKey: "controls_page" }), "the tab's top");
    await press(game, "controls_page");
    game.ui.nav("up");
    await game.frames(1);
    const tabs = game.ui.find({ kind: "Tabs" });
    for (let i = 0; i < 4 && game.ui.focused().control !== tabs.id; i++) {
      game.ui.nav("up");
      await game.frames(1);
    }
    assert.equal(game.ui.focused().control, tabs.id, "Up to the tab bar");
    game.ui.nav("confirm");
    await drawn(game);
    assert.ok(!game.ui.query({ focusKey: "@back" }), "Confirm on its title: the tab's top");
  },

  "the Keyboard and Controller pages: every control's inputs reached by the keys, the page's own Reset hint": async (
    game: Game, assert: Assert) => {
    await started(game, menuDecls(game));
    await showTabOf(game, "controls");
    await press(game, "controls_page");
    for (const sub of ["controls_keys", "controls_pad"]) {
      await press(game, sub);
      const { missed } = game.ui.reachable({ surface: "settings", focusKeyOnly: true });
      assert.deepEqual(missed.map((n: Node) => n.props?.focusKey), [], `${sub}: none missed: ${JSON.stringify(missed.map((n: Node) => n.props?.focusKey))}`);
      assert.deepEqual(game.ui.hints().map((h: { label: string }) => h.label), ["Reset"], `${sub}: its hint`);
      await press(game, "@back");
    }
  },

  "Sprint's Toggle cell says what its toggle does": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "controls_page", section: "bindings", kind: "binding", key: "bind_sprint", label: "Sprint", opens: "" },
      { page: "controls_page", section: "bindings", kind: "binding", key: "bind_a", label: "A", opens: "" },
    ]);
    game.menu.setBinding("bind_sprint", { pad: [-1, -1], keys: [0, 0] });
    game.menu.setBinding("bind_a", { pad: [0, 1], keys: [0x20, 0] });
    await showTabOf(game, "controls");
    await press(game, "controls_page");
    await press(game, "controls_keys");
    await reread(game);
    assert.ok(String(input(game, "bind_sprint:toggle").props.help ?? "").startsWith("Toggle for Sprint: On, a press"),
      "its help, in English");
    assert.equal(input(game, "bind_a:toggle").props.help, undefined, "another binding's toggle: none of its own");
  },

  "a binding is a line of its inputs, and an input another control uses is asked first": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "controls", label: "Controls", opens: "" },
      { page: "controls_page", section: "bindings", kind: "binding", key: "bind_a", label: "A", opens: "" },
    ]);
    // (the bindings are on the Controls page, its link on the Controls tab)
    await showTabOf(game, "controls");
    await press(game, "controls_page");
    // (the bindings' pages: the Controls page has their links; the Controller page first)
    assert.deepEqual(drawnKeys(game), ["@back", "controls_keys", "controls_pad"], "the Controls page's links");
    await press(game, "controls_pad");
    // (the host's inputs: A on the bottom and right buttons, Space; Crouch... B on F7)
    game.menu.setBinding("bind_a", { pad: [0, 1], keys: [0x20, 0] });
    game.menu.setBinding("bind_b", { pad: [-1, -1], keys: [0x76, 0] });
    await reread(game);
    assert.deepEqual(drawnKeys(game).filter((k) => k.startsWith("bind_a")), ["bind_a:pad0", "bind_a:pad1",
      "bind_a:toggle"], `the binding's pad inputs: ${JSON.stringify(drawnKeys(game))} ${JSON.stringify(texts(game))}`);
    assert.equal(input(game, "bind_a:pad1").props.options.length, 22, "None, then every gamepad input");
    assert.equal(input(game, "bind_a:pad1").props.options[0], "None", "None first: a slot can be left unbound");
    assert.equal(input(game, "bind_a:pad1").props.options[2], "Right button", "named by its place");
    assert.equal(input(game, "bind_a:pad1").value, 2, `pad1: ${JSON.stringify(input(game, "bind_a:pad0").value)}, ${JSON.stringify(input(game, "bind_a:pad1").value)}`);
    assert.equal(input(game, "bind_a:toggle").props.selected, undefined, "its toggle off");
    game.ui.change(input(game, "bind_a:pad0"), 3);
    await game.frames(2);
    // (the Keyboard page: its keys)
    await press(game, "@back");
    await press(game, "controls_keys");
    assert.deepEqual(drawnKeys(game).filter((k) => k.startsWith("bind_a")), ["bind_a:key2", "bind_a:key3",
      "bind_a:reset", "bind_a:toggle"], "the binding's keys");
    assert.equal(input(game, "bind_a:key2").value, "Space");
    game.ui.change(input(game, "bind_a:key3"), "F7");
    await game.frames(2);
    assert.ok(shows(game, "F7 is used by B."));
    assert.equal(input(game, "@yes").props.autoFocus, true, "Rebind is chosen first");
    await press(game, "@yes");
    game.menu.setBinding("bind_a", { pad: [2, 1], keys: [0x20, 0x76], isDefault: false });
    await reread(game);
    assert.notEqual(input(game, "bind_a:reset").props.disabled, true, "not its defaults");
    await press(game, "bind_a:reset");
    await reread(game);
    // (the inputs bound through the host itself, never a set; Reset the host's too, not a press of the renderer's,
    // which has no such button: it was refused, unknown_row)
    assert.deepEqual(game.menu.asked, []);
    assert.equal(input(game, "bind_a:reset").props.disabled, true, "its defaults back");
  },

  "a confirm has the menu's own words for its row, else the row's label and verb": async (game: Game, assert: Assert) => {
    void game;
    const d = (key: string, kind: string, verb = "") => ({ key, kind, label: key, verb, confirm: "Sure?" }) as any;
    const tr = (e: string) => `<${e}>`;
    const reset = askingOf(d("bindings_reset", "button"), { kind: "press" }, tr);
    assert.deepEqual([reset.title, reset.yes, reset.question], ["<Reset bindings?>", "<Reset>", "Sure?"]);
    const one = askingOf(d("bind_jump", "binding"), { kind: "press" }, tr);
    assert.deepEqual([one.title, one.yes], ["<Reset bindings?>", "<Reset>"], "a binding's Reset: the grid's words");
    const other = askingOf(d("debug_tools", "toggle", "Enable"), { kind: "set", value: 1 }, tr);
    assert.deepEqual([other.title, other.yes], ["debug_tools", "Enable"], "its label, then its verb");
    const swap = swapOf(d("bind_jump", "binding"), "F7 is used by Crouch.", 3, "F7", tr);
    assert.deepEqual([swap.title, swap.yes, swap.yesDefault], ["<Binding already in use>", "<Rebind>", true]);
  },

  "a mod's permission prompt waiting shows the Mods tab, which draws it, then the tab chosen again": async (game: Game,
    assert: Assert) => {
    void game;
    assert.equal(tabShown("graphics", true), "mods", "the prompt: where it is drawn, not the tab chosen");
    assert.equal(tabShown("graphics", false), "graphics", "answered: the player's tab again");
    assert.ok(TABS.some((t) => t.key === "mods"), "the Mods tab is one of the menu's");
  },

  "the Output resolution's keep-changes countdown is the game's own, over everything, its seconds counting down": async (
    game: Game, assert: Assert) => {
    await started(game, [{ page: "graphics", kind: "choice", key: "output_res", label: "Output resolution", opens: "",
      choices: ["Game's (2048x1152)"], choicesFrom: "outputSizes", codec: "size" }]);
    // (a change to 1024x576 from the 1280x720 the game started at: previewed first)
    game.menu.caps({ sizes: [[1024, 576]] }).preview({ take: true, seconds: -1, keep: true });
    await reread(game);
    game.ui.change(input(game, "output_res"), 1);
    await game.frames(2);
    game.menu.preview({ take: true, seconds: 9, keep: true });
    await game.frames(3);   // (a new generation: the declarations read, laid out, then the rows)
    assert.ok(shows(game, "Keep changes?"), "its title");
    assert.ok(shows(game, "Restoring in 9 seconds."), "the seconds left");
    assert.equal(input(game, "@no").props.autoFocus, true, "going back is chosen first");
    assert.equal(drawnKeys(game).includes("output_res"), false, "over the page");
    game.menu.preview({ take: true, seconds: 8, keep: true });
    await game.frames(3);
    assert.ok(shows(game, "Restoring in 8 seconds."), "a second later");
    game.menu.setLang("fr");
    await reread(game);
    assert.ok(shows(game, "Rétablissement dans 8 secondes."), `in the menu's language: ${JSON.stringify(texts(game))}`);
    game.menu.setLang("en");
    await reread(game);   // (a language changed: the menu's texts made again, a frame of their own)
    await press(game, "@yes");
    await game.frames(2);
    // (the size set when it was chosen, its preview the game's; Yes keeps it)
    assert.deepEqual(game.menu.asked, ["set output_res 1", "preview keep"], "Yes keeps it: the size set first");
    assert.ok(drawnKeys(game).includes("output_res"), "answered: the page again");
  },

  "the restart question is the menu's own: the settings it applies, Later or Restart Now": async (game: Game,
    assert: Assert) => {
    await started(game, [{ page: "graphics", kind: "choice", key: "gpu_device", label: "GPU", opens: "" }]);
    // (the game's list: each its row's label, the mods theirs)
    game.menu.status({ question: "restart", restart: ["gpu_device", "mods"] });
    await game.frames(1);
    await reread(game);
    assert.ok(shows(game, "Restart Needed"), "its title");
    assert.ok(shows(game, "Restart to apply GPU and the mods?"), "the settings it applies");
    assert.ok(shows(game, "Progress since your last save is lost."));
    assert.equal(game.ui.text(input(game, "@no")), "Later");
    assert.equal(game.ui.text(input(game, "@yes")), "Restart Now");
    await press(game, "@no");
    assert.deepEqual(game.menu.asked, ["close"], "Later: the menu closes");
  },

  "the restart question opens on Restart Now: Enter restarts, as the renderer's question did": async (game: Game,
    assert: Assert) => {
    await started(game, [{ page: "graphics", kind: "choice", key: "gpu_device", label: "GPU", opens: "" }]);
    game.menu.status({ question: "restart", restart: ["gpu_device"] });
    await game.frames(1);
    await reread(game);
    assert.equal(input(game, "@yes").props.autoFocus, true, "Restart Now is chosen first");
    assert.notEqual(input(game, "@no").props.autoFocus, true, "not Later");
    game.ui.nav("confirm");
    await game.frames(2);
    assert.ok(!game.menu.asked.includes("close"), `Enter is Restart Now, not Later: ${JSON.stringify(game.menu.asked)}`);
  },

  "a page switched to again reads no declarations until they change": async (game: Game,
    assert: Assert) => {
    const decls = [
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "toggle", key: "vsync", label: "VSync", opens: "" },
      { page: "", kind: "tab", key: "audio", label: "Audio", opens: "" },
      { page: "audio", kind: "toggle", key: "mute_in_background", label: "Mute in background", opens: "" },
    ];
    await started(game, decls);
    const switchTo = async (key: string) => {
      const before = game.menu.reads;
      game.ui.change(game.ui.find({ kind: "Tabs" }), TABS.findIndex((t) => t.key === key));
      await drawn(game);
      const after = game.menu.reads;
      return { decls: after.decls - before.decls, rows: after.rows - before.rows };
    };
    await switchTo("audio");   // (made ready out of sight when the menu opened)
    assert.ok(drawnKeys(game).includes("mute_in_background"), "the Audio tab drawn");
    await switchTo("graphics");
    // (shown again: its declarations and rows as kept by the store, the rows' changes pushed by the game: nothing read,
    //  and drawn in the first frame)
    const before = game.menu.reads;
    game.ui.change(game.ui.find({ kind: "Tabs" }), TABS.findIndex((t) => t.key === "audio"));
    await game.frames(1);
    assert.ok(drawnKeys(game).includes("mute_in_background"), "the Audio tab drawn again in the first frame");
    await drawn(game);
    assert.equal(game.menu.reads.decls - before.decls, 0, "shown again: its declarations as laid out before");
    assert.ok(game.menu.reads.rows - before.rows <= 1, "shown again: one row read at most (the renderer told the page)");
    // (a row of a tab not shown changed meanwhile: pushed, so drawn as it is now with no read)
    await switchTo("graphics");
    game.menu.setRow("mute_in_background", { value: 1 });
    await reread(game);
    const pushed = await switchTo("audio");
    assert.equal(pushed.decls, 0, "a row changed while its tab was hidden: no declarations read");
    assert.ok(pushed.rows <= 1, "and one row at most (the renderer told the page)");
    assert.equal(input(game, "mute_in_background").props.selected, true, "drawn with its new value");
    // (the declarations changed: their generation moved on, the page read and laid out again)
    game.menu.declare([...decls, { page: "audio", kind: "toggle", key: "audio_output", label: "Audio output", opens: "" }]);
    await switchTo("graphics");
    await switchTo("audio");
    assert.ok(drawnKeys(game).includes("audio_output"), "the new row drawn");
  },

  "the renderer is told the page shown at each switch back and each open, its rows kept": async (game: Game,
    assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "toggle", key: "vsync", label: "VSync", opens: "" },
      { page: "", kind: "tab", key: "audio", label: "Audio", opens: "" },
      { page: "audio", kind: "toggle", key: "mute_in_background", label: "Mute in background", opens: "" },
    ]);
    const last = () => (game.menu.pagesTold as string[]).at(-1);
    await showTabOf(game, "audio");
    assert.equal(last(), "audio", "Audio first shown: told");
    await showTabOf(game, "graphics");
    assert.equal(last(), "graphics", "Graphics again: told");
    await showTabOf(game, "audio");
    assert.equal(last(), "audio", "back to Audio, its rows kept: told Audio");
    const before = (game.menu.pagesTold as string[]).length;
    game.menu.open(false);
    await game.frames(2);
    game.menu.open(true);
    game.ui.host(MENU);
    await drawn(game);
    assert.ok((game.menu.pagesTold as string[]).length > before, "opened again: the page told again");
    assert.equal(last(), "audio", "opened again on Audio: told");
  },

  "nothing is read while the menu is closed": async (game: Game, assert: Assert) => {
    game.menu.declare([{ page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "toggle", key: "vsync", label: "VSync", opens: "" }]).open(false);
    await game.frames(2);
    const closed = game.menu.reads;
    game.menu.setRow("vsync", { value: 1 });
    await game.frames(3);
    assert.deepEqual(game.menu.reads, closed, "closed: nothing read");
    game.menu.open(true);
    game.ui.host(MENU);
    await game.frames(4);   // (the declarations read, laid out, the rows read, drawn)
    assert.equal(input(game, "vsync").props.selected, true, "open: read again");
  },

  "closed, the menu reads nothing a frame; open, a frame with no change draws no line again": async (game: Game,
    assert: Assert) => {
    game.menu.declare([
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "slider", key: "scale", label: "Scale", opens: "", lo: 0, hi: 4, step: 1 },
      { page: "graphics", kind: "slider", key: "sharp", label: "Sharpness", opens: "", lo: 0, hi: 4, step: 1 },
    ]).open(false);
    await game.frames(10);
    const closed = game.menu.reads;
    await game.frames(10);
    assert.deepEqual(game.menu.reads, closed, "closed: no read at all");
    assert.equal(closed.decls, 0, `the declarations are read when the menu opens, not at the start: ${JSON.stringify(closed)}`);
    game.menu.open(true);
    await drawn(game);   // (the open's reads, the other tabs' too, all done before the idle frames)
    await game.frames(30);
    const open = game.menu.reads;
    await game.frames(10);
    const steady = game.menu.reads;
    assert.equal(steady.decls, open.decls, "the declarations once a generation");
    assert.equal(steady.texts, open.texts, "no row drawn again while nothing changed");
    assert.equal(steady.rows, open.rows, "an idle frame reads no row");
    // (a row changed is drawn again with its value; its value texts are not a measure of that: a slider's are asked
    // once a generation, all its values together, so a value changed asks none again)
    game.menu.setRow("sharp", { value: 1, shown: true });
    await reread(game);
    assert.equal(input(game, "sharp").value, 1, "the changed row drawn again");
    game.menu.setRow("scale", { value: 1, shown: true }).setRow("sharp", { value: 3, shown: true });
    await reread(game);
    assert.deepEqual([input(game, "scale").value, input(game, "sharp").value], [1, 3], "two rows changed: both drawn again");
  },

  "an open menu nothing changes makes no read and no UI op a frame; a re-read that finds the rows as they were neither": async (
    game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "", kind: "question", key: "@ask", label: "Restart Needed", opens: "", lo: 0, hi: 1 },
      { page: "graphics", kind: "toggle", key: "vsync", label: "VSync", opens: "" },
      { page: "graphics", kind: "slider", key: "scale", label: "Scale", opens: "", lo: 0, hi: 2, step: 1 },
    ]);
    await game.frames(2, { dt: 0 });
    const reads = game.menu.reads;
    const commits = game.ui.commits;
    await game.frames(30, { dt: 0 });
    assert.deepEqual(game.menu.reads, reads, "idle: no read of the renderer");
    assert.equal(game.ui.commits, commits, "idle: no UI batch");
    // (frames pass with the rows as they were: nothing is pushed, the menu hears nothing)
    await reread(game);
    assert.deepEqual(game.menu.reads, reads, "frames passed, the rows as they were: no read");
    assert.equal(game.ui.commits, commits, "the rows as they were: nothing drawn again");
  },

  "a value the renderer changed draws its row's line again, and only it": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "toggle", key: "vsync", label: "VSync", opens: "" },
      { page: "graphics", kind: "toggle", key: "hdr", label: "HDR", opens: "" },
      { page: "graphics", kind: "slider", key: "scale", label: "Scale", opens: "", lo: 0, hi: 2, step: 1 },
    ]);
    await game.frames(2, { dt: 0 });
    const commits = game.ui.commits;
    game.menu.setRow("hdr", { value: 1 });
    await reread(game);
    assert.equal(game.ui.commits, commits + 1, "one UI batch");
    assert.equal(input(game, "hdr").props.selected, true, "the row drawn with its value");
    // (every op of the batch is on the changed row's input or under it)
    const row = input(game, "hdr");
    const under = new Set<number>();
    const walk = (n: Node) => { under.add(n.id); for (const c of n.children ?? []) walk(c); };
    walk(row);
    const ops = game.ui.lastBatch ?? [];
    assert.ok(ops.length > 0, "the batch changes something");
    for (const op of ops)
      assert.ok(op[0] === "style" || op[0] === "unstyle" || typeof op[1] !== "number" || under.has(op[1]), `${JSON.stringify(op)}: on the changed row alone`);
  },

  "the mic meter is drawn every frame from the renderer's status, alone: no row is read for it": async (game: Game,
    assert: Assert) => {
    await started(game, [
      { page: "audio", kind: "button", key: "test_microphone", label: "Test microphone", opens: "" },
      { page: "audio", kind: "toggle", key: "mute_in_background", label: "Mute in background", opens: "" },
    ]);
    await showTab(game, TABS.findIndex((t) => t.key === "audio"));
    await game.frames(2, { dt: 0 });
    for (const [f, level] of [10, 20, 30].entries()) {
      const reads = game.menu.reads.rows;
      const commits = game.ui.commits;
      game.menu.status({ micState: 1 | 2 | 8, micLevels: [level * 10, level * 10] });
      game.menu.setRow("mute_in_background", { value: f % 2 });   // (not live: not read in these frames)
      await game.frames(1, { dt: 0 });
      assert.equal(game.menu.reads.rows - reads, 0, `frame ${f + 1}: no row read`);
      const text = `Microphone level: Testing: ${level}% -> ${level}%`;
      assert.ok(shows(game, text), `frame ${f + 1}: the meter's new level drawn`);
      assert.equal(game.ui.commits, commits + 1, `frame ${f + 1}: one UI batch`);
      const label = game.ui.find(text);
      const line = page(game).find((n) => n.id === label.parent);
      const under = new Set<number>();
      const walk = (n: Node) => { under.add(n.id); for (const c of n.children ?? []) walk(c); };
      walk(line);
      // (the other row's change is pushed: its own line is drawn again too, and nothing else)
      const byId = new Map(page(game).map((n) => [n.id, n]));
      let other = input(game, "mute_in_background");
      while (other.parent !== line.parent && byId.has(other.parent)) other = byId.get(other.parent);
      walk(other);
      for (const op of game.ui.lastBatch ?? [])
        assert.ok(op[0] === "style" || op[0] === "unstyle" || typeof op[1] !== "number" || under.has(op[1]), `${JSON.stringify(op)}: on the meter's line or the changed row's alone`);
    }
    assert.equal(input(game, "mute_in_background").props.selected, undefined, "the other row as the game pushed it last (0)");
  },

  "a tab switched to before it was made ready keeps the page before until it is whole": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "toggle", key: "vsync", label: "VSync", opens: "" },
      { page: "graphics", kind: "toggle", key: "hdr", label: "HDR", opens: "" },
      { page: "", kind: "tab", key: "audio", label: "Audio", opens: "" },
      { page: "audio", kind: "slider", key: "volume", label: "Volume", opens: "", lo: 0, hi: 2, step: 1 },
      { page: "audio", kind: "toggle", key: "mute_in_background", label: "Mute in background", opens: "" },
    ]);
    const before = drawnKeys(game);
    assert.deepEqual(before, ["vsync", "hdr"]);
    // (the Controller speaker link goes after Audio output, which this test has not: at the top's end, where the
    //  layout's own lines come before the rows of the same order)
    const after = ["controller_speaker", "volume", "mute_in_background"];
    game.ui.change(game.ui.find({ kind: "Tabs" }), 1);
    const seen: string[][] = [];
    for (let f = 0; f < 5; f++) {
      await game.frames(1, { dt: 0 });
      seen.push(drawnKeys(game));
    }
    for (const [f, keys] of seen.entries())
      assert.ok(JSON.stringify(keys) === JSON.stringify(before) || JSON.stringify(keys) === JSON.stringify(after),
        `frame ${f + 1}: one page whole, the one before or the new one: ${JSON.stringify(keys)}`);
    const first = seen.findIndex((k) => JSON.stringify(k) === JSON.stringify(after));
    assert.ok(first >= 0, `the new page whole (frames: ${JSON.stringify(seen)})`);
    assert.ok(seen.slice(first).every((k) => JSON.stringify(k) === JSON.stringify(after)), "and the page before never again");
  },

  "a tab switched to by its keys gives the focus to its first row, not the tab panel": async (game: Game, assert: Assert) => {
    await started(game, menuDecls(game));
    const tabs = game.ui.find({ kind: "Tabs" });
    game.ui.nav("tabNext");
    await drawn(game);
    const f = game.ui.focused().control;
    assert.ok(f !== null && f !== tabs.id, `a row has the focus: ${f}`);
    assert.equal(game.ui.find({ kind: "Tabs" }).props.selected, 1, "the second tab");
    const first = drawnKeys(game).find((k) => !k.startsWith("@"));
    assert.equal(f, input(game, first!).id, `the tab's first row, ${first}`);
  },

  "the focus moved past the page's view scrolls it there, eased, the next row's room under it": async (game: Game,
    assert: Assert) => {
    await started(game, menuDecls(game));
    const scroll = game.ui.findAll({ kind: "Scroll" })[0];
    for (let i = 0; i < 25; i++)
      game.ui.nav("down");
    const { offset, target } = game.ui.scroll(scroll);
    assert.ok(target > offset, `it eases there: ${offset} to ${target}`);
    await game.frames(30);
    const now = game.ui.scroll(scroll);
    assert.ok(Math.abs(now.offset - now.target) < 0.01, `there: ${JSON.stringify(now)}`);
    // (the focused row wholly in the view, at its bottom: the least scroll that shows it)
    const view = game.ui.layout(scroll);
    const row = game.ui.layout(game.ui.focused().control);
    const top = row.y - view.y - now.offset;
    assert.ok(top >= -0.5 && top + row.height <= view.height + 0.5, `in the view: ${top} ${row.height} ${view.height}`);
    // (and the next row's room under it, REVEAL_MARGIN (68), no more: the row past it shows)
    const margin = Math.min(68, (view.height - row.height) / 2);
    assert.ok(Math.abs(top + row.height + margin - view.height) < 1.5, `a row's room under it: ${top} ${row.height} ${view.height}`);
  },

  "the pointer hovers a row and leaves it, and the focus stays where the keys left it": async (game: Game,
    assert: Assert) => {
    await started(game, menuDecls(game));
    game.ui.nav("down");
    const focus = game.ui.focused().control;
    const other = input(game, drawnKeys(game).filter((k) => !k.startsWith("@"))[3]);
    game.ui.hover(other);
    assert.equal(game.ui.hovered(), other.id, "hovered");
    assert.equal(game.ui.focused().control, focus, "the focus stays");
    assert.ok(game.ui.focused().pointer, "the pointer's mode");
    game.ui.hover(null);
    assert.equal(game.ui.hovered(), null, "left");
    game.ui.nav("down");
    assert.ok(!game.ui.focused().pointer, "a key: the keys' mode again");
  },

  "a choice clicked opens as a dropdown, and an option clicked is chosen": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "choice", key: "msaa", label: "Anti-aliasing", opens: "", lo: 0, hi: 3, step: 1,
        choices: ["Off", "2x", "4x", "A very long value that is far wider than the control it is shown in, cut short"] },
    ]);
    const asked = () => (game.menu.asked as string[]).filter((a) => a.startsWith("set msaa"));
    const c = input(game, "msaa");
    game.ui.click(c);
    const d = game.ui.dropdown();
    assert.ok(d && d.control === c.id, `open: ${JSON.stringify(d)}`);
    const box = game.ui.layout(c);
    assert.ok(d.width <= box.width * 2 + 1, "as wide as its control");
    assert.deepEqual(asked(), [], "opening it changes nothing");
    game.ui.pick(2);
    await drawn(game);
    assert.equal(game.ui.dropdown(), null, "closed");
    assert.deepEqual(asked(), ["set msaa 2"], "4x chosen");
    // (open again, Back closes it, choosing nothing)
    game.ui.click(c);
    assert.ok(game.ui.dropdown(), "open again");
    game.ui.nav("back");
    assert.equal(game.ui.dropdown(), null, "Back closes it");
    assert.deepEqual(asked(), ["set msaa 2"], "and chooses nothing");
  },

  "a choice opened with Enter: Down moves, Enter picks; Back cancels": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "choice", key: "msaa", label: "Anti-aliasing", opens: "", lo: 0, hi: 3, step: 1,
        choices: ["Off", "2x", "4x", "8x"] },
    ]);
    const asked = () => (game.menu.asked as string[]).filter((a) => a.startsWith("set msaa"));
    const c = input(game, "msaa");
    // (the page's only row: where the focus starts, or where Down from none puts it)
    if (game.ui.focused().control === null)
      game.ui.nav("down");
    assert.equal(game.ui.focused().control, c.id, "the choice has the focus");
    game.ui.nav("confirm");
    const d = game.ui.dropdown();
    assert.ok(d && d.control === c.id, `open: ${JSON.stringify(d)}`);
    assert.equal(d.cursor, 0, "the cursor on its value");
    assert.deepEqual(asked(), [], "opening it changes nothing");
    game.ui.nav("down");
    game.ui.nav("down");
    assert.equal(game.ui.dropdown().cursor, 2, "Down moves the cursor");
    game.ui.nav("confirm");
    await drawn(game);
    assert.equal(game.ui.dropdown(), null, "closed");
    assert.deepEqual(asked(), ["set msaa 2"], "4x chosen");
    assert.equal(game.ui.focused().control, c.id, "the focus stays on the row");
    // (open again, Down, then Back: closed, nothing chosen)
    game.ui.nav("confirm");
    game.ui.nav("down");
    game.ui.nav("back");
    assert.equal(game.ui.dropdown(), null, "Back closes it");
    assert.deepEqual(asked(), ["set msaa 2"], "and chooses nothing");
  },
  "Up from a tab's first row reaches its title in the tab bar, and Down comes back": async (game: Game, assert: Assert) => {
    await started(game, menuDecls(game));
    const tabs = game.ui.find({ kind: "Tabs" });
    // (the page's first row: where the focus starts, or where Down from none puts it)
    if (game.ui.focused().control === null)
      game.ui.nav("down");
    const first = game.ui.focused().control;
    assert.ok(first !== null && first !== tabs.id, `a row has the focus: ${first}`);
    // (the search is the page's first thing, over its rows: Up reaches it, then the tab bar; Down passes it)
    game.ui.nav("up");
    assert.equal(focusedKey(game), "@search", "the search");
    game.ui.nav("up");
    assert.equal(game.ui.focused().control, tabs.id, "the tab bar");
    game.ui.nav("down");
    assert.equal(game.ui.focused().control, first, "the first row again");
    // (Right on the tab bar: the next tab, the focus staying on the bar (the real game moved it to the new tab's first
    //  row, so a second Right stepped that row's value); Down: the new tab's first row)
    game.ui.nav("up");
    game.ui.nav("up");
    game.ui.nav("right");
    await drawn(game);
    assert.equal(game.ui.find({ kind: "Tabs" }).props.selected, 1, "the next tab");
    assert.equal(game.ui.focused().control, tabs.id, "still the tab bar");
    game.ui.nav("right");
    await drawn(game);
    assert.equal(game.ui.find({ kind: "Tabs" }).props.selected, 2, "and the one after");
    game.ui.nav("left");
    await drawn(game);
    assert.equal(game.ui.find({ kind: "Tabs" }).props.selected, 1, "Left: back one");
    game.ui.nav("down");
    const row = game.ui.focused().control;
    assert.ok(row !== tabs.id && row === input(game, drawnKeys(game).find((k) => !k.startsWith("@"))!).id,
      "Down: the tab's first row");
  },

  "keys and pad reach every control of every tab and page: Up, Down, Left and Right, no pointer": async (game: Game,
    assert: Assert) => {
    // (a control beside a Slider or a Choice was reached only by the pointer: Left and Right step their value; the walk
    //  is game.ui.reachable's, Left and Right not tried on them)
    await started(game, menuDecls(game));
    const missed = (where: string) => {
      const r = game.ui.reachable({ surface: "settings" });
      assert.ok(r.reached.length > 0, `${where}: the walk reached some control`);
      assert.deepEqual(r.missed.map((n: Node) => n.props?.focusKey ?? n.props?.label ?? n.kind), [],
        `${where}: the controls the keys and pad never reach`);
    };
    for (const [i, tab] of TABS.entries()) {
      if (tab.key === "mods")
        continue;   // (system/mods-tab's own: its tests walk it)
      await showTab(game, i);
      missed(`the ${tab.key} tab`);
    }
    for (const l of links()) {
      const at = TABS.findIndex((x) => x.key === l.from);
      if (at < 0)
        continue;
      await showTab(game, at);
      await press(game, l.link);
      missed(`the ${l.opens} page`);
      await press(game, "@back");
    }
  },

  "the Compact menu key is a Keybind: the key pressed is bound, Delete clears it, and its default comes back": async (
    game: Game, assert: Assert) => {
    await started(game, [{ page: "controls", section: "keyboard_mouse", kind: "keybind", key: "compact_menu_key",
      label: "Compact menu key", default: "RShift" }]);
    await showTabOf(game, "controls");
    const key = () => input(game, "compact_menu_key");
    assert.equal(key().kind, "Keybind", "a key listened for, not a list of two");
    assert.equal(key().value, "RShift", "its default");
    game.ui.change(key(), "F3");
    await reread(game);
    assert.equal(key().value, "F3", "any key a binding takes");
    game.ui.change(key(), "");
    await reread(game);
    assert.equal(key().value, "", "Delete while it listens: none");
    game.ui.reset(key());
    await reread(game);
    assert.equal(key().value, "RShift", "Delete on it: its default again");
  },

  "the Upscaler row lists the engines, Off first and no native AA, however many upscalers are declared":
  async (game: Game, assert: Assert) => {
    // (the graphics mod's list, then one more: an upscaler added after must not turn the row back into the plain list)
    const choices = ["Game's own", "NVIDIA DLSS", "NVIDIA DLAA", "AMD FSR 3.1", "AMD FSR 4", "AMD FSR 4 Native AA",
      "Off (no upscaling)", "Intel XeSS", "Intel XeSS Native AA", "Snapdragon GSR 2"];
    for (const list of [choices, [...choices, "One more"]]) {
      await started(game, [
        { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
        { page: "graphics", kind: "choice", key: "dlss", label: "Upscaler", opens: "", lo: 0, hi: list.length - 1, step: 1,
          default: 0, choices: list, notPickable: [] },
      ]);
      await showTabOf(game, "graphics");
      const options = input(game, "dlss").props.options as string[];
      assert.deepEqual(options, ["Off (no upscaling)", "Game's own", "NVIDIA DLSS", "AMD FSR 3.1", "AMD FSR 4",
        "Intel XeSS", "Snapdragon GSR 2", ...list.slice(10)], `${list.length} upscalers declared`);
    }
  },

  "Render resolution displayed choices and actions match renderer snap_render across all upscalers": async (game: Game, assert: Assert) => {
    const choices = ["Auto (dynamic)", "100%", "75%", "67%", "50%", "58%", "33%", "42%", "83%", "92%"];
    const dlssDecl = {
      page: "graphics", kind: "choice", key: "dlss", label: "Upscaler", opens: "",
      lo: 0, hi: 8, step: 1, default: 0,
      choices: ["Game's own", "NVIDIA DLSS", "NVIDIA DLAA", "AMD FSR 3.1", "AMD FSR 4", "AMD FSR 4 Native AA",
        "Off (no upscaling)", "Intel XeSS", "Intel XeSS Native AA"],
      notPickable: [],
    } as any;
    const resDecl = {
      page: "graphics", kind: "choice", key: "resolution", label: "Render resolution", opens: "",
      lo: 0, hi: 9, step: 1, default: 0, choices, notPickable: [],
    } as any;

    // Effective renderer scale in percent matching C++ effective_resolution_scale() / temporal_full_scale():
    const effectivePercent = (upscaler: number, res: number): number =>
      isFullScaleUpscaler(upscaler) ? 100 : (RESOLUTION_PERCENT[snapRenderResolution(upscaler, res)] ?? 0);

    const cases: {
      name: string;
      upscaler: number;
      wantLabels: string[];
      wantPercents: number[];
    }[] = [
      {
        name: "Game's own",
        upscaler: UPSCALER.GAME,
        wantLabels: ["50%", "67%", "75%", "100%"],
        wantPercents: [50, 67, 75, 100],
      },
      {
        name: "Off",
        upscaler: UPSCALER.OFF,
        wantLabels: ["33%", "50%", "67%", "75%", "100%"],
        wantPercents: [33, 50, 67, 75, 100],
      },
      {
        name: "AMD FSR 3.1",
        upscaler: UPSCALER.FSR3,
        wantLabels: ["33%", "50%", "58%", "67%", "75%", "83%", "92%", "100%"],
        wantPercents: [33, 50, 58, 67, 75, 83, 92, 100],
      },
      {
        name: "NVIDIA DLSS",
        upscaler: UPSCALER.DLSS,
        wantLabels: ["33%", "50%", "58%", "67%", "75%", "83%", "92%", "100% (DLAA)"],
        wantPercents: [33, 50, 58, 67, 75, 83, 92, 100],
      },
      {
        name: "NVIDIA DLAA",
        upscaler: UPSCALER.DLAA,
        wantLabels: ["33%", "50%", "58%", "67%", "75%", "83%", "92%", "100% (DLAA)"],
        wantPercents: [33, 50, 58, 67, 75, 83, 92, 100],
      },
      {
        name: "AMD FSR 4",
        upscaler: UPSCALER.FSR4,
        wantLabels: ["33%", "50%", "58%", "67%", "75%", "83%", "92%", "100% (FSR 4 Native AA)"],
        wantPercents: [33, 50, 58, 67, 75, 83, 92, 100],
      },
      {
        name: "AMD FSR 4 Native AA",
        upscaler: UPSCALER.FSR4_AA,
        wantLabels: ["33%", "50%", "58%", "67%", "75%", "83%", "92%", "100% (FSR 4 Native AA)"],
        wantPercents: [33, 50, 58, 67, 75, 83, 92, 100],
      },
      {
        name: "Intel XeSS",
        upscaler: UPSCALER.XESS,
        wantLabels: ["33%", "50%", "58%", "67%", "75%", "83%", "92%", "100% (XeSS Native AA)"],
        wantPercents: [33, 50, 58, 67, 75, 83, 92, 100],
      },
      {
        name: "Intel XeSS Native AA",
        upscaler: UPSCALER.XESS_AA,
        wantLabels: ["33%", "50%", "58%", "67%", "75%", "83%", "92%", "100% (XeSS Native AA)"],
        wantPercents: [33, 50, 58, 67, 75, 83, 92, 100],
      },
    ];

    // Pure check: every displayed choice's action produces the exact renderer scale it displays (never 0 Auto or 42%).
    for (const c of cases) {
      const built = resolutionChoices(resDecl, c.upscaler, 3);
      assert.deepEqual(built.choices.map((x) => x.label), c.wantLabels, `${c.name}: displayed labels`);
      assert.deepEqual(built.choices.map((x) => x.percent), c.wantPercents, `${c.name}: strictly ascending percents`);
      for (const ch of built.choices) {
        const nextUpscaler = ch.upscaler ?? c.upscaler;
        const nextRes = ch.resolution ?? 3;
        assert.notEqual(ch.resolution, 0, `${c.name}: never offers Auto (0)`);
        assert.notEqual(ch.resolution, 7, `${c.name}: never offers unsupported fixed 42% (7)`);
        assert.equal(effectivePercent(nextUpscaler, nextRes), ch.percent,
          `${c.name} -> ${ch.label}: resulting renderer scale matches displayed choice`);
      }
      if (isFullScaleUpscaler(c.upscaler))
        assert.equal(built.index, built.choices.length - 1, `${c.name}: Native mode selects Native choice`);
    }

    // Unsupported saved value snaps selection to the actual renderer scale (e.g. Game's own with saved 83% -> 75%).
    assert.equal(resolutionChoices(resDecl, UPSCALER.GAME, 8).index, 2, "Game's own snaps saved 83% (8) to 75% (index 2)");
    assert.equal(resolutionChoices(resDecl, UPSCALER.DLSS, 1).index, 6, "DLSS snaps saved 100% (1) to 92% (index 6)");
    assert.deepEqual(valuesOf(resDecl, 64, 4, UPSCALER.GAME), [4, 3, 2, 1], "valuesOf(GAME) returns supported fixed stops");
    assert.deepEqual(valuesOf(resDecl, 64, 4, UPSCALER.FSR3), [6, 4, 5, 3, 2, 8, 9, 1], "valuesOf(FSR3) returns supported stops");

    // Host/renderer-supplied labels passed into resolutionChoices are preserved (e.g. DLSS mode names).
    const namedLabels = ["Ultra Performance (33%)", "Performance (50%)", "Balanced (58%)", "Quality (67%)", "75%", "83%", "92%"];
    const withNamed = resolutionChoices({ ...resDecl, choices: [] }, UPSCALER.DLSS, 3, (s) => s, namedLabels);
    assert.deepEqual(withNamed.choices.map((x) => x.label), [...namedLabels, "100% (DLAA)"],
      "resolutionChoices preserves renderer-supplied stop labels");

    // Gating Native AA entry/exit when Upscaler (`dlss`) is locked or fixed.
    const lockedDlss = resolutionChoices(resDecl, UPSCALER.DLSS, 3, (s) => s, undefined, false);
    assert.deepEqual(lockedDlss.choices.map((x) => x.label), ["33%", "50%", "58%", "67%", "75%", "83%", "92%"],
      "locked dlss omits Native (DLAA) on DLSS");
    const lockedDlaa = resolutionChoices(resDecl, UPSCALER.DLAA, 3, (s) => s, undefined, false);
    assert.deepEqual(lockedDlaa.choices.map((x) => x.label), ["100% (DLAA)"],
      "locked dlss keeps only Native (DLAA) on DLAA");

    // Live UI wiring: switching Upscaler updates displayed Render resolution stops and Native/DLAA actions.
    await started(game, [dlssDecl, resDecl]);
    game.menu.setRow("dlss", { value: UPSCALER.GAME });
    game.menu.setRow("resolution", { value: 3 });
    await reread(game);
    assert.deepEqual(input(game, "resolution").props.options, ["50%", "67%", "75%", "100%"], "Game's own rendered stops");
    assert.equal(input(game, "resolution").value, 1, "67% is index 1 under Game's own");

    // 3D size notes (`noteWhen` / `withNote`) flow through ResolutionRow for each supported stop.
    game.menu.declare([dlssDecl, {
      ...resDecl,
      noteWhen: [
        { when: "value == 1", text: "3840x2160" },
        { when: "value == 2", text: "2880x1620" },
        { when: "value == 3", text: "2560x1440" },
        { when: "value == 4", text: "1920x1080" },
      ],
    }]);
    game.menu.setRow("dlss", { value: UPSCALER.GAME });
    game.menu.setRow("resolution", { value: 3 });
    await drawn(game);
    assert.deepEqual(input(game, "resolution").props.options, [
      "50% (1920x1080)", "67% (2560x1440)", "75% (2880x1620)", "100% (3840x2160)",
    ], "ResolutionRow appends 3D size notes via withNote");
    game.menu.declare([dlssDecl, resDecl]);
    game.menu.setRow("dlss", { value: UPSCALER.GAME });
    game.menu.setRow("resolution", { value: 3 });
    await drawn(game);

    // Switch to DLSS: shows 33%..92% + Native (DLAA), selecting Native sets dlss=DLAA without overwriting resolution.
    game.menu.setRow("dlss", { value: UPSCALER.DLSS });
    await reread(game);
    const dlssRes = input(game, "resolution");
    assert.deepEqual(dlssRes.props.options, ["33%", "50%", "58%", "67%", "75%", "83%", "92%", "100% (DLAA)"],
      "DLSS rendered stops include Native (DLAA)");
    assert.equal(dlssRes.value, 3, "67% is index 3 under DLSS");
    const askedBeforeNative = (game.menu.asked as string[]).length;
    game.ui.change(dlssRes, 7);
    await reread(game);
    assert.deepEqual((game.menu.asked as string[]).slice(askedBeforeNative), [`set dlss ${UPSCALER.DLAA}`],
      "picking Native (DLAA) switches dlss to DLAA and preserves saved resolution");

    // Reset on Render resolution resets to fixed 67% (3), never 0 (Auto / DRS On).
    game.menu.setRow("dlss", { value: UPSCALER.FSR3 });
    game.menu.setRow("resolution", { value: 6 });
    await reread(game);
    const askedBeforeReset = (game.menu.asked as string[]).length;
    game.ui.reset(input(game, "resolution"));
    await reread(game);
    assert.deepEqual((game.menu.asked as string[]).slice(askedBeforeReset), ["set resolution 3"],
      "Reset sets fixed default 67% (3), never Auto (0)");

    // When on DLAA, picking 50% sets resolution=4 first and switches dlss back to DLSS.
    game.menu.setRow("dlss", { value: UPSCALER.DLAA });
    await reread(game);
    const dlaaRes = input(game, "resolution");
    assert.equal(dlaaRes.value, 7, "DLAA selects Native (DLAA)");
    const askedBeforeStep = (game.menu.asked as string[]).length;
    game.ui.change(dlaaRes, 1);
    await reread(game);
    assert.deepEqual((game.menu.asked as string[]).slice(askedBeforeStep), [
      "set resolution 4",
      `set dlss ${UPSCALER.DLSS}`,
    ], "leaving DLAA for 50% sets resolution=4 then dlss=DLSS");

    // When dlss is locked on DLSS, Native (DLAA) is omitted; on DLAA, ResolutionRow is disabled and reset is a no-op.
    game.menu.setRow("dlss", { value: UPSCALER.DLSS, locked: "Locked upscaler." });
    await reread(game);
    assert.deepEqual(input(game, "resolution").props.options, ["33%", "50%", "58%", "67%", "75%", "83%", "92%"],
      "locked dlss hides Native (DLAA) in UI");
    game.menu.setRow("dlss", { value: UPSCALER.DLAA, locked: "Locked upscaler." });
    await reread(game);
    const lockedDlaaInput = input(game, "resolution");
    assert.deepEqual(lockedDlaaInput.props.options, ["100% (DLAA)"], "locked DLAA shows only Native (DLAA)");
    assert.equal(lockedDlaaInput.props.disabled, true, "locked DLAA disables Render resolution row");

    // Renderer/declaration-supplied stop labels flow through textsOf(d, stops) into ResolutionRow, and empty choices hit host.texts.
    const customChoices = ["Auto (dynamic)", "100%", "75%", "Quality (67%)", "Performance (50%)", "Balanced (58%)",
      "Ultra Performance (33%)", "42%", "83%", "92%"];
    game.menu.declare([dlssDecl, { ...resDecl, choices: customChoices }]);
    game.menu.setRow("dlss", { value: UPSCALER.DLSS, locked: "" });
    game.menu.setRow("resolution", { value: 3 });
    await drawn(game);
    assert.deepEqual(input(game, "resolution").props.options, [
      "Ultra Performance (33%)", "Performance (50%)", "Balanced (58%)", "Quality (67%)", "75%", "83%", "92%",
      "100% (DLAA)",
    ], "ResolutionRow preserves declaration/host labels via textsOf");
    const textReadsBefore = game.menu.reads.texts;
    textsOf({ ...resDecl, choices: [] }, [6, 4, 5, 3, 2, 8, 9]);
    assert.ok(game.menu.reads.texts > textReadsBefore, "textsOf calls host.texts when choices are empty");

    // The Upscaler row lists the engines alone; DLAA shows NVIDIA DLSS (its 100% is on Render resolution).
    game.menu.declare([dlssDecl, resDecl]);
    game.menu.setRow("dlss", { value: UPSCALER.DLAA, locked: "" });
    await drawn(game);
    const ups = input(game, "dlss");
    assert.deepEqual(ups.props.options, ["Off (no upscaling)", "Game's own", "NVIDIA DLSS", "AMD FSR 3.1", "AMD FSR 4",
      "Intel XeSS"], "the Upscaler row lists Off, then the engines alone");
    assert.equal(ups.value, 2, "DLAA shows NVIDIA DLSS");
    const askedBeforeEngine = (game.menu.asked as string[]).length;
    game.ui.change(ups, 2);
    await reread(game);
    assert.deepEqual((game.menu.asked as string[]).slice(askedBeforeEngine), [], "choosing DLSS again keeps DLAA");
    game.ui.change(input(game, "dlss"), 4);
    await reread(game);
    assert.deepEqual((game.menu.asked as string[]).slice(askedBeforeEngine), [`set dlss ${UPSCALER.FSR4}`],
      "another engine is set as it is, scaled");
    // (the fake game's declarations take no notPickable: the list's rule on its own)
    const noNvidia = { ...dlssDecl, notPickable: [1, 2, 4, 5] };
    assert.deepEqual(upscalerEngines(noNvidia, UPSCALER.GAME), [6, 0, 3, 7], "engines that do not run here are left out");
    assert.deepEqual(upscalerEngines(noNvidia, UPSCALER.DLAA), [6, 0, 1, 3, 7], "the engine chosen stays listed");
    assert.deepEqual(upscalerEngines({ ...dlssDecl, notPickable: [1] }, UPSCALER.GAME), [6, 0, 1, 3, 4, 7],
      "an engine whose native AA alone runs here is listed");
    // The engine chosen that cannot run here (Auto picks by the card; NVIDIA's runtime may refuse it) says so.
    const say = (english: string, vars: readonly string[]) => english.replace("%s", vars[0] ?? "");
    const names = ["Game's own", "NVIDIA DLSS"];
    assert.deepEqual(upscalerLabels({ ...dlssDecl, notPickable: [1, 2] }, [0, 1], names, say),
      ["Game's own", "NVIDIA DLSS (not available)"], "DLSS chosen and not running here");
    assert.deepEqual(upscalerLabels({ ...dlssDecl, notPickable: [2] }, [0, 1], names, say), names, "DLSS runs: its name");
    assert.deepEqual(upscalerLabels({ ...dlssDecl, notPickable: [1] }, [0, 1], names, say), names,
      "its native AA runs: its name");
  },
};
