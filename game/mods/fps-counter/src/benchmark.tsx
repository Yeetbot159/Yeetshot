// The benchmark (the Debug tab's Benchmark row): a length chosen there runs once the Insert menu is shut. Three seconds'
// notice, then every frame the renderer presents is counted (tally.ts) for the length chosen, and what it found shows on
// the screen, under the row and in the log, as text a player can copy into a report. The row goes back to Off by itself;
// opening the menu, or setting the row to Off, stops a run.
//
// Nothing runs while no benchmark does. While one does, the frames are read four times a second and the panel is drawn
// again once a second, so it measures the game, not itself. The last result is kept with the mod (longshot/storage), so
// one before a setting that needs a restart can be held against one after.

import { t } from "longshot/i18n";
import log from "longshot/log";
import settings, { changed } from "longshot/settings";
import * as host from "longshot/settings-host";
import stats from "longshot/stats";
import { global as kept } from "longshot/storage";
import { every, now } from "longshot/time";
import { Box, Text, mount, styles } from "longshot/ui";
import type { Mounted } from "longshot/ui";
import type { FrameStats, Subscription } from "longshot";
import { Tally, capped, report } from "./tally.ts";
import type { Result } from "./tally.ts";

/** The row's id, and its options' seconds (mod.toml). */
export const ROW = "benchmark";
const SECONDS = [0, 30, 60, 180];
/** Between the menu shut and the first frame counted: the game drawn whole again, the player's hands back on it. */
const NOTICE_MS = 3000;
/** How long the result stays on the screen (until then, or until the menu opens). */
const SHOWN_MS = 30000;
/** The wait for the last frame to be recorded, at most. */
const LATE_MS = 2000;

const s = styles({
  panel: {
    padding: { left: 24, right: 24, top: 14, bottom: 14 }, borderRadius: 14, background: "#101010c0",
    flexDirection: "column", alignItems: "center",
  },
  head: { fontSize: 22, fontWeight: "bold", color: "#ffffff", textWrapMode: "noWrap" },
  main: { fontSize: 34, fontWeight: "bold", color: "#ffffff", textWrapMode: "noWrap" },
  line: { fontSize: 22, color: "#d8d8d8", textWrapMode: "noWrap" },
});

let timer: Subscription | null = null, shown: Mounted | null = null, said = "";
/** The run going on: its length and when its first frame counts, then its numbers. */
let run: { seconds: number; from: number; tally: Tally | null } | null = null;
let hideAt = 0, menuOpen = false, last: FrameStats | null = null;

const rate = (fps: number): string => fps.toFixed(1);
/** "1% low 24.0 fps": the counter's own words, the same in every language. */
const low = (fps: number): string => `1% low ${rate(fps)} fps`;

/** The panel's lines (the head, the number, the rest), drawn again only when they change. */
function show(head: string, main = "", rest: readonly string[] = []): void {
  const as = [head, main, ...rest].join("\n");
  if (shown && as === said)
    return;
  said = as;
  const el = <Box style={s.panel}>
    <Text style={s.head}>{head}</Text>
    {main ? <Text style={s.main}>{main}</Text> : null}
    {rest.map((l) => <Text key={l} style={s.line}>{l}</Text>)}
  </Box>;
  if (shown)
    shown.update(el);
  else
    shown = mount(el, { surface: "hud", id: "benchmark", title: "Benchmark", region: "top", anchor: "center", margin: 40,
      hideWithGame: false });
}

function hide(): void {
  shown?.unmount();
  shown = null;
  said = "";
}

/** No run, no panel, no timer. */
function stop(): void {
  timer?.off();
  timer = run = last = null;
  hideAt = 0;
  hide();
}

/** The last result kept, as its fps and 1% low; null for none (or for one of an unknown shape). */
function before(): { fps: number; low: number; seconds: number } | null {
  const v = kept.get("last") as { fps?: unknown; low?: unknown; seconds?: unknown } | null;
  return v && typeof v.fps === "number" && typeof v.low === "number" && typeof v.seconds === "number"
    ? { fps: v.fps, low: v.low, seconds: v.seconds } : null;
}

/** The row's hint while it is Off: the last result. */
function hint(): void {
  const b = before(), starts = t("Shut the menu: it starts 3 seconds later.");
  settings.setHints(ROW, [b ? `${t("Last result")}: ${t("%.1f fps on average", [b.fps])}, ${low(b.low)} (${b.seconds} s)` : "",
    starts, starts, starts]);
}

function finish(r: Result | null): void {
  const was = before(), at = last;
  run = last = null;
  if (settings.get(ROW) !== 0)
    settings.set(ROW, 0);
  if (!r) {
    log.warn("benchmark: the renderer recorded no frame");
    return stop();
  }
  for (const line of report(r, stats.system(), at))
    log.info(line);
  kept.set("last", { fps: r.fps, low: r.low, seconds: r.seconds });
  hint();
  const rest = [low(r.low), t("Longest frame: %.0f ms", [r.longest]),
    t("Freezes of 0.1 s or more: %d", [r.freezes])];
  if (capped(r))
    rest.push(t("At the frame rate cap (%.0f)", [1000 / r.targetMs]));
  if (was)
    rest.push(`${t("Last time")}: ${rate(was.fps)} fps, ${low(was.low)}`);
  hideAt = now() + SHOWN_MS;
  show(t("Benchmark"), t("%.1f fps on average", [r.fps]), rest);
}

function tick(): void {
  const at = now();
  if (!run) {
    if (at >= hideAt)
      stop();
    return;
  }
  // (asked from the notice on: the renderer measures a frame's parts a moment after the first read)
  last = stats.frame("breakdown", true) ?? last;
  const load = stats.load();
  if (at < run.from)
    return show(t("Benchmark"), t("Starts in %d s", [Math.ceil((run.from - at) / 1000)]));
  const tally = run.tally ??= new Tally(run.seconds, run.from);
  const h = stats.history(tally.next, true);
  if (h)
    tally.add(h);
  if (at < tally.end) {
    if (last)
      tally.sample(last, load);
    return show(t("Benchmark"), t("%d s left", [Math.ceil((tally.end - at) / 1000)]));
  }
  if (tally.next >= tally.end || at >= tally.end + LATE_MS)
    finish(tally.result());
}

/** The row as it is now, with the menu shut: a run starts, or the one going on stops. */
function begin(): void {
  const v = settings.get(ROW), seconds = typeof v === "number" ? SECONDS[v] ?? 0 : 0;
  stop();
  if (!seconds || menuOpen)
    return;
  run = { seconds, from: now() + NOTICE_MS, tally: null };
  timer = every(0.25, tick);
  tick();
}

/** Called once, as the mod starts. */
export function start(): void {
  try {
    menuOpen = host.state().menuOpen;
  } catch {
    // (no settings host: as shut)
  }
  hint();
  changed.on((e) => {
    // (its own way back to Off, once a run is over, is no wish to stop: the result is on the screen)
    if (e.id === ROW && !(hideAt && settings.get(ROW) === 0))
      begin();
  });
  host.changed.on((e) => {
    if (e.menuOpen === menuOpen)
      return;
    menuOpen = e.menuOpen;
    if (menuOpen && run) {
      log.info("benchmark: stopped, the menu was opened");
      settings.set(ROW, 0);
    }
    begin();
  });
  begin();
}
