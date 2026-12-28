// The FPS counter's drawing (main.tsx mounts it): up to three Canvases in a column, no plate, drawn as the renderer's
// own counter drew them (vk_stats.cpp draw_fps, before #2434 moved it here), from a frozen longshot/stats
// FrameStats and the mod's settings. The head (the number, the frame generation line, the frame time) and the body
// (the legend, Dev's numbers, the footer) are drawn four times a second; the graph (graph.ts) is
// one strip Canvas drawn when a column comes (longshot/stats history), sliding left by one drift the game moves every
// present (main.tsx), so the graph scrolls smoothly at any frame rate with no script between columns. Every text has the game's outline (d.text's
// shadow), legible over any ground.
//
// The head: the number in even digit cells (tabular: it never shifts as it changes), held on the edge between two rates
// (Steady), "FPS" beside it, the game's own rate under it with frame generation on. Past FPS (the levels): the frame
// time (green, amber or red against the cap's) and its 1% low; the graph of the last 4 s (a column a 62.5 ms slot with
// its slowest frame, an anti-aliased line with a dark line under it over an area fading to the floor, a dashed line at
// the cap's frame time, red dots over spikes); the Breakdown (the frame's parts stacked as bars, the render thread's
// lane, the legend with the values, the GPU's time, shaders built and draws left out); Dev (the renderer's counters).
// At the foot, at Dev or with "Version and hardware at every level": the version, the CPU, GPU and driver, the render
// lines.

import type { DevStats, FrameParts, FrameStats, RenderThreadParts, SystemInfo, SystemLoad } from "longshot";
import { t, t as tr } from "longshot/i18n";   // (tr where plan's own t is the text scale)
import type { Draw, DrawColor } from "longshot/ui";

/** The FPS counter row's levels (its options' indexes). */
export const OFF = 0, FPS = 1, FRAME_TIME = 2, GRAPH = 3, BREAKDOWN = 4, DEV = 5;
/** What stats.frame is asked for at each level (Off asks nothing). */
export const DETAIL = [null, "fps", "frameTime", "graph", "breakdown", "dev"] as const;

/** The Dev lines' toggles, in DevStats' order, then the footer's CPU, GPU and driver, and its render lines. */
export const DEV_KEYS = ["vram_line", "textures_line", "draws_line", "dispatches_line", "render_passes_line",
  "draws_skipped_line", "texture_uploads_line", "pipelines_built_line", "gpu_slot_waits_line", "queue_submits_line",
  "write-backs_line"] as const;
const DEV_FIELDS: readonly (keyof Omit<DevStats, "vramOver" | "nrTime" | "nrVram">)[] = ["vram", "textures", "draws",
  "dispatches", "passes", "skipped", "uploads", "pipelines", "slotWaits", "submits", "writeBacks"];
/** Their names in the grid, short (the details page's rows have the full ones). */
const DEV_SHORT = ["VRAM", "Textures", "Draws", "Dispatches", "Passes", "Skipped", "Uploads", "Pipelines", "Slot waits",
  "Submits", "Write-backs"];
/** The Dev grid's row of DLSS 5's VRAM, under the VRAM line while DLSS 5 runs (DevStats nrVram). */
const NR_VRAM = -3;
/** The grid's order after VRAM, which has a row of its own: pairs that read together. */
const DEV_GRID = [1, 6, 2, 3, 4, 5, 8, 9, 10, 7];

/** What the counter is drawn with: the settings as the player has them. */
export interface Look {
  level: number;
  /** 0 top right, 1 top left, 2 bottom right, 3 bottom left. */
  corner: number;
  /** 0 Auto, 1 Small, 2 Medium, 3 Large. */
  size: number;
  /** The Menu size (the Interface mod's menu_size): 0 Small, 1 Medium, 2 Large. */
  menu: number;
  /** The picture it is drawn on (longshot/ui screen()). */
  screen: Screen;
  /** While the Insert menu is open: how far down the column starts, virtual px (under the banner: underBanner); null
   *  while it is shut. */
  under: number | null;
  footerAlways: boolean;
  /** The Dev lines shown (DEV_KEYS' order). */
  dev: readonly boolean[];
  hardware: boolean;
  renderLines: boolean;
  /** The CPU, GPU, RAM and VRAM lines (fps_counter_load). */
  load: boolean;
}

/** The game's picture: its pixels, and its pixels a virtual px (longshot/ui screen()). */
export interface Screen { width: number; height: number; scale: number }
/** Before the first present: 1080p's. */
export const SCREEN_1080: Screen = { width: 1920, height: 1080, scale: 1 };

/** The Menu size's unit at Small, Medium and Large, a 720-line window's pixels a point (vk_ui_theme.h `unit`). */
const MENU_UNIT = [0.78, 0.9, 1.2];
/** Small, Medium and Large: pixels a point whatever the window. */
const FIXED = [1, 1.5, 2];

/** The counter's size as the renderer drew it before the mod API (gpu/vk/vk_menu.cpp `fps_scale` and vk_ui.h `unit` at
 *  d984fd704^), in the picture's pixels: `px` a point, and `margin` from the screen's edges. Auto is the menu's unit,
 *  the window's height and the Menu size (720 lines at Medium: 0.9); Small, Medium and Large are 1, 1.5 and 2 pixels a
 *  point whatever the window, at most 1.3 a 720th of its height (720p: 1.3). The margin is the menu's: 2.5% of the
 *  height, 5% at the Large menu size. */
export function oldSize(size: number, menu: number, screen: Screen): { px: number; margin: number } {
  const h = screen.height, m = menu >= 0 && menu <= 2 ? Math.trunc(menu) : 1;
  const px = size >= 1 && size <= 3 ? Math.min(FIXED[size - 1], h / 720 * 1.3) : h / 720 * MENU_UNIT[m];
  return { px, margin: h * (m === 2 ? 0.05 : 0.025) };
}
/** The compact menu's scale (game_ui::core::COMPACT_DENSITY). */
const COMPACT = 0.625;
/** Where the counter starts while the Insert menu is open, virtual px from the top: 10 points under the menu's banner,
 *  as the old counter did (vk_menu.cpp draw_fps, `banner_h(c) + 10 * s`); the banner's height the menu's
 *  (game_ui::menu_layout::Screen::banner_h: 52 of its units, or the edge it keeps clear and 36, whichever is more,
 *  smaller in compact). */
export function underBanner(look: Pick<Look, "size" | "menu" | "screen">, compact: boolean): number {
  const h = look.screen.height, m = look.menu >= 0 && look.menu <= 2 ? Math.trunc(look.menu) : 1;
  const unit = h / 720 * MENU_UNIT[m], k = compact ? COMPACT : 1, safe = oldSize(look.size, m, look.screen).margin;
  const banner = Math.round(Math.max(52 * unit * k, safe + 36 * unit * k));
  return banner / (look.screen.scale > 0 ? look.screen.scale : 1) + 10 * scaleOf(look);
}
/** Virtual px a point (oldSize's pixels through the picture's scale). */
export const scaleOf = (look: Pick<Look, "size" | "menu" | "screen">): number =>
  oldSize(look.size, look.menu, look.screen).px / (look.screen.scale > 0 ? look.screen.scale : 1);
/** The margin, virtual px (whole: the mount's). */
export const marginOf = (look: Pick<Look, "size" | "menu" | "screen">): number =>
  Math.round(oldSize(look.size, look.menu, look.screen).margin / (look.screen.scale > 0 ? look.screen.scale : 1));

/** A text's size for its old size: the renderer's were Dear ImGui's (a font's ascent to descent in pixels), UI's are
 *  the font's em, and in the game's menu font the two are one: at the same number, the new counter's FPS line is as wide
 *  as nightly-880's, within a pixel, at each size (1080p, the game against it). */
export const TEXT = 1;
/** Where the glyphs are in their line: a Canvas text's line is 1.3 of its size, the font's own 1, the 0.3 split above
 *  and under it, where Dear ImGui's line was the font's own. So every text is drawn 0.15 of its size higher, and its
 *  glyphs start where the old counter's did (they were 5 to 7 pixels lower at 1080p without it). */
const RISE = 0.15;
/** A Canvas text's options. */
type TextOptions = Parameters<Draw["text"]>[1];
/** The number's and "FPS"'s outline: eight copies round it, near black (vk_menu.cpp draw_fps). */
const RING: DrawColor = "#000000e6";
/** The other texts' soft outline and drop shadow by the text's alpha (vk_menu.cpp Tab::draw: four diagonal copies 0.8
 *  of a step off in black at 160/255 of the text's alpha (200 at least), a copy a step down at 210/255). */
/** By the text's colour and the outline's step: the outline's colour and the drop shadow (made once, given again). */
const soft = new Map<DrawColor | undefined, { faint: DrawColor; drop: { color: DrawColor; y: number } }>();
let softStep = -1;   // (the step the kept ones are for: a new one lets them go)
function softOf(color: DrawColor | undefined, o: number): { faint: DrawColor; drop: { color: DrawColor; y: number } } {
  if (o !== softStep || soft.size >= 64) {
    soft.clear();
    softStep = o;
  }
  let c = soft.get(color);
  if (c === undefined) {
    const alpha = typeof color === "string" && color.length === 9 && color[0] === "#" ? parseInt(color.slice(7), 16) : 255;
    const a = Math.max(200, alpha), hex = (v: number) => Math.round(v).toString(16).padStart(2, "0");
    c = { faint: ("#000000" + hex(a * 160 / 255)) as DrawColor,
      drop: { color: ("#000000" + hex(a * 210 / 255)) as DrawColor, y: o } };
    soft.set(color, c);
  }
  return c;
}
const isDigit = (c: string): boolean => c >= "0" && c <= "9";

/** A text as the old counter drew it: in the game's menu font (the UI's where the player's files have none), its y
 *  the top of the old glyphs (RISE), outlined as the old counter's (`ring`: the number and "FPS", all round; else the
 *  soft outline and its drop shadow), and its digits all one width (vk_menu.cpp Tab: a changing value does not
 *  shift): the font's tabular figures, one Canvas text, where they are one width; else each digit in a cell as wide
 *  as the widest, centred, the rest between them as they are, a Canvas text a piece. `o` is the caller's own, made
 *  for this call: changed in place, and given again for each piece (d.text takes its values as it is called). */
function say(d: Draw, p: Plan, text: string, o: TextOptions, ring = false): void {
  const size = typeof o.size === "number" ? o.size : 0;
  o.font = "game";
  o.y -= RISE * size;
  if (ring) {
    o.shadow = RING;
    o.shadowRing = true;
    o.shadowWidth = p.o;
    d.text(text, o);
    return;
  }
  const sh = softOf(o.color, p.o);
  o.shadow = sh.faint;
  o.shadowWidth = 0.8 * p.o;
  o.dropShadow = sh.drop;
  let digits = false;
  for (let k = 0; k < text.length && !digits; k++)
    digits = isDigit(text[k]);
  if (!digits) {
    d.text(text, o);
    return;
  }
  if (tabularDigits(d, size)) {
    o.tabular = true;
    d.text(text, o);
    return;
  }
  const w = tabWidth(d, text, size), cell = digitCell(d, size);
  let x = o.align === "end" ? o.x - w : o.align === "center" ? o.x - w / 2 : o.x;
  for (let q = 0; q < text.length;) {
    if (isDigit(text[q])) {
      o.x = x + cell / 2;
      o.align = "center";
      d.text(text[q], o);
      x += cell;
      q++;
      continue;
    }
    let e = q + 1;
    while (e < text.length && !isDigit(text[e]))
      e++;
    const run = text.slice(q, e);
    if (run !== " ") {
      o.x = x;
      o.align = "start";
      d.text(run, o);
    }
    x += boldWidth(d, run, size);
    q = e;
  }
}
/** A text's width as say draws it: its digits each a cell (the font's tabular digit, or the widest digit), the rest
 *  measured (a few texts: ".", " ms", "1% low "), so a value that changes four times a second is never measured
 *  itself (each new value a measure, and the widths let go when there are too many). */
function tabWidth(d: Draw, text: string, size: number): number {
  const cell = tabularDigits(d, size) ? boldWidth(d, "0", size, true) : digitCell(d, size);
  let w = 0;
  for (let q = 0; q < text.length;) {
    if (isDigit(text[q])) {
      w += cell;
      q++;
      continue;
    }
    let e = q + 1;
    while (e < text.length && !isDigit(text[e]))
      e++;
    w += boldWidth(d, text.slice(q, e), size);
    q = e;
  }
  return w;
}
/** A text's size, virtual px, for `pt` points at `t` (Plan's): within a Canvas text's 2 to 96. */
export const textPx = (pt: number, t: number): number => Math.min(96, Math.max(2, pt * t));

// (the old counter's colours: its green, amber and red, its soft white texts, their dark outline)
const GREEN: DrawColor = "#48ff6e", AMBER: DrawColor = "#ffc83c", RED: DrawColor = "#ff5f50";
const INK: DrawColor = "#f2f2f2", SOFT: DrawColor = "#d2d2d2", DIM: DrawColor = "#9a9a9a";
const GRADE: readonly DrawColor[] = [GREEN, AMBER, RED];
const RULE: DrawColor = "#ffffff28", FLOOR: DrawColor = "#ffffff3c";

/** The colour grade of a rate against the target's: 0 at it (5% under counts), 1 under it, 2 under two thirds.
 *  No target (Uncapped): against the console's 60. */
export function rateGrade(fps: number, targetMs: number): number {
  const want = targetMs > 0 ? 1000 / targetMs : 60;
  return fps >= want * 0.95 ? 0 : fps >= want * 2 / 3 ? 1 : 2;
}

/** "16.7 ms" ("120 ms" from 100). */
export const msText = (ms: number): string => (ms >= 100 ? ms.toFixed(0) : ms.toFixed(1)) + " ms";
/** The 1% low as a frame time: "1% low 40.0 ms"; "1% low -" with none. */
export const lowText = (fps: number): string => (fps > 0 ? "1% low " + msText(1000 / fps) : "1% low -");
/** The frame generation line in the menu's language: "Base 72, DLSS FG"; "" with it off. */
export function baseText(st: Pick<FrameStats, "frameGeneration" | "gameFps" | "frameGenerationBy">): string {
  if (!st.frameGeneration)
    return "";
  const rate = Math.round(st.gameFps);
  return st.frameGenerationBy ? t("Base %.0f, %s", [rate, st.frameGenerationBy]) : t("Base %.0f", [rate]);
}

/** The number shown for a rate, with hysteresis: it moves only once the rate is HOLD past the number shown, so a rate
 *  on the edge between two (143.5) does not flicker between them at each reading; a real change shows at once. */
export const HOLD = 0.75;
export function steadyRate(shown: number, rate: number): number {
  if (!(rate > 0))
    return 0;
  return shown > 0 && Math.abs(rate - shown) < HOLD ? shown : Math.round(rate);
}
/** The number the counter keeps between readings (steadyRate's `shown`). */
export class Steady {
  shown = 0;
  rate(r: number): number {
    return (this.shown = steadyRate(this.shown, r));
  }
}

/** The parts in the legend's and the stack's order, their names, colours and whether they are waits (graph.ts's
 *  PART_AT and PART_COLOR are the same order: change them together). */
const PARTS: readonly { key: keyof FrameParts; at: number; name: string; color: string; wait: boolean }[] = [
  { key: "game", at: 0, name: "Game", color: "#60a0e8", wait: false },
  { key: "renderer", at: 1, name: "Renderer", color: "#a0c8f5", wait: false },
  { key: "mainThread", at: 6, name: "Game's main thread", color: "#386cc4", wait: true },
  { key: "renderThread", at: 4, name: "Render thread", color: "#a884e6", wait: true },
  { key: "gpuFence", at: 5, name: "GPU fence", color: "#e8483c", wait: true },
  { key: "gpuPresent", at: 2, name: "GPU present", color: "#f69682", wait: true },
  { key: "pacing", at: 3, name: "Pacing", color: "#787878", wait: false },
];
const RT_PARTS: readonly { key: keyof RenderThreadParts; name: string; color: string }[] = [
  { key: "recording", name: "Recording", color: "#a884e6" },
  { key: "gpuSlot", name: "GPU slot", color: "#e8483c" },
  { key: "idle", name: "Idle", color: "#6e6e6e" },
];


/** The footer's lines, by their toggles: the version, the CPU, the GPU, its driver (`sys`, stats.system's; none yet:
 *  left out), the render lines. */
export function footerLines(st: FrameStats, sys: SystemInfo | null, look: Look): string[] {
  if (look.level < DEV && !look.footerAlways)
    return [];
  const out: string[] = [];
  if (sys) {
    out.push(sys.version);
    if (look.hardware)
      out.push(sys.cpu || "-", sys.gpu || "-", sys.driver || "-");
  }
  if (look.renderLines)
    out.push(st.renderSize, st.renderUpscale);
  return out;
}

/** The counter's size in virtual px, and where each part is: what its Canvases are laid out at. */
export interface Plan {
  /** Virtual px a point: of the layout (s), and of a text's size (t: s * TEXT). */
  s: number; t: number; w: number; left: boolean; level: number;
  /** The head's, the graph's (0: none) and the body's (0: none) heights, and where the body's legend starts in it. */
  headH: number;
  /** The load lines' (0: none). */
  loadH: number;
  graphH: number; bodyH: number; bodyTop: number;
  /** The room over the head's texts, virtual px (whole): the number's outline and its glyphs' tops, raised to the old
   *  counter's place (RISE), would pass the head Canvas's top, which cuts them. The column is mounted that much nearer
   *  the edges and padded back on its other sides (main.tsx), so everything is where it was. */
  room: number;
  /** The outline's step, virtual px: a point, a pixel at least (the old counter's `o`). */
  o: number;
  /** The graph's width (the column's from the graph on). */
  gw: number;
  footer: string[];
  /** The Dev grid's rows: [a, b], b -1 a row of its own, -2 the left half alone; a -3 DLSS 5's VRAM (NR_VRAM). */
  devRows: [number, number][];
  rtLane: boolean;
}

/** The Dev lines' layout keeps a line that went wide wide until it fits with room to spare (its value changes every
 *  half second, and it would jump between the two). */
const devWide: boolean[] = [];
/** Each Dev line's width as last worked out, by its name, value and sizes: most of the values stay the same from one
 *  reading to the next, and a width is several measures' lookups. */
const devNeed: { name: string; value: string; t: number; need: number }[] = [];

/** Sizes of the parts, in points (times s). */
const BIG = 28, SMALL = 13, LABEL = 12, ROW = 17, LH = 16, GH = 50, LANE = 30;

export function plan(st: FrameStats, sys: SystemInfo | null, look: Look, measure: (t: string, size: number) => number,
  width: (t: string, size: number) => number,
  digits: number): Plan {
  const s = scaleOf(look), t = s * TEXT, level = look.level, left = (look.corner & 1) === 1;
  const gw = (level >= BREAKDOWN ? 280 : 208) * s, row = ROW * s, lh = LH * s;
  const base = baseText(st);
  const head = 32 * s + (base ? row : 0) + (level >= FRAME_TIME && st.frameMs !== null ? row : 0);
  const rtLane = level >= BREAKDOWN && st.renderThread !== null;
  const graph = level >= GRAPH ? 8 * s + GH * s + (rtLane ? 6 * s + LANE * s : 4 * s) : 0;
  // (the column's height under the head as the renderer's counter had it (vk_menu.cpp draw_fps `h`), the room it left
  //  under the legend too: the footer at the same place, the column as tall at a bottom corner. The graph's 62 points,
  //  the render thread's lane 36 and its legend 6 lines (of which it uses 5), the legend 10 points under the graph,
  //  its 11 lines and 12 points)
  const load = look.load ? LOAD_LINES * ROW * s : 0;
  let body = 0;
  if (level >= GRAPH)
    body += 62 * s;
  if (level >= BREAKDOWN)
    body += (rtLane ? 36 * s + 6 * lh : 0) + 10 * s + 11 * lh + 12 * s;
  // (DLSS 5 evaluating, at Dev: its GPU time under the GPU's, its VRAM under the VRAM line)
  if (level >= DEV && (st.dev?.nrTime ?? null) !== null)
    body += lh;
  const devRows: [number, number][] = [];
  if (level >= DEV && st.dev) {
    const room = gw / 2 - 8 * s;
    let pending = -1;
    if (look.dev[0]) {
      devRows.push([0, -1]);
      if (st.dev.nrVram !== null)
        devRows.push([NR_VRAM, -1]);
    }
    for (const g of DEV_GRID) {
      if (!look.dev[g])
        continue;
      // (as drawn, as the old counter measured them: a line that fits in half the column, by a pixel, is not put on
      //  a row of its own because an estimate thought it wider)
      const name = tr(DEV_SHORT[g]), value = st.dev[DEV_FIELDS[g]], was = devNeed[g];
      let need: number;
      if (was !== undefined && was.name === name && was.value === value && was.t === t)
        need = was.need;
      else {
        need = width(name, textPx(LABEL, t)) + width(value, textPx(SMALL, t)) + 8 * s;
        devNeed[g] = { name, value, t, need };
      }
      devWide[g] = need > room || (devWide[g] === true && need > room * 0.85);
      if (devWide[g])
        devRows.push([g, -1]);
      else if (pending < 0)
        pending = g;
      else {
        devRows.push([pending, g]);
        pending = -1;
      }
    }
    if (pending >= 0)
      devRows.push([pending, -2]);
    if (devRows.length)
      body += 6 * s + devRows.length * lh;
  }
  const footer = footerLines(st, sys, look);
  if (footer.length)
    body += 6 * s + footer.length * lh;
  // (a column taller than the screen gives up the footer's last lines first, the render lines, then the hardware's: the
  //  counter's own numbers keep their place at either corner)
  const sc = look.screen.scale > 0 ? look.screen.scale : 1;
  const room = look.screen.height / sc - 2 * oldSize(look.size, look.menu, look.screen).margin / sc;
  while (footer.length > 1 && head + load + body > room) {
    footer.pop();
    body -= lh;
  }
  body -= graph;   // (the graph's own Canvas has that much)
  // (the number's width from its digit cells, never fewer than 3: the counter does not change width at each reading;
  //  "FPS" is bold capitals, wider than the estimate's average letter, and its outline: the Canvas cuts what passes it)
  const num = Math.max(3, digits) * measure("0", textPx(BIG, t)) * 1.15 + 4 * s
    + measure("FPS", textPx(SMALL, t)) * 1.4 + 4 * s;
  const raw = Math.max(level >= GRAPH ? gw + 36 * s : 0, num, base ? measure(base, textPx(SMALL, t)) : 0,
    level >= FRAME_TIME || load > 0 ? 150 * s : 0, ...footer.map((l) => Math.min(measure(l, textPx(LABEL, t)), gw)));
  const step = 16 * s;   // (widths in steps: a line a little longer or shorter does not move the counter's edge)
  const over = Math.ceil(RISE * textPx(BIG, t) + 2 * s);   // (the raise, and the outline's step over the line)
  const o = Math.max(1, s * sc) / sc;   // (the outline's step: a point, a pixel at least)
  return { s, t, w: Math.ceil(Math.ceil(raw / step) * step), left, level, headH: Math.ceil(head) + over, loadH: Math.ceil(load), room: over, o,
    graphH: Math.ceil(graph), bodyH: body > 0.5 ? Math.ceil(body) : 0, bodyTop: (rtLane ? 10 : 6) * s, gw, footer,
    devRows, rtLane };
}

/** Bold texts' widths as the game measured them, by size and text: a drawing measures the same few texts again (its
 *  "FPS", its frame times), and each measure is a call to the game with its style. Let go past 256, and whenever the
 *  probe's width moved (no event says the game's fonts or the menu's language changed: freshWidths checks each head). */
const widths = new Map<string, number>();
let probeWidth = -1;
const PROBE = "FPS 0123456789 ms Wy";
function freshWidths(d: Draw): void {
  const w = d.measure(PROBE, { size: 16, weight: "bold", font: "game" }).width;
  if (w !== probeWidth) {
    widths.clear();
    tabular1.clear();
    probeWidth = w;
  }
}
function boldWidth(d: Draw, text: string, size: number, tabular = false): number {
  const k = (tabular ? "t" : "") + size + "|" + text;
  let w = widths.get(k);
  if (w === undefined) {
    if (widths.size >= 256) {
      widths.clear();
      tabular1.clear();
    }
    w = d.measure(text, { size, weight: "bold", font: "game", tabular }).width;
    widths.set(k, w);
  }
  return w;
}
/** Whether the font's tabular figures are one width at a size (the game's menu font's, or the UI's), by size. */
const tabular1 = new Map<number, boolean>();
function tabularDigits(d: Draw, size: number): boolean {
  let one = tabular1.get(size);
  if (one === undefined) {
    let lo = Infinity, hi = 0;
    for (let k = 0; k <= 9; k++) {
      const w = boldWidth(d, String(k), size, true);
      lo = Math.min(lo, w);
      hi = Math.max(hi, w);
    }
    tabular1.set(size, one = hi - lo < 0.01);
  }
  return one;
}
/** The widest digit's width at a size: the number's cell. */
function digitCell(d: Draw, size: number): number {
  let w = 0;
  for (let k = 0; k <= 9; k++)
    w = Math.max(w, boldWidth(d, String(k), size));
  return w;
}

/** The head drawn into a Canvas `p.w` by `p.headH`: the number (`rate`, Steady's) and "FPS", the frame generation
 *  line, the frame time and its 1% low; at the corner's edge. */
export function drawHead(d: Draw, st: FrameStats, rate: number, p: Plan): void {
  const { s, left, level } = p;
  const edge = left ? 0 : p.w, align = left ? "start" : "end";
  const big = textPx(BIG, p.t), small = textPx(SMALL, p.t);
  freshWidths(d);
  // (the number: the classic green at FPS whatever the rate; from Frame time on graded against the cap's rate)
  const numColor = level >= FRAME_TIME && st.gameFps > 0 ? GRADE[rateGrade(st.gameFps, st.targetMs)] : GREEN;
  const n = String(rate), cell = digitCell(d, big), fw = boldWidth(d, "FPS", small), gap = 4 * s;
  const nw = n.length * cell;
  const nx = left ? 0 : p.w - fw - gap - nw;
  for (let k = 0; k < n.length; k++)   // (each digit centred in its cell: tabular, the number never shifts)
    say(d, p, n[k], { x: nx + (k + 0.5) * cell, y: p.room, color: numColor, size: big, weight: "bold", align: "center" },
      true);
  say(d, p, "FPS", { x: nx + nw + gap, y: p.room + 14 * s, color: numColor, size: small, weight: "bold" }, true);
  let y = p.room + 32 * s;
  const base = baseText(st);
  if (base) {
    say(d, p, base, { x: edge, y, color: SOFT, size: small, weight: "bold", align });
    y += ROW * s;
  }
  if (level >= FRAME_TIME && st.frameMs !== null) {
    const mc = GRADE[rateGrade(1000 / st.frameMs, st.targetMs)];
    const ms = msText(st.frameMs), low = lowText(st.lowFps);
    const mw = tabWidth(d, ms, small), lw = tabWidth(d, low, small), between = 10 * s;
    const x = left ? 0 : p.w - mw - between - lw;
    say(d, p, ms, { x, y, color: mc, size: small, weight: "bold" });
    say(d, p, low, { x: x + mw + between, y, color: SOFT, size: small, weight: "bold" });
  }
}

/** What the head shows and where: it is drawn again only when it changes. */
export const headKey = (st: FrameStats, rate: number, p: Plan): string =>
  [rate, p.w, p.headH, p.s, p.left, p.level, st.targetMs, baseText(st), p.level >= FRAME_TIME ? [rateGrade(st.gameFps,
    st.targetMs), st.frameMs === null ? "" : msText(st.frameMs), lowText(st.lowFps)].join() : ""].join("|");

/** The load lines (fps_counter_load): how many, always: a number not known is "-", so nothing under them moves. */
export const LOAD_LINES = 3;
const gb = (mb: number): string => (mb / 1024).toFixed(1);
/** The memory in use of what there is ("4.6 / 5.0 GB"), and its colour: amber from nine tenths of it, red from 97%. */
function memoryLine(name: string, used: number | null, limit: number | null): [string, DrawColor] {
  if (used === null)
    return [name + " -", SOFT];
  const share = limit !== null && limit > 0 ? used / limit : 0;
  return [`${name} ${gb(used)}${limit !== null ? " / " + gb(limit) : ""} GB`, share >= 0.97 ? RED : share >= 0.9 ? AMBER : SOFT];
}
/** The load lines' texts and colours ("CPU 45%  GPU 88%", "RAM 4.6 / 5.0 GB", "VRAM 2.1 / 4.4 GB"). */
export function loadLines(l: SystemLoad | null): [string, DrawColor][] {
  const percent = (v: number | null | undefined): string => (v === null || v === undefined ? "-" : v.toFixed(0) + "%");
  return [[`CPU ${percent(l?.cpu)}  GPU ${percent(l?.gpu)}`, SOFT], memoryLine("RAM", l?.ramMb ?? null, l?.ramLimitMb ?? null),
    memoryLine("VRAM", l?.vramMb ?? null, l?.vramLimitMb ?? null)];
}
/** The load lines drawn into a Canvas `p.w` by `p.loadH`, at the corner's edge. */
export function drawLoad(d: Draw, lines: readonly [string, DrawColor][], p: Plan): void {
  const size = textPx(SMALL, p.t), x = p.left ? 0 : p.w, align = p.left ? "start" : "end";
  freshWidths(d);
  lines.forEach(([text, color], k) => say(d, p, text, { x, y: k * ROW * p.s + 2 * p.s, color, size, weight: "bold", align }));
}

/** Where the graph is in its area (`p.w` by `p.graphH`): its left, width, top and floor, and the lane's. */
export function graphBox(p: Plan) {
  const s = p.s, gw = p.gw, x0 = p.left ? 0 : p.w - gw, gy0 = 8 * s, gy1 = gy0 + GH * s;
  const ry0 = gy1 + 6 * s, ry1 = ry0 + LANE * s;
  return { x0, gw, gy0, gy1, ry0, ry1 };
}

/** The graph's still part, over the moving one, drawn into a Canvas `p.w` by `p.graphH` when the scale changes: the
 *  floors, the dashed lines at the cap's frame time, the scale's values beside them. */
export function drawGraphStill(d: Draw, st: FrameStats, p: Plan, top: number): void {
  const { s, left } = p, target = st.targetMs, label = textPx(LABEL, p.t);
  const { x0, gw, gy0, gy1, ry0, ry1 } = graphBox(p);
  const x1 = x0 + gw;
  const scaleLabel = (text: string, ty: number, color: DrawColor) =>
    say(d, p, text, { x: left ? x1 + 5 * s : x0 - 5 * s, y: ty - LABEL * s * 0.55, color, size: label, weight: "bold",
      align: left ? "start" : "end" });
  const capLine = (ty: number) => {   // (dashed, a dark line under it: in view over any part's colour)
    const w = Math.max(1, 1.25 * s);
    d.line({ x1: x0, y1: ty + w, x2: x1, y2: ty + w, color: "#0000008c", lineWidth: w });
    for (let x = x0; x < x1; x += 7 * s)
      d.line({ x1: x, y1: ty, x2: Math.min(x + 4 * s, x1), y2: ty, color: "#ffffffe6", lineWidth: w });
  };
  const lane = (y0: number, y1: number) => {
    d.line({ x1: x0, y1, x2: x1, y2: y1, color: FLOOR, lineWidth: Math.max(1, s) });
    const capY = target > 0 ? y1 - target * (y1 - y0) / top : -1;
    if (capY > y0) {
      capLine(capY);
      scaleLabel(target.toFixed(1), capY, "#ebebeb");
    }
    scaleLabel(top < 10 ? top.toFixed(1) : top.toFixed(0), y0, "#c8c8c8");
  };
  lane(gy0, gy1);
  if (p.rtLane)
    lane(ry0, ry1);
}

/** What the body's names show: they are drawn again only when it changes. */
export const bodyKey = (st: FrameStats, p: Plan): string =>
  [p.w, p.s, p.t, p.level, p.rtLane && st.renderThread !== null, p.level >= DEV && (st.dev?.nrTime ?? null) !== null,
    JSON.stringify(p.devRows), p.footer.join("|"), p.bodyH, p.bodyTop, t("Game")].join(",");

/** The body's names (`values` false: the dots, the names, the rules, the footer; drawn again only when bodyKey
 *  changes) or its values (four times a second, a text each), into a Canvas `p.w` by `p.bodyH`: the legend (the parts,
 *  adding up to the frame time, the render thread's, the GPU's, the stutters' causes), Dev's numbers, the footer. */

export function drawBody(d: Draw, st: FrameStats, p: Plan, values: boolean, from = 0, to = Infinity): void {
  const { s, left, level } = p;
  const small = textPx(SMALL, p.t), label = textPx(LABEL, p.t), lh = LH * s;
  const gw = p.gw, x0 = left ? 0 : p.w - gw, x1 = x0 + gw, half = gw / 2;
  let by = p.bodyTop, item = 0;
  /** Whether the next item (a row's name or value, a heading, a rule, a footer line) is this drawing's: items
   *  `from` to `to` (main.tsx draws the body in parts, one a frame). */
  const mine = () => {
    const k = item++;
    return k >= from && k < to;
  };
  const cell = (column: number, dot: string | null, indent: boolean, name: string, value: string, color: DrawColor) => {
    const c0 = column < 0 ? x0 : x0 + column * half, c1 = column < 0 ? x1 : c0 + half - (column ? 0 : 8 * s);
    let nx = c0 + (indent ? 10 * s : 0);
    if (!mine())
      return;
    if (values) {
      say(d, p, value, { x: c1, y: by, color, size: small, weight: "bold", align: "end" });
      return;
    }
    if (dot) {
      d.rect({ x: nx, y: by + lh / 2 - 3 * s, w: 6 * s, h: 6 * s, radius: 2 * s, fill: dot as DrawColor });
      nx += 10 * s;
    }
    say(d, p, t(name), { x: nx, y: by + s, color: SOFT, size: label, weight: "bold" });
  };
  const rule = () => {
    if (!values && mine())
      d.line({ x1: x0, y1: by + 3 * s, x2: x1, y2: by + 3 * s, color: RULE, lineWidth: Math.max(1, s) });
    by += 6 * s;
  };
  if (level >= BREAKDOWN) {
    const header = (title: string) => {
      const own = !values && mine();
      if (own)
        say(d, p, t(title), { x: x0, y: by + s, color: "#ffffffc8", size: label, weight: "bold" });
      if (own)
        say(d, p, t("in parallel"), { x: x1, y: by, color: DIM, size: small, weight: "bold", align: "end" });
      by += lh;
    };
    const waitingOn = () => {
      if (!values && mine())
        say(d, p, t("Waiting on"), { x: x0, y: by + s, color: SOFT, size: label, weight: "bold" });
      by += lh;
    };
    PARTS.forEach((part, k) => {
      if (part.wait && (k === 0 || !PARTS[k - 1].wait))
        waitingOn();
      cell(-1, part.color, part.wait, part.name, msText(st.parts[part.key]), INK);
      by += lh;
    });
    if (p.rtLane && st.renderThread) {
      header("Render thread");
      for (const part of RT_PARTS) {
        if (part.key === "gpuSlot")
          waitingOn();
        cell(-1, part.color, part.key === "gpuSlot", part.name, msText(st.renderThread[part.key]), INK);
        by += lh;
      }
    }
    header("GPU");
    const busy = st.frameMs ? Math.min(100, 100 * st.gpuMs / st.frameMs) : 0;
    cell(-1, null, false, "GPU time", msText(st.gpuMs) + "  " + busy.toFixed(0) + "%", INK);
    by += lh;
    const nrTime = level >= DEV ? st.dev?.nrTime ?? null : null;
    if (nrTime !== null) {
      cell(-1, null, false, "NR time", nrTime, INK);
      by += lh;
    }
    rule();
    cell(0, null, false, "Shaders built", String(st.shadersBuilt), st.shadersBuilt ? RED : DIM);
    cell(1, null, false, "Draws left out", String(st.drawsLeftOut), st.drawsLeftOut ? RED : DIM);
    by += lh;
  }
  if (level >= DEV && st.dev && p.devRows.length) {   // (Dev: the renderer's own numbers the details page leaves on)
    const dev = st.dev;
    rule();
    const devCell = (column: number, i: number) => {
      if (i === NR_VRAM) {
        cell(column, null, false, "NR VRAM", dev.nrVram ?? "-", INK);
        return;
      }
      const value = dev[DEV_FIELDS[i]];
      const alarm = (i === 0 && dev.vramOver) || (i === 5 && value !== "0" && value !== "-");
      cell(column, null, false, DEV_SHORT[i], value, alarm ? RED : INK);
    };
    for (const [a, b] of p.devRows) {
      devCell(b === -1 ? -1 : 0, a);
      if (b >= 0)
        devCell(1, b);
      by += lh;
    }
  }
  if (p.footer.length && !values) {
    let fy = p.bodyH - p.footer.length * lh;
    const edge = left ? 0 : p.w, align = left ? "start" : "end";
    for (const line of p.footer) {
      if (mine())
        say(d, p, line, { x: edge, y: fy + s, color: SOFT, size: label, weight: "bold", align });
      fy += lh;
    }
  }
}
