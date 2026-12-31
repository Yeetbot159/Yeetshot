// The benchmark's tests, on the fake game: what it makes of the frames recorded, and the row's run from the menu shut to
// the result on the screen, under the row and in the log.
// (tally, not benchmark: after fps-counter.test.ts by name. The fake renderer keeps what was asked of it from one test to
// the next, and that file checks that the mod asks nothing while everything is Off.)

import type { FakeGame, FakeStats, Tests } from "longshot/testing";
import type { FrameStats, StatsHistory } from "longshot";
import { now } from "longshot/time";
import { Tally, capped, report } from "../src/tally.ts";

/** Frames shown one after another from `from` (present clock), of these times, as stats.history gives them. */
function history(from: number, ms: readonly number[], marked: readonly number[] = []): StatsHistory {
  let at = from;
  const ats = ms.map((v) => (at += v));
  return { count: ms.length, next: at, slotMs: 62.5, at: Float64Array.from(ats).buffer, ms: Float32Array.from(ms).buffer,
    parts: Float32Array.from(ms.flatMap((v) => [v / 2, v / 4, 0, v / 4, 0, 0, 0])).buffer,
    renderThread: Float32Array.from(ms.flatMap((v) => [v, 0, 0])).buffer,
    marked: Uint8Array.from(ms.map((_, i) => (marked.includes(i) ? 1 : 0))).buffer };
}
const near = (a: number, b: number, by = 0.01) => Math.abs(a - b) <= by;
const panel = (game: FakeGame) => game.ui.tree().filter((r) => r.surface === "hud" && !r.closed);   // (the counter is Off here)
const words = (game: FakeGame): string[] =>
  game.ui.findAll({ kind: "Text" }).map((n) => game.ui.text(n));

const STATS: FakeStats = { detail: "breakdown", fps: 40, gameFps: 40, targetMs: 1000 / 60, frameMs: 25, lowFps: 20,
  parts: [10, 5, 0, 10, 0, 0, 0], renderThread: [20, 0, 5], gpuMs: 12, version: "YeetShot v9", cpu: "A CPU", gpu: "A GPU",
  driver: "1.0", render: ["Render 1280x720", "FSR"], load: { cpu: 40, gpu: 80, ramMb: 4096, ramLimitMb: 8192 } };

/** Plays `seconds` at 20 updates a second, the renderer showing a frame each 50 ms but the one at `freeze` seconds (of
 *  this stretch), which takes 500 ms. */
async function play(game: FakeGame, seconds: number, freeze = -1): Promise<void> {
  const samples: { at: number; ms: number }[] = [];
  let shownAt = now();
  const start = shownAt;
  for (let i = 0; i < seconds * 20; i++) {
    const held = freeze >= 0 && now() >= start + freeze * 1000 && now() < start + freeze * 1000 + 450;
    if (!held && now() > shownAt) {
      samples.push({ at: now(), ms: now() - shownAt });
      shownAt = now();
    }
    game.frameStats({ ...STATS, samples: samples.slice(-80) });
    await game.frames(1, { dt: 0.05 });
  }
}
const lines = (game: FakeGame) => game.logs.map((l) => l.text).filter((t) => t.startsWith("benchmark:"));

export default {
  "the average, the 1% low, the longest frame and the freezes": async (_game, assert) => {
    const t = new Tally(30, 1000);
    // 198 frames of 10 ms and two of 200 ms: 2.38 s, the slowest 1% being those two
    t.add(history(1000, [...Array(198).fill(10), 200, 200], [0, 199]));
    const r = t.result()!;
    assert.equal(r.frames, 200);
    assert.ok(near(r.fps, 200 / 2.38), `${r.fps}`);
    assert.ok(near(r.low, 5), `the slowest 1%: ${r.low}`);
    assert.equal(r.longest, 200);
    assert.deepEqual([r.freezes, r.freezeMs, r.marked], [2, 400, 2]);
    assert.ok(near(r.parts[0]!, 11.9 / 2) && near(r.renderThread[0]!, 11.9), JSON.stringify(r.parts));
    assert.equal(new Tally(30, 0).result(), null, "no frame: no result");
  },

  "a frame is counted once, and only the run's": async (_game, assert) => {
    const t = new Tally(1, 1000);
    t.add(history(900, [150, 50]));   // (the first began before the run)
    t.add(history(900, [150, 50]));   // (read again)
    assert.deepEqual([t.result()!.frames, t.next], [1, 1100]);
    t.add(history(1100, [800, 700, 50]));   // (one still going at the end counts whole, the next is not the run's)
    const r = t.result()!;
    assert.deepEqual([r.frames, r.longest, Math.round(r.covered * 1000)], [3, 800, 1550]);
  },

  "the report: the cap, what was not recorded, no line for what is not known": async (_game, assert) => {
    const t = new Tally(30, 0);
    t.add(history(0, Array(60).fill(1000 / 60)));
    const r = { ...t.result()!, targetMs: 1000 / 60 };
    assert.ok(capped(r) && !capped({ ...r, targetMs: 0 }) && !capped({ ...r, fps: 50 }));
    const [first, second, third] = report(r, null, null);
    assert.ok(first!.includes("60.0 fps on average") && first!.includes("capped at 60 fps"), first);
    assert.ok(first!.includes("only 1.0 s of it was recorded"), first);
    assert.ok(second!.includes("game 8.3") && !second!.includes("the GPU's own time"), second);
    assert.equal(third, undefined);
    const full = report(r, { version: "v9", cpu: "C", gpu: "G", driver: "d" }, { renderSize: "1280x720",
      renderUpscale: "" } as FrameStats);
    assert.equal(full[2], "benchmark: v9, C, G, 1280x720");
  },

  "Off: nothing drawn": async (game, assert) => {
    game.frameStats(STATS);
    await game.frames(30);
    assert.equal(panel(game).length, 0);
  },

  "a run: chosen in the menu, started as it shuts, its result shown, logged and kept": async (game, assert) => {
    game.menu.open();
    await game.frames(2);
    game.setSetting("benchmark", 1);
    await play(game, 2);
    assert.equal(panel(game).length, 0, "nothing while the menu is open");
    game.menu.open(false);
    await play(game, 1);
    assert.ok(words(game).some((w) => /^Starts in [23] s$/.test(w)), JSON.stringify(words(game)));
    await play(game, 3);
    assert.ok(words(game).some((w) => /^\d+ s left$/.test(w)), JSON.stringify(words(game)));
    assert.deepEqual(lines(game), []);
    await play(game, 32, 5);
    const said = words(game), log = lines(game);
    assert.ok(said.includes("Longest frame: 500 ms") && said.includes("Freezes of 0.1 s or more: 1"), JSON.stringify(said));
    assert.equal(log.length, 3, JSON.stringify(log));
    assert.ok(log[0]!.startsWith("benchmark: 30 s, ") && log[0]!.includes("longest frame 500 ms; 1 of 100 ms or more"), log[0]);
    assert.ok(!log[0]!.includes("was recorded"), log[0]);
    assert.ok(log[2]!.includes("YeetShot v9, A CPU, A GPU") && log[2]!.includes("CPU 40%, GPU 80%, RAM 4.00 of 8.00 GB"), log[2]);
    assert.equal(game.setting("benchmark"), 0, "the row back at Off");
    assert.ok(game.menuRow("benchmark")!.hints[0]!.startsWith("Last result: "), JSON.stringify(game.menuRow("benchmark")));
    assert.equal(game.optionsLine("benchmark"), null, "a run is never kept for the next start");
    await play(game, 31);
    assert.equal(panel(game).length, 0, "the result goes after half a minute");

    // (the next one shows the last beside it)
    game.setSetting("benchmark", 1);
    await play(game, 36);
    assert.ok(words(game).some((w) => w.startsWith("Last time: ")), JSON.stringify(words(game)));
  },

  "opening the menu stops a run, and the row goes back to Off": async (game, assert) => {
    game.setSetting("benchmark", 2);
    await play(game, 6);
    assert.equal(panel(game).length, 1);
    game.menu.open();
    await play(game, 1);
    assert.equal(panel(game).length, 0);
    assert.equal(game.setting("benchmark"), 0);
    game.menu.open(false);
    await play(game, 5);
    assert.equal(panel(game).length, 0, "not started again");
    assert.deepEqual(lines(game), ["benchmark: stopped, the menu was opened"]);
  },

  "no frame recorded: said in the log, the panel taken away": async (game, assert) => {
    game.frameStats(null);
    game.setSetting("benchmark", 1);
    await game.frames(20 * 37, { dt: 0.05 });
    assert.equal(panel(game).length, 0);
    assert.deepEqual(lines(game), ["benchmark: the renderer recorded no frame"]);
  },
} satisfies Tests;
