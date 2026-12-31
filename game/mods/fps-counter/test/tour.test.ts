// The benchmark's tour (tour.ts, benchmark.tsx) on the fake game, which plays the game's part: a map loads where the tour
// asked to go, and behind the gate when Link was walked back to it.
// (tour: after fps-counter.test.ts by name, as tally.test.ts is)

import type { FakeGame, FakeStats, Tests } from "longshot/testing";
import { now } from "longshot/time";
import { AREAS, stickFor } from "../src/tour.ts";

const STATS: FakeStats = { detail: "breakdown", fps: 40, gameFps: 40, targetMs: 1000 / 60, frameMs: 25, lowFps: 20,
  parts: [10, 5, 0, 10, 0, 0, 0], renderThread: [20, 0, 5], gpuMs: 12, version: "YeetShot v9", cpu: "A CPU", gpu: "A GPU",
  driver: "1.0", render: ["Render 1280x720", "FSR"], load: { cpu: 40, gpu: 80, ramMb: 4096, ramLimitMb: 8192 } };
const near = (a: number, b: number, by = 0.01) => Math.abs(a - b) <= by;
const lines = (game: FakeGame) => game.logs.map((l) => l.text).filter((t) => t.startsWith("benchmark:"));
const said = (game: FakeGame, what: string | RegExp) => lines(game).some((l) => (typeof what === "string" ? l.includes(what) : what.test(l)));
const words = (game: FakeGame): string[] => game.ui.findAll({ kind: "Text" }).map((n) => game.ui.text(n));

/** The game's part, for `seconds` or until `over`: 20 updates a second, a frame shown each 50 ms, a map asked for loaded
 *  2 s after; `gate`: he comes through it after 4 s of walking back. */
async function play(game: FakeGame, seconds: number, options: { gate?: boolean; refuse?: string; over?: () => boolean } = {}): Promise<void> {
  const samples: { at: number; ms: number }[] = [];
  let shownAt = now(), heard = lines(game).length, load: { map: string; at: number } | null = null, back = 0;
  game.camera.set({ position: { x: 0, y: 2, z: 5 }, target: { x: 0, y: 1, z: 0 } });
  game.setPlayer({ position: { x: 1, y: 2, z: 3 } });
  for (let i = 0; i < seconds * 20 && !options.over?.(); i++) {
    const all = lines(game);
    for (; heard < all.length; heard++) {
      const map = /travel to (\w+)$/.exec(all[heard]!)?.[1];
      if (map && map !== options.refuse) {
        load = { map, at: now() + 2000 };
        game.setState({ mode: "loading", loading: true });
      }
    }
    // (he came in looking along -z: back is +z, the stick towards the camera)
    back = game.input.gameReads.left.y < -0.9 ? back + 1 : 0;
    if (options.gate && back === 80) {
      load = { map: "KokiriForest_Child", at: now() + 3000 };
      game.setState({ mode: "loading", loading: true });
    }
    if (load && now() >= load.at) {
      game.enterMap(load.map);
      load = null;
    }
    samples.push({ at: now(), ms: now() - shownAt || 50 });
    shownAt = now();
    game.frameStats({ ...STATS, samples: samples.slice(-80) });
    await game.frames(1, { dt: 0.05 });
  }
}

export default {
  "the stick that takes him one way, however the camera looks": async (_game, assert) => {
    const is = (s: { x: number; y: number }, x: number, y: number) => assert.ok(near(s.x, x) && near(s.y, y), JSON.stringify(s));
    is(stickFor({ x: 0, z: -1 }, { x: 0, z: -1 }), 0, 1);   // (the camera's own way: straight on)
    is(stickFor({ x: 0, z: 1 }, { x: 0, z: -1 }), 0, -1);
    is(stickFor({ x: 1, z: 0 }, { x: 0, z: -1 }), 1, 0);    // (looking along -z, +x is to the right)
    is(stickFor({ x: 0, z: 1 }, { x: 1, z: 0 }), 1, 0);     // (looking along +x, +z is)
  },

  "a whole tour: through the gate, five areas measured, the saves put back": async (game, assert) => {
    game.enterMap("KakarikoVillage_Child");
    game.setSetting("benchmark", 4);
    await play(game, 5);
    assert.ok(words(game).some((w) => w.startsWith("It copies your saves")), JSON.stringify(words(game)));
    assert.ok(!said(game, "travel to"), "Link is left alone during the notice");
    await play(game, 400, { gate: true, over: () => said(game, "the saves are as they were") });
    await play(game, 3);
    const all = lines(game).join("\n");
    const order = ["the saves are copied", "travel to HyruleField_Child", "he turns back to the gate",
      "through the gate to Kokiri Forest on foot", ...AREAS.map((a) => `${a.name}: measured from now`), "5 of 5 areas",
      "the saves are as they were before it"];
    let at = -1;
    for (const o of order) {
      const next = all.indexOf(o, at + 1);
      assert.ok(next > at, `${o}, after ${all.slice(0, Math.max(0, at)).split("\n").at(-1)}\n${all}`);
      at = next;
    }
    assert.ok(!all.includes("travel to KokiriForest"), "he went there on foot");
    assert.ok(all.includes("KokiriForest_Child loaded in 3.0 s"), all);
    assert.ok(/\| Market \| measured \| Market_Child \| at 1.0 2.0 3.0 \| 20.0 fps, longest \d+ ms \| 4096 MB/.test(all), all);
    const shown = words(game);
    for (const w of [...AREAS.map((a) => `${a.name}: 20.0 fps`), "Through the gate on foot: loaded in 3.0 s",
      "Your saves are as they were before it.", "Load your save to go back to where you were."])
      assert.ok(shown.some((s) => s.startsWith(w)), `${w} in ${JSON.stringify(shown)}`);
    assert.equal(game.setting("benchmark"), 0);
    assert.ok(near(game.input.gameReads.left.y, 0) && near(game.input.gameReads.right.x, 0), "the sticks are the player's again");
  },

  "a gate not reached and a place the game refuses: said, and the tour goes on": { timeout: 12000, run: async (game, assert) => {
    game.enterMap("KakarikoVillage_Child");
    game.setSetting("benchmark", 4);
    await play(game, 600, { refuse: "Market_Child", over: () => said(game, "the saves are as they were") });
    const all = lines(game).join("\n");
    assert.ok(all.includes("not through the gate: he did not reach it in time") && all.includes("travel to KokiriForest_Child"), all);
    assert.ok(all.includes("Market: left out") && all.includes("4 of 5 areas"), all);
  } },

  "stopped by the menu: the saves put back, what it found shown once the menu is shut": async (game, assert) => {
    game.enterMap("KakarikoVillage_Child");
    game.setSetting("benchmark", 4);
    await play(game, 200, { gate: true, over: () => said(game, "Hyrule Field: measured from now") });
    game.menu.open();
    await play(game, 2);
    assert.ok(said(game, "stopped before its end") && said(game, "the saves are as they were before it"), lines(game).join("\n"));
    assert.equal(game.setting("benchmark"), 0);
    assert.equal(words(game).length, 0, "nothing while the menu is open");
    assert.ok(near(game.input.gameReads.left.y, 0), "no walk");
    game.menu.open(false);
    await play(game, 1);
    assert.ok(words(game).some((w) => w.startsWith("Kokiri Forest: 20.0 fps")), JSON.stringify(words(game)));
    const was = lines(game).length;
    await play(game, 20);
    assert.equal(lines(game).length, was, "nothing goes on");
  },

  "stopped before it began: nothing was done": async (game, assert) => {
    game.enterMap("KakarikoVillage_Child");
    game.setSetting("benchmark", 4);
    await play(game, 4);
    game.menu.open();
    await play(game, 1);
    game.menu.open(false);
    await play(game, 15);
    assert.ok(!said(game, "the saves") && !said(game, "travel to"), lines(game).join("\n"));
    assert.equal(words(game).length, 0);
  },
} satisfies Tests;
