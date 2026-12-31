// FPS counter, a system mod: the frame rate in a corner of the screen, and as much more as the player chooses (its
// row's levels: counter.ts). Through the public API alone: the renderer's frame statistics (longshot/stats), one HUD
// root (ui.hud) and its settings (mod.toml: the keys the renderer's rows saved, kept in longshot_options.ini). Its size
// is the renderer's counter's before the mod API (counter.ts oldSize): from the picture's pixels (longshot/ui
// screen()) and the Menu size, the Interface mod's (read through mod.toml's "reads"). While the Insert menu is open
// (longshot/settings-host: this system mod's settings.host) it shows as the old counter did there: at the top right
// under the menu's banner, the number and the frame time at most.
//
// Cheap: nothing runs while the counter is Off (the renderer then measures nothing). The texts are read and drawn four
// times a second. From the graph on, its columns are read when a new one comes and drawn into one Canvas (graph.ts,
// a few bulk commands, redraw: no render), which slides left by its drift: the game moves it every present.

import settings, { changed, readChanged } from "longshot/settings";
import * as host from "longshot/settings-host";
import stats from "longshot/stats";
import { every, now } from "longshot/time";
import { Box, Canvas, createCanvas, measure as measureText, mount, screen } from "longshot/ui";
import type { Mounted, UiElement } from "longshot/ui";
import type { FrameStats, SettingId, SystemInfo } from "longshot";
import { BREAKDOWN, DETAIL, DEV, DEV_KEYS, FRAME_TIME, GRAPH, OFF, SCREEN_1080, Steady, bodyKey, drawBody, drawGraphStill,
  drawHead, drawLoad, graphBox, headKey, loadLines, marginOf, plan, underBanner } from "./counter.ts";
import type { Look, Plan } from "./counter.ts";
import * as benchmark from "./benchmark.tsx";
import { COLS, KEEP, SLOW, SPAN, drawStrip, hist, merge, resetScale, scale } from "./graph.ts";
import log from "longshot/log";

const REGION = ["top-right", "top-left", "bottom-right", "bottom-left"] as const;
const num = (id: SettingId): number => {
  const v: unknown = settings.get(id);
  return typeof v === "number" ? v : 0;
};
const on = (id: SettingId): boolean => settings.get(id) === true;
const clamp = (v: number, hi: number): number => Math.max(0, Math.min(hi, Math.trunc(v)));
/** The Interface mod's Menu size (0 Small, 1 Medium, 2 Large), read only: Medium while that mod does not run. */
const MENU_SIZE = "system/interface:menu_size";
function menuSize(): number {
  // (another mod's setting: mod.toml's "reads" lists it; the types know the mod's own ids only)
  const v: unknown = settings.get(MENU_SIZE as never);
  return typeof v === "number" ? clamp(v, 2) : 1;
}

/** The Interface mod's Compact menu (its banner smaller). */
const COMPACT_MENU = "system/interface:compact_menu";
/** The Insert menu is open (settings-host's state, then its changed event). */
let menuOpen = false;
try {
  menuOpen = host.state().menuOpen;
} catch {
  // (no settings host: as shut)
}

function look(): Look {
  const l: Look = { level: clamp(num("fps_counter"), 5), corner: clamp(num("fps_counter_position"), 3),
    size: clamp(num("fps_counter_size"), 3), menu: menuSize(), screen: screen() ?? SCREEN_1080, under: null,
    footerAlways: on("version_and_hardware_at_every_level"), dev: DEV_KEYS.map(on), hardware: on("cpu_and_gpu_lines"),
    renderLines: on("render_lines"), load: on("fps_counter_load") };
  if (menuOpen && l.level !== OFF) {   // (the old counter's while its menu was open: top right, under the banner)
    l.corner = 0;
    l.level = Math.min(l.level, FRAME_TIME);
    l.load = false;
    l.under = underBanner(l, settings.get(COMPACT_MENU as never) === true);
  }
  return l;
}
/** A text's width estimate in virtual px (the Canvases are laid out before they draw). */
const measure = (t: string, size: number): number => t.length * size * 0.56;
/** A text's width as the counter draws it (counter.ts say: the game's menu font, bold, its digits tabular), virtual
 *  px: its digits each a digit's width, the rest between them measured once and kept, so a value that changes four
 *  times a second costs no measure of its own. */
const runs = new Map<string, number>();
const runWidth = (t: string, size: number): number => {
  const k = size + "|" + t;
  let w = runs.get(k);
  if (w === undefined) {
    if (runs.size >= 256)
      runs.clear();
    // (a style's fontSize is 6 at the least: a smaller size, a Small counter's on an 8K screen, measured at 6, scaled)
    const at = Math.max(6, size);
    w = measureText(t, { fontSize: at, fontWeight: "bold", font: "game", fontVariantNumeric: "tabular" }).width
      * size / at;
    runs.set(k, w);
  }
  return w;
};
function width(t: string, size: number): number {
  let w = 0, zero = -1;
  for (let q = 0; q < t.length;) {
    const c = t[q];
    if (c >= "0" && c <= "9") {
      w += zero < 0 ? (zero = runWidth("0", size)) : zero;
      q++;
      continue;
    }
    let e = q + 1;
    while (e < t.length && !(t[e] >= "0" && t[e] <= "9"))
      e++;
    w += runWidth(t.slice(q, e), size);
    q = e;
  }
  return w;
}

const steady = new Steady(), strip = createCanvas();
let kept = look(), shown: Mounted | null = null, placed = "", timers: { off(): void }[] = [];
let p: Plan | null = null, st: FrameStats | null = null, sys: SystemInfo | null = null, sysAt = -1e9;
let head: UiElement | null = null, body: UiElement | null = null, names: UiElement | null = null, namesKey = "";
let still: UiElement | null = null, stillKey = "";
/** The head's and the load lines' as last drawn: neither is drawn again while what it shows stays the same. */
let headAs = "", load: UiElement | null = null, loadAs = "", ticks = 0;
let since = 0, nextRead = 0, slot = 62.5, top = 0, drift = { x: 0, since: 0 }, loggedAt = 0, anchorKey = "";

/** The tree: the head, the graph (its clipped box: the strip sliding, the still part over it) and the body. */
function render(): void {
  const l = kept, pl = p!;
  let graph: UiElement | null = null;
  if (pl.graphH > 0) {
    const b = graphBox(pl), cw = b.gw / COLS;
    graph = <Box style={{ position: "relative", size: { width: pl.w, height: pl.graphH } }}>
      <Box style={{ position: "absolute", inset: { left: b.x0, top: 0 }, size: { width: b.gw, height: pl.graphH },
        overflow: "clip" }}>
        <Box style={{ position: "absolute", inset: { left: -cw, top: 0 }, drift }}>
          <Canvas canvas={strip} style={{ size: { width: (SPAN + KEEP) * cw, height: pl.graphH } }} />
        </Box>
      </Box>
      {still}
    </Box>;
  }
  // (no gap: each part's own room above it is the old counter's, the graph 8 points under the head, the legend 6 or 10
  //  under the graph: counter.ts plan)
  // (the head's room over its texts (counter.ts plan): mounted that much nearer the edges, padded back on the sides and
  //  the bottom, so the texts are the old margin from every edge)
  //  (under the menu's banner while it is open: padded down to it)
  const old = marginOf(l), room = Math.min(pl.room, old), margin = old - room, at = `${l.corner},${margin}`;
  const top = l.under !== null ? Math.max(0, Math.round(l.under - old)) : 0;
  const el = <Box style={{ flexDirection: "column", alignItems: l.corner & 1 ? "flexStart" : "flexEnd",
    padding: { left: room, right: room, top, bottom: room } }}>{head}{load}{graph}{body}</Box>;
  if (shown && placed === at)
    shown.update(el);
  else {
    shown?.unmount();
    placed = at;
    // (hideWithGame false: a rate is wanted in cutscenes and movies too, where the game hides its own HUD)
    shown = mount(el, { surface: "hud", id: "counter", title: "FPS counter", region: REGION[l.corner],
      anchor: l.corner & 1 ? "start" : "end", margin, hideWithGame: false });
  }
}

/** The texts read and drawn again (four times a second). */
function texts(): void {
  kept.screen = screen() ?? SCREEN_1080;   // (the window may have been resized: no event says so)
  if (kept.under !== null)
    kept.under = underBanner(kept, settings.get(COMPACT_MENU as never) === true);
  const l = kept, footer = l.level >= DEV || l.footerAlways;
  const s = stats.frame(DETAIL[l.level]!, footer && l.renderLines);
  if (s === null || s.detail === null || s.fps <= 0)
    return hide();
  if (footer && (sys === null || now() - sysAt > 5000))
    sys = stats.system(), sysAt = now();
  const rate = steady.rate(s.fps), pl = p = plan(s, footer ? sys : null, l, measure, width, String(rate).length);
  st = s;
  // (drawn again when it shows something else, and every 10 s whatever it shows: no event says a font changed)
  const again = ticks++ % 40 === 0, key = headKey(s, rate, pl);
  let changed = again || key !== headAs || pl.graphH > 0 || pl.bodyH > 0 || body !== null;
  if (again || key !== headAs) {
    headAs = key;
    head = <Canvas style={{ size: { width: pl.w, height: pl.headH } }} onDraw={(d) => drawHead(d, s, rate, pl)} />;
  }
  // (the load twice a second, whose numbers move once a second)
  if (pl.loadH > 0 && (load === null || again || ticks % 2 === 0)) {
    const lines = loadLines(stats.load()), as = [pl.w, pl.s, pl.left, ...lines.flat()].join("|");
    if (again || as !== loadAs) {
      loadAs = as;
      changed = true;
      load = <Canvas style={{ size: { width: pl.w, height: pl.loadH } }} onDraw={(d) => drawLoad(d, lines, pl)} />;
    }
  }
  body = null;
  if (pl.bodyH > 0) {
    const size = { width: pl.w, height: pl.bodyH }, named = bodyKey(s, pl);
    if (named !== namesKey)   // (the names, dots and rules: drawn again only when what shows changes)
      namesKey = named, names = <Canvas style={{ size }} onDraw={(d) => drawBody(d, s, pl, false)} />;
    body = <Box style={{ position: "relative", size }}>{names}
      <Canvas style={{ position: "absolute", inset: { left: 0, top: 0 }, size }}
        onDraw={(d) => drawBody(d, s, pl, true)} /></Box>;
  }
  if (changed)
    render();
  if (pl.graphH > 0)
    graphRead(true);
}

/** The graph's columns read when a new one is due (or with the texts: `force`), and drawn again when they changed. */
function graphRead(force = false): void {
  const t = now(), pl = p, s = st;
  if (!pl || !s || pl.graphH <= 0 || (!force && t < nextRead))
    return;
  const h = stats.history(since, false);
  const fresh = h !== null && h.count > 0 && merge(h);
  if (h && h.count) {
    since = h.next;
    slot = (h.slotMs > 0 ? h.slotMs : 62.5) * SLOW.every;
    // (again at the next column's start, and halfway through this one as its slowest frame may change)
    nextRead = Math.max(Math.min(h.next + slot, t + slot / 2), t + slot / 4);
  } else
    nextRead = t + slot;
  const newTop = scale(s.targetMs, t / 1000), key = [pl.w, pl.s, pl.level, pl.rtLane, newTop, s.targetMs].join();
  let changed = false;
  if (key !== stillKey) {   // (the floors, cap lines and scale: drawn again only when they change)
    stillKey = key;
    changed = true;
    const box = graphBox(pl);
    still = <Canvas style={{ position: "absolute", inset: { left: 0, top: 0 }, size: { width: pl.w, height: pl.graphH } }}
      onDraw={(d) => {
        drawGraphStill(d, s, pl, newTop);
        if (SLOW.every > 1)   // (the clip box, outlined)
          d.rect({ x: box.x0, y: 0, w: box.gw, h: pl.graphH, stroke: "#ff00ff", lineWidth: 1 });
      }} />;
  }
  if (!fresh && !force && newTop === top) {
    if (changed)
      render();
    return;
  }
  top = newTop;
  const b = graphBox(pl), target = s.targetMs, at = top, cw = b.gw / COLS, newest = hist.n ? hist.at[hist.n - 1] : t;
  // (one drift from a fixed origin, the strip's columns drawn further along it: anchored again (a render) only when the
  //  strip is used up or its column's width or time changed, so a column costs a redraw alone)
  let along = Math.round((newest - drift.since) / slot);
  if (anchorKey !== `${cw},${slot}` || !drift.since || along > SPAN - KEEP || along < 0) {
    anchorKey = `${cw},${slot}`;
    drift = { x: -cw / slot * 1000, since: newest };
    along = 0;
    changed = true;
  }
  if (SLOW.every > 1 && t - loggedAt >= 1000) {   // (the strip's x range against the clip box's, once a second)
    loggedAt = t;
    const n = Math.max(0, hist.n - 1), x = -cw + drift.x * (t - drift.since) / 1000 + (KEEP - n + along) * cw;
    log.info(`fps graph: columns x ${x.toFixed(1)} to ${(x + n * cw).toFixed(1)}, clip 0 to ${b.gw.toFixed(1)}, `
      + `${hist.n} columns, a column ${cw.toFixed(2)} px`);
  }
  if (changed)
    render();   // (a new drift or still part asked for first: the redraw goes in the same batch)
  strip.redraw((d) => drawStrip(d, { ...b, lane: pl.rtLane, breakdown: pl.level >= BREAKDOWN, s: pl.s }, at, target,
    along));
}

function hide(): void {
  shown?.unmount();
  shown = p = st = head = load = body = names = still = null;
  placed = headAs = loadAs = "";
  ticks = 0;
  namesKey = stillKey = "";
  hist.n = since = nextRead = top = loggedAt = 0;
  drift = { x: 0, since: 0 };
  anchorKey = "";
  slot = 62.5;
  resetScale();
}

/** The timers for the level: none while Off. */
function start(): void {
  for (const t of timers)
    t.off();
  timers = [];
  hide();
  const l = kept = look();
  SLOW.every = on("fps_graph_slowmo") ? 10 : 1;
  if (l.level === OFF)
    return;
  texts();
  timers.push(every(0.25, texts));
  if (l.level >= GRAPH)
    timers.push(every(0.001, () => graphRead()));   // (a look at the clock a frame: a read when a column is due)
}

start();
changed.on((e) => {
  if (e.id !== benchmark.ROW)   // (a benchmark's row is not the counter's: it runs on as it is)
    start();
});
benchmark.start();
readChanged.on(({ mod, id }) => {
  if (`${mod}:${id}` === MENU_SIZE || (menuOpen && `${mod}:${id}` === COMPACT_MENU))
    start();
});
host.changed.on((e) => {   // (the menu opened or shut: laid out again; nothing else in the event is this mod's)
  if (e.menuOpen !== menuOpen) {
    menuOpen = e.menuOpen;
    start();
  }
});
