// The benchmark (the Debug tab's Benchmark row): a length chosen there runs once the Insert menu is shut. Three seconds'
// notice, then every frame the renderer presents is counted (tally.ts) for the length chosen, and what it found shows on
// the screen, under the row and in the log, as text a player can copy into a report. The row goes back to Off by itself;
// opening the menu, or setting the row to Off, stops a run.
//
// "5 areas" plays by itself (tour.ts): Link is taken to five places, once through a gate on foot, and walked through each,
// every one measured alone. The player's saves are copied before it and put back after it, however it ends (the host's part:
// longshot/settings-host's benchmark), and the game's autosave is held from before the first place until a save is loaded:
// the screen says to load one. All of it is written to a report file beside the log.
//
// Nothing runs while no benchmark does. While one does, the frames are read four times a second and the panel is drawn
// again once a second, so it measures the game, not itself. The last result is kept with the mod (longshot/storage), so
// one before a setting that needs a restart can be held against one after.

import { t } from "longshot/i18n";
import log from "longshot/log";
import settings, { changed } from "longshot/settings";
import * as host from "longshot/settings-host";
import stats from "longshot/stats";
import { global as kept, save } from "longshot/storage";
import { state } from "longshot/game";
import { every, now } from "longshot/time";
import { Box, Text, mount, styles } from "longshot/ui";
import type { Mounted } from "longshot/ui";
import type { FrameStats, Subscription } from "longshot";
import { Tally, capped, report } from "./tally.ts";
import type { Result } from "./tally.ts";
import { AREAS, ROUTE, Tour } from "./tour.ts";

/** The row's id, and its options' seconds (mod.toml). */
export const ROW = "benchmark";
const SECONDS = [0, 30, 60, 180];
/** The option that tours the areas. */
const TOUR = 4;
/** Between the menu shut and the first frame counted: the game drawn whole again, the player's hands back on it. */
const NOTICE_MS = 3000;
/** The tour's: time to read what it does, and to open the menu instead. */
const TOUR_NOTICE_MS = 8000;
/** How long the result stays on the screen (until then, or until the menu opens). */
const SHOWN_MS = 30000;
/** The tour's, a line for each area. */
const TOUR_SHOWN_MS = 60000;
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
/** The tour going on: when it starts, whether the saves are being copied for it, and the tour once they are. */
let touring: { from: number; asked: boolean; tour: Tour | null } | null = null;
/** A tour is over and its saves are being put back: nothing else starts meanwhile. */
let ending = false;
/** What a tour stopped by the menu came to, shown once the menu is shut. */
let left: { main: string; rest: readonly string[] } | null = null;
/** The lines said of the tour going on, for its report, since when, and how much of its timeline the log has. */
let told: string[] = [], toldFrom = 0, logged = 0;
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

/** No run, no panel, no timer. A tour that had begun ends as one that went to its end: the saves put back, a report. */
function stop(): void {
  const tour = touring?.tour;
  timer?.off();
  timer = run = last = touring = null;
  hideAt = 0;
  hide();
  if (tour)
    void end(tour, true);
}

/** The last result kept, as its fps and 1% low; null for none (or for one of an unknown shape). A tour's is kept apart:
 *  the two are not the same way through the same place. */
function before(key: "last" | "lastTour"): { fps: number; low: number; seconds: number } | null {
  const v = kept.get(key) as { fps?: unknown; low?: unknown; seconds?: unknown } | null;
  return v && typeof v.fps === "number" && typeof v.low === "number" && typeof v.seconds === "number"
    ? { fps: v.fps, low: v.low, seconds: v.seconds } : null;
}

/** The row's hint while it is Off: the last result. */
function hint(): void {
  const starts = t("Shut the menu: it starts 3 seconds later.");
  const was = (b: ReturnType<typeof before>) =>
    b ? `${t("Last result")}: ${t("%.1f fps on average", [b.fps])}, ${low(b.low)} (${b.seconds} s)` : "";
  const tour = was(before("lastTour")), safe = t("It copies your saves first and puts them back after.");
  settings.setHints(ROW, [was(before("last")), starts, starts, starts, tour ? `${safe} ${tour}` : safe]);
}

function finish(r: Result | null): void {
  const was = before("last"), at = last;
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

/** A line of the tour, to the log as it happens and to its report. */
function tell(line: string): void {
  told.push(`${((now() - toldFrom) / 1000).toFixed(1)} s: ${line}`);
  log.info(`benchmark: ${line}`);
}

/** The tour is over, or stopped: what it measured said, the saves put back, the report written, all of it shown. */
async function end(tour: Tour, stopped: boolean): Promise<void> {
  ending = true;
  if (stopped)
    tell("stopped before its end");
  tour.stop();
  const all = tour.overall(), was = before("lastTour"), sys = stats.system();
  if (settings.get(ROW) !== 0)
    settings.set(ROW, 0);
  if (!menuOpen)
    show(t("Benchmark"), t("Putting your saves back"));

  const lines: string[] = [], numbers: string[] = [];
  for (const a of tour.areas) {
    if (a.result)
      numbers.push(...report(a.result, null, null, a.name));
    lines.push(a.result ? `${a.name}: ${rate(a.result.fps)} fps, ${low(a.result.low)}${a.why ? " *" : ""}` : `${a.name}: –`);
  }
  if (all)
    numbers.push(...report(all, sys, tour.last, `${tour.areas.filter((a) => a.result).length} of ${AREAS.length} areas, route ${ROUTE}`));
  for (const line of numbers)
    log.info(line);
  // (a tour with an area missing or cut short is no whole one: not kept to compare with)
  if (all && !stopped && tour.areas.every((a) => a.result && !a.why))
    kept.set("lastTour", { fps: all.fps, low: all.low, seconds: all.seconds });

  if (tour.gate && tour.gate.loadMs !== null)
    lines.push(t("Through the gate on foot: loaded in %.1f s", [tour.gate.loadMs / 1000]));
  if (all) {
    lines.push(t("Longest frame: %.0f ms", [all.longest]), t("Freezes of 0.1 s or more: %d", [all.freezes]));
    if (capped(all))
      lines.push(t("At the frame rate cap (%.0f)", [1000 / all.targetMs]));
    if (was)
      lines.push(`${t("Last time")}: ${rate(was.fps)} fps, ${low(was.low)}`);
  }
  try {
    const files = await host.benchmark("restore", "");
    kept.remove("tour");
    tell(`the saves are as they were before it (${files} files put back)`);
    lines.push(t("Your saves are as they were before it."));
  } catch (e) {
    tell(`the saves were not put back: ${String(e)}; the copy made before it is in save/.benchmark`);
    lines.push(t("Your saves could not be put back. A copy of them is in save/.benchmark."));
  }
  try {
    const at = await host.benchmark("report", [...numbers, "", "What happened:", ...told, "", "Each second:", ...tour.timeline, ""].join("\n"));
    lines.push(t("Report: %s", [at.split(/[\\/]/).slice(-2).join("/")]));
  } catch (e) {
    log.warn(`benchmark: no report: ${String(e)}`);
  }
  lines.push(t("Load your save to go back to where you were."));
  ending = false;
  hint();
  left = { main: all ? `${t("%.1f fps on average", [all.fps])}, ${low(all.low)}` : "", rest: lines };
  if (!menuOpen)
    showLeft();
}

/** What a tour came to, for a while. */
function showLeft(): void {
  if (!left)
    return;
  hideAt = now() + TOUR_SHOWN_MS;
  timer ??= every(0.25, tick);
  show(t("Benchmark"), left.main, left.rest);
  left = null;
}

/** The tour's step: its notice, the saves' copy, then the areas. */
function tourTick(r: NonNullable<typeof touring>): void {
  const at = now();
  if (!r.tour) {
    const s = state();
    if (r.asked)
      return show(t("Benchmark"), t("Copying your saves"));
    // (at the title, in a scene, in a load: it waits for play, and gives its notice then)
    if (s.mode !== "play" || s.loading) {
      r.from = at + TOUR_NOTICE_MS;
      return show(t("Benchmark"), t("Starts once you are in the game"));
    }
    if (at < r.from)
      return show(t("Benchmark"), t("Starts in %d s", [Math.max(1, Math.ceil((r.from - at) / 1000))]),
        [t("It copies your saves, plays by itself in five places for about 5 minutes and puts your saves back."),
          t("Open the menu to stop it.")]);
    r.asked = true;
    void begun(r);
    return show(t("Benchmark"), t("Copying your saves"));
  }
  const doing = r.tour.step(), each = r.tour.timeline;
  // (the report has each second; the log every fifth, so that a tour the console ends still says how far it came)
  if (each.length > logged) {
    logged = each.length + 4;
    log.info(`benchmark: ${each.at(-1)!}`);
  }
  if (doing === "over") {
    const tour = r.tour;
    touring = null;
    return void end(tour, false);
  }
  show(`${t("Benchmark")} ${doing.index + 1}/${AREAS.length}`, doing.name,
    doing.left === null ? [] : [t("%d s left", [doing.left])]);
}

/** The saves copied, then the tour; not copied, no tour. */
async function begun(r: NonNullable<typeof touring>): Promise<void> {
  told = [];
  toldFrom = now();
  logged = 0;
  try {
    await host.benchmark("begin", "");
  } catch (e) {
    log.warn(`benchmark: it did not start: ${String(e)}`);
    if (touring !== r)
      return;
    touring = null;
    settings.set(ROW, 0);
    return note(t("Your saves could not be copied, so it did not start."));
  }
  if (touring !== r)   // (stopped meanwhile: nothing was played, the autosave is the player's again)
    return void host.benchmark("release", "");
  kept.set("tour", true);
  tell("the saves are copied, the game's autosave is held until a save is loaded");
  r.tour = new Tour(tell);
}

function tick(): void {
  const at = now();
  if (ending)
    return;
  if (touring)
    return tourTick(touring);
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

/** A line on the screen for as long as a result. */
function note(line: string): void {
  hideAt = now() + SHOWN_MS;
  timer ??= every(0.25, tick);
  show(t("Benchmark"), "", [line]);
}

/** The row as it is now, with the menu shut: a run starts, or the one going on stops. */
function begin(): void {
  const v = settings.get(ROW), seconds = typeof v === "number" ? SECONDS[v] ?? 0 : 0;
  if (ending) {   // (the saves are being put back: its own way back to Off ends here, and nothing else starts)
    if (v !== 0 && !menuOpen)
      settings.set(ROW, 0);
    return;
  }
  stop();
  if (menuOpen)
    return;
  if (v === TOUR) {
    left = null;
    touring = { from: now() + TOUR_NOTICE_MS, asked: false, tour: null };
    timer = every(0.25, tick);
    return tick();
  }
  if (!seconds)
    return showLeft();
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
  // (a save loaded, or the title: the game is where that save left it, and saves as the player set it)
  save.loaded.on(() => {
    if (!touring?.tour)
      void host.benchmark("release", "");
  });
  if (kept.get("tour")) {
    log.warn("benchmark: a tour did not come to its end. The saves as they were before it are in save/.benchmark, until the next tour");
    kept.remove("tour");
  }
  changed.on((e) => {
    // (its own way back to Off, once a run is over, is no wish to stop: the result is on the screen)
    if (e.id === ROW && !(hideAt && settings.get(ROW) === 0))
      begin();
  });
  host.changed.on((e) => {
    if (e.menuOpen === menuOpen)
      return;
    menuOpen = e.menuOpen;
    if (menuOpen && ending)
      hide();
    if (menuOpen && (run || touring)) {
      log.info("benchmark: stopped, the menu was opened");
      settings.set(ROW, 0);
    }
    begin();
  });
  begin();
}
