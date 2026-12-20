// The Insert menu's layout, the menu mod's own: its tabs, the pages their links open, and on each its headings in
// order, its links to pages and its own lines. No row is named here: each goes where its setting's declaration's
// `place` says (game/mods/<area>/mod.toml for Longshot's own rows, any mod's the same way), laid out by view.ts
// laidOut. A link or line here is placed as a row is: in the section of the heading before it (the page's top before
// the first), after or before a row or link of its page, by its order. Two lines are the menu's own: the Microphone
// level meter (the renderer's status) and the empty Play recording page's line.
// Pure data: view.ts reads it, the tests check it.

/** Where a link or one of the menu's own lines goes, as a row's place says it: after or before a row or link of its
 *  page, else at its section's end; several at one anchor or section end by their order (lower first, 0 not given). */
interface Placed {
  readonly after?: string;
  readonly before?: string;
  readonly order?: number;
}

/** One line of a page the menu makes itself: a heading (a section starts), a link to a page, or one of its own lines. */
export type Entry =
  | { readonly heading: string; readonly label: string }
  | Placed & { readonly link: string; readonly opens: string; readonly label: string; readonly help?: string;
      /** A row's key: the link shows only while that row is shown and on (DLSS 5 settings, while DLSS 5 is). */
      readonly shownWith?: string;
      /** A row's key: the link shows that row's value (while it is not locked). */
      readonly value?: string;
      /** A page of the layout: the link shows how many of its rows are on, of how many ("3 / 11"). */
      readonly count?: string;
      /** With shownWith: the link shows while that row is shown, whatever its value (Ray tracing settings, while the
       *  Ray tracing row is: the GPU can trace rays) */
      readonly whateverValue?: boolean }
  | Placed & { readonly own: "microphone_level" | "no_recordings" };

/** A tab of the strip, or a page a link opens: its id, its title (a key in English), its own lines. */
export interface Panel {
  readonly key: string;
  readonly label: string;
  readonly entries: readonly Entry[];
  /** Its rows drawn as the kit's Checklist: what Link has, a row each (the inventory's pages). */
  readonly checklist?: boolean;
  /** A page that holds a tab's section: the rows whose place names that tab and section are laid out on this page, and
   *  the rows placed after or before one of them (view.ts laidOut). A row's place stays as its mod declares it. */
  readonly from?: { readonly tab: string; readonly section: string };
}

/** The tabs, in the strip's order (the Mods tab's body is system/mods-tab's slot). */
export const TABS: readonly Panel[] = [
  { key: "graphics", label: "Graphics", entries: [
    { heading: "resolution", label: "Resolution and upscaling" },
    { link: "dlss5_settings", opens: "dlss5_settings", label: "DLSS 5 settings", shownWith: "dlss5", after: "dlss5",
      value: "dlss5_preset",
      help: "[EXPERIMENTAL] Opens the DLSS 5 page: the DLSS 5 preset, model resolution, detail and colour strength, style, the model's strengths, the skin mask, the highlight guard and, on an RTX 50 card with both files, the DLSS 5 model." },
    { heading: "framegen", label: "Frame generation and latency" },
    { heading: "screen", label: "Screen" },
    // (the rest on pages of their own, each a section of this tab's rows (PAGES' `from`))
    { heading: "more", label: "More graphics settings" },
    { link: "graphics_hdr", opens: "graphics_hdr", label: "HDR", value: "hdr",
      help: "HDR: on or off, paper white, peak brightness, contrast and the tone mapper." },
    { link: "graphics_post", opens: "graphics_post", label: "Post-processing", value: "reshade_preset",
      help: "Post-processing: the ReShade presets." },
    { link: "graphics_detail", opens: "graphics_detail", label: "Detail",
      help: "Detail: texture filtering, grass, shadows and the simulated turf." },
    { link: "graphics_accessibility", opens: "graphics_accessibility", label: "Accessibility", value: "colour_vision",
      help: "Accessibility: colour vision correction." },
    { link: "graphics_gpu", opens: "graphics_gpu", label: "GPU and memory",
      help: "GPU and memory: the graphics card, the headset, and Xbox <5 GB Dev Mode memory caps." },
  ] },
  { key: "audio", label: "Audio", entries: [
    { link: "controller_speaker", opens: "controller_speaker", label: "Controller speaker", after: "audio_output",
      help: "Plays Navi and other game sounds on a DualSense's own speaker, or on headphones in its jack: which sounds, and how loud. The controller must be on a USB cable, or on Bluetooth with DualSense HD Haptics on. It also works through a Pico 2 W dongle running DS5Dongle (awalol)." },
    { own: "microphone_level", after: "test_microphone" },
  ] },
  { key: "gameplay", label: "Gameplay", entries: [
    { link: "discord_settings", opens: "discord_settings", label: "Discord status", before: "bug_report", order: 650,
      help: "Opens the Discord status page: the status's text, its picture and the picture's text, the Discord application it shows as, and whether other mods may set it. The Discord status mod's switch is its line on the Mods tab." },
    // (the menu's own look and the languages)
    { heading: "interface", label: "Interface" },
  ] },
  // (a section for each input a row changes: General what every way of playing shares, its first line the page of
  //  every binding; the keyboard's and the mouse's rows are one section, the menu's keys with them)
  { key: "controls", label: "Controls", entries: [
    { heading: "general", label: "General" },
    { link: "controls_page", opens: "controls_page", label: "Controls", value: "layout_preset",
      help: "The layout preset, the button prompts, and which gamepad button and which keys press each of the Switch's buttons." },
    { heading: "controller", label: "Controller" },
    { link: "motion", opens: "motion", label: "Motion", order: 100, value: "motion_controls",
      help: "Motion controls: aiming with the controller's gyroscope, its sensitivity and its inverts." },
    { heading: "keyboard_mouse", label: "Keyboard + Mouse" },
  ] },
  { key: "nfc", label: "NFC", entries: [] },
  { key: "mods", label: "Mods", entries: [] },
  { key: "debug", label: "Debug", entries: [
    // (the cheats on a page of their own, Debug's first line)
    { link: "cheats", opens: "cheats", label: "Cheats", value: "debug_tools" },
    // (the FPS counter's rows after it (their mod's place), then its details' page)
    { link: "fps_details", opens: "fps_details", label: "FPS counter details", after: "fps_counter_size",
      help: "Which lines the FPS counter's Dev level shows, and whether the version and hardware show at every level." },
    // (the Developer workaround rows on a page of their own)
    { link: "developer", opens: "developer", label: "Developer",
      help: "Workarounds to try when a helper asks you to." },
    { heading: "input_recording", label: "Input recording" },
    { link: "play_recording", opens: "recordings", label: "Play recording", after: "record_input" },
  ] },
];

/** The pages the links open. */
export const PAGES: readonly Panel[] = [
  { key: "motion", label: "Motion", entries: [] },
  { key: "controller_speaker", label: "Controller speaker", entries: [] },
  { key: "fps_details", label: "FPS counter details", entries: [] },
  { key: "dlss5_settings", label: "DLSS 5 settings", entries: [] },
  { key: "recordings", label: "Play recording", entries: [
    { own: "no_recordings", after: "last_recording" },
  ] },
  { key: "sim_turf_settings", label: "Simulated turf", entries: [] },
  { key: "graphics_hdr", label: "HDR", from: { tab: "graphics", section: "hdr" }, entries: [] },
  { key: "graphics_post", label: "Post-processing", from: { tab: "graphics", section: "post_processing" }, entries: [] },
  { key: "graphics_detail", label: "Detail", from: { tab: "graphics", section: "detail" }, entries: [
    { link: "sim_turf_settings", opens: "sim_turf_settings", label: "Simulated turf", order: 1000,
      value: "sim_turf_actor_preset",
      help: "Opens the Simulated turf page: the grass drawn around Link, its renderer, preset, density, reach and where it fades." },
    { link: "fog_settings", opens: "fog_settings", label: "Volumetric Fog", after: "sim_turf_settings",
      help: "Opens the Volumetric Fog settings." },
    { link: "ray_tracing_settings", opens: "ray_tracing_settings", label: "Ray tracing settings", after: "ray_tracing_preset", order: 1001,
      shownWith: "ray_tracing_preset", whateverValue: true,
      help: "[EXPERIMENTAL] Opens the Ray tracing settings page: ambient occlusion, sun and lamp shadows, global illumination, lantern lights and reflections, each set on its own." },
  ] },
  { key: "graphics_accessibility", label: "Accessibility", from: { tab: "graphics", section: "accessibility" },
    entries: [] },
  { key: "graphics_gpu", label: "GPU and memory", from: { tab: "graphics", section: "gpu" }, entries: [
    { heading: "xbox_5gb_memory", label: "Xbox <5 GB memory limits" },
  ] },
  { key: "developer", label: "Developer", from: { tab: "debug", section: "developer" }, entries: [] },
  { key: "fog_settings", label: "Volumetric Fog", entries: [
    { heading: "fog_ground", label: "Ground fog" },
    { heading: "fog_sky", label: "Sky fog" },
  ] },
  { key: "ray_tracing_settings", label: "Ray tracing settings", entries: [] },
  { key: "discord_settings", label: "Discord status", entries: [] },
  // (the bindings on two pages of their own, the keyboard's and the controller's (the grid of every input on one line
  //  did not fit); the Controls page keeps the general rows, and Reset to defaults and the toggles at its end)
  { key: "controls_page", label: "Controls", entries: [
    { link: "controls_keys", opens: "controls_keys", label: "Keyboard", after: "button_prompts",
      help: "Which two keys press each of the Switch's buttons, and each control's Toggle." },
    { link: "controls_pad", opens: "controls_pad", label: "Controller", after: "controls_keys",
      help: "Which two gamepad buttons press each of the Switch's buttons, and each control's Toggle." },
    { heading: "bindings", label: "Controls" },
  ] },
  // (the cheats grouped by what they act on, the inventory on pages of its own, one a category)
  { key: "cheats", label: "Cheats", entries: [
    { link: "inventory", opens: "inventory", label: "Inventory", after: "debug_tools", shownWith: "debug_tools",
      help: "What Link has: his equipment, items, masks, upgrades and quest things, each to give, take or count." },
    { heading: "link", label: "Link" },
    { heading: "movement", label: "Movement" },
    { heading: "world", label: "World" },
  ] },
  { key: "inventory", label: "Inventory", entries: [
    { link: "inv_equipment", opens: "inv_equipment", label: "Equipment", count: "inv_equipment" },
    { link: "inv_items", opens: "inv_items", label: "Items", count: "inv_items" },
    { link: "inv_masks", opens: "inv_masks", label: "Masks", count: "inv_masks" },
    { link: "inv_upgrades", opens: "inv_upgrades", label: "Upgrades", count: "inv_upgrades" },
    { link: "inv_quest", opens: "inv_quest", label: "Quest", count: "inv_quest" },
  ] },
  { key: "inv_equipment", label: "Equipment", checklist: true, entries: [
    { heading: "swords", label: "Swords" },
    { heading: "shields", label: "Shields" },
    { heading: "outfit", label: "Tunics and boots" },
  ] },
  { key: "inv_items", label: "Items", checklist: true, entries: [
    { heading: "ammunition", label: "Ammunition" },
    { heading: "tools", label: "Weapons and tools" },
    { heading: "magic", label: "Magic" },
  ] },
  { key: "inv_masks", label: "Masks", checklist: true, entries: [] },
  { key: "inv_upgrades", label: "Upgrades", checklist: true, entries: [] },
  { key: "inv_quest", label: "Quest", checklist: true, entries: [
    { heading: "stones_medallions", label: "Stones and medallions" },
    { heading: "songs", label: "Songs" },
    { heading: "other", label: "Other" },
  ] },
  { key: "controls_keys", label: "Keyboard", entries: [] },
  { key: "controls_pad", label: "Controller", entries: [] },
];

/** The picking buttons whose row shows the value of the choice they pick from, by the button's key: its page checks
 *  that value. */
export const PICK_VALUES: Readonly<Record<string, string>> = { set_time: "clock_hour" };

/** The menu's own lines' labels and help (keys in English). */
export const OWN = {
  microphone_level: { label: "Microphone level", help: "Shows microphone signal strength, not note recognition.\n\n"
    + "- First percentage: incoming peak before gain.\n"
    + "- Second percentage: peak after Microphone gain, also shown by the bar.\n\n"
    + "At 100% gain they match. Increasing gain also raises noise and can clip the signal." },
  no_recordings: {
    label: "No recordings yet",
    help: "Record input, on the Debug tab, records what you do from Link's next update until you press it again (here too: "
      + "A or Enter starts one). The recordings are listed here, newest first, and kept in your folder, recordings.",
  },
} as const;
