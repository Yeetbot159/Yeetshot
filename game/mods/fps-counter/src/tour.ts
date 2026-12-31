// The benchmark's tour (the Benchmark row's "5 areas"): Link taken to five places one after another and walked the same way
// through each while its frames are counted, so two runs can be compared. Between the first two he goes on foot, through
// the gate, as a player does; to the others as the Debug tab's Teleport takes him. Only the travelling, the walking and the
// counting are here, and what is said of them (`say`); benchmark.tsx draws, logs, and keeps the player's saves.
//
// The walk is the sticks alone (a pad filter, on only while he walks): straight in from the entrance, then round in a circle
// with the camera turning, so the area is seen from all sides. The buttons stay the player's.

import * as camera from "longshot/camera";
import { mapLoaded, mapLoading, state } from "longshot/game";
import { pad } from "longshot/input";
import * as player from "longshot/player";
import stats from "longshot/stats";
import { now } from "longshot/time";
import { destinations, travel } from "longshot/world";
import type { FrameStats, Stick, Subscription } from "longshot";
import { Tally } from "./tally.ts";
import type { Result } from "./tally.ts";

/** Where it goes, by the child's map (the adult's is the same destination's), and the names the Teleport lists: a forest,
 *  the open field, a town, a cave, water. Another place, order, time or walk is another ROUTE: the log says which, so
 *  numbers of two routes are not held against each other. */
export const AREAS = [
  { map: "KokiriForest_Child", name: "Kokiri Forest" },
  { map: "HyruleField_Child", name: "Hyrule Field" },
  { map: "Market_Child", name: "Market" },
  { map: "GoronCity_Child", name: "Goron City" },
  { map: "ZoraDomain_Child", name: "Zora's Domain" },
] as const;
export const ROUTE = 2;
/** The first area is entered on foot: he is put down on this map, just inside its gate to that area, and turns back. */
export const GATE = { map: "HyruleField_Child", name: "Hyrule Field" } as const;
/** An area's measured seconds, and how long Link must have stood in it in play before them (it streams in, its first
 *  shaders are made). */
export const AREA_SECONDS = 20;
const SETTLE_MS = 5000;
/** The same before the gate, and how long he may take to walk through it. */
const GATE_SETTLE_MS = 3000, GATE_WALK_MS = 15000;
/** An area not in play by then is left out: refused, or a scene that waits for the player. */
const ARRIVE_MS = 90000;
/** The travel asked again when no load came of it (the game takes one every 8 s). */
const AGAIN_MS = 20000, REFUSED_MS = 9000;
/** The wait for an area's last frame to be recorded, at most. */
const LATE_MS = 2000;

/** The sticks `at` seconds into an area. */
export function walk(at: number): { left: Stick; right: Stick } {
  return { left: { x: 0, y: 1 }, right: { x: at < 5 ? 0 : 0.5, y: 0 } };
}

/** A way over the ground, one long. */
export interface Way {
  readonly x: number;
  readonly z: number;
}

/** Where the camera looks over the ground; null with no camera, or one that looks straight down. */
function ahead(): Way | null {
  const c = camera.state();
  if (!c)
    return null;
  const x = c.target.x - c.position.x, z = c.target.z - c.position.z, n = Math.hypot(x, z);
  return n > 0.01 ? { x: x / n, z: z / n } : null;
}

/** The left stick that takes him `to` while the camera looks along `look`: the stick is the camera's, the way is not. */
export function stickFor(to: Way, look: Way): Stick {
  return { x: to.z * look.x - to.x * look.z, y: to.x * look.x + to.z * look.z };
}

/** An area as it went: its numbers, or null and why it has none. */
export interface Area {
  readonly name: string;
  readonly result: Result | null;
  /** Why it was left out, or cut short; "" for neither. */
  readonly why: string;
}

/** The way through the gate: how long the next map took to load, or null and why he did not go through. */
export interface Gate {
  readonly loadMs: number | null;
  readonly why: string;
}

/** What a tour is doing: on the way to an area (`gate`: to and through the gate), or in it with `left` seconds to measure. */
export type Doing = { readonly name: string; readonly index: number; readonly left: number | null; readonly gate: boolean }
  | "over";

export class Tour {
  readonly areas: Area[] = [];
  gate: Gate | null = null;
  /** One line a second: the time, the area, what he does, where he stands, how it runs. */
  readonly timeline: string[] = [];
  /** The last numbers of the moment read (the render size, for the report). */
  last: FrameStats | null = null;
  private readonly tallies: Tally[] = [];
  private readonly subs: Subscription[] = [];
  private readonly began = now();
  /** The area on the list; -1: the gate before the first. */
  private index = -1;
  /** This area's start, its last travel asked for (0: none yet) and which one it was. */
  private since = now();
  private asked = 0;
  private ask = 0;
  private againAt = 0;
  private refused = "";
  private arrived = false;
  private settled = 0;
  private tally: Tally | null = null;
  private cut = "";
  /** The walk back to the gate: its start (0: not yet) and its way. */
  private walking = 0;
  /** The load going on: its start, 0 for none. */
  private loading = 0;
  /** The timeline's next second and the frames it has read. */
  private lineAt = now();
  private lineFrom = now();

  constructor(private readonly say: (line: string) => void) {
    this.subs.push(mapLoading.on((e) => {
      this.loading = now();
      this.say(`a map loads${e.from ? `, ${e.from} left` : ""}`);
    }), mapLoaded.on((e) => {
      const took = this.loading ? now() - this.loading : 0;
      this.loading = 0;
      this.say(`${e.map} loaded in ${(took / 1000).toFixed(1)} s`);
      if (this.walking) {
        // (the gate's own load: he is in the first area, or somewhere he was not meant to go)
        const there = this.here(e.map, AREAS[0].map);
        this.gateDone(there ? { loadMs: took, why: "" } : { loadMs: null, why: `the way led to ${e.map}` });
        this.arrived = there;
      } else if (this.asked && this.here(e.map, this.want()!))
        this.arrived = true;
    }));
    this.say(`the tour begins: route ${ROUTE}, ${AREAS.map((a) => a.name).join(", ")}`);
  }

  /** The map he is to be on now; null once it is over. */
  private want(): string | null {
    return this.index < 0 ? GATE.map : AREAS[this.index]?.map ?? null;
  }

  /** Whether `map` is `want`'s, for either age. */
  private here(map: string | null, want: string): boolean {
    return map !== null && destinations().some((d) => d.child === want && (d.child === map || d.adult === map));
  }

  /** On to the next area. */
  private on(): void {
    this.walkOff();
    this.index++;
    this.since = now();
    this.asked = this.settled = this.againAt = this.walking = 0;
    this.arrived = false;
    this.refused = this.cut = "";
    this.tally = null;
  }

  private next(result: Result | null, why: string): void {
    const name = AREAS[this.index]!.name;
    this.areas.push({ name, result, why });
    this.say(result ? `${name}: ${result.fps.toFixed(1)} fps on average${why ? `; ${why}` : ""}` : `${name}: left out, ${why}`);
    this.on();
  }

  private gateDone(g: Gate): void {
    this.gate = g;
    this.say(g.loadMs !== null ? `through the gate to ${AREAS[0].name} on foot` : `not through the gate: ${g.why}`);
    this.on();
  }

  private filter: Subscription | null = null;
  private walkOff(): void {
    this.filter?.off();
    this.filter = null;
  }

  private send(at: number): void {
    const mine = ++this.ask, map = this.want()!;
    this.asked = at;
    this.againAt = at + AGAIN_MS;
    this.say(`travel to ${map}`);
    const no = (why: string) => {
      // (an answer to an earlier ask, or after Link got there: nothing to do)
      if (mine !== this.ask || this.arrived)
        return;
      this.say(`the game did not take the travel to ${map}: ${why}`);
      this.refused = why;
      this.againAt = now() + REFUSED_MS;
    };
    travel(map).then((r) => r.done || no(r.why ?? "refused"), (e: unknown) => no(String(e)));
  }

  /** Back the way he came in, whatever the camera does meanwhile. */
  private turnBack(at: number): boolean {
    const in_ = ahead();
    if (!in_)
      return false;
    const back = { x: -in_.x, z: -in_.z };
    this.walking = at;
    this.say(`${GATE.name}: he turns back to the gate`);
    this.filter = pad.intercept((draft) => {
      const w = stickFor(back, ahead() ?? in_);
      draft.left.x = w.x, draft.left.y = w.y;
      draft.right.x = draft.right.y = 0;
    });
    return true;
  }

  /** The timeline's line of this second. */
  private line(at: number, name: string, does: string): void {
    if (at < this.lineAt)
      return;
    this.lineAt = at + 1000;
    const h = stats.history(this.lineFrom, true), p = player.state()?.position, load = stats.load(), s = state();
    let frames = 0, sum = 0, longest = 0;
    if (h) {
      for (const [i, ms] of new Float32Array(h.ms).entries())
        if (i < h.count && ms > 0)
          frames++, sum += ms, longest = Math.max(longest, ms);
      this.lineFrom = Math.max(this.lineFrom, h.next);
    }
    const t = Math.round((at - this.began) / 1000), f = (v: number) => v.toFixed(1);
    this.timeline.push([`${Math.floor(t / 60)}:${String(t % 60).padStart(2, "0")}`, name, does, s.map ?? "no map",
      p ? `at ${f(p.x)} ${f(p.y)} ${f(p.z)}` : "no Link",
      frames ? `${f(frames * 1000 / sum)} fps, longest ${Math.round(longest)} ms` : "no frame",
      ...(load && load.ramMb !== null ? [`${Math.round(load.ramMb)} MB`] : [])].join(" | "));
  }

  /** Called four times a second: what the tour does now. */
  step(): Doing {
    const d = this.doing();
    if (d !== "over") {
      const does = this.loading ? "loading" : d.left !== null ? "measured" : this.walking ? "to the gate"
        : this.arrived ? "settling" : "on the way";
      this.line(now(), d.name, does);
    }
    return d;
  }

  private doing(): Doing {
    const at = now(), area = this.index < 0 ? GATE : AREAS[this.index], want = this.want();
    if (!area || !want)
      return "over";
    const doing = (left: number | null): Doing => ({ name: area.name, index: Math.max(this.index, 0), left,
      gate: this.index < 0 });
    const s = state(), inPlay = s.mode === "play" && !s.loading;
    this.last = stats.frame("breakdown", true) ?? this.last;

    if (this.tally) {
      const t = this.tally, h = stats.history(t.next, true);
      if (h)
        t.add(h);
      if (!this.cut && at < t.end) {
        if (inPlay && this.here(s.map, want)) {
          if (this.last)
            t.sample(this.last, stats.load());
          return doing(Math.ceil((t.end - at) / 1000));
        }
        this.cut = `cut short after ${Math.floor((at - t.from) / 1000)} s: ` + (this.here(s.map, want) ? s.mode : "left the area");
      }
      this.walkOff();
      if (!this.cut && t.next < t.end && at < t.end + LATE_MS)
        return doing(0);
      const result = t.result();
      if (result)
        this.tallies.push(t);
      this.next(result, this.cut || (result ? "" : "the renderer recorded no frame"));
      return this.doing();
    }

    if (this.walking) {
      // (its load going on: mapLoaded says where it led)
      if (this.loading ? at - this.walking >= ARRIVE_MS : at - this.walking >= GATE_WALK_MS) {
        this.gateDone({ loadMs: null, why: this.loading ? "its load did not end" : "he did not reach it in time" });
        return this.doing();
      }
      return doing(null);
    }
    if (at - this.since >= ARRIVE_MS) {
      const why = this.arrived ? "not in play in time" : this.refused || "the game did not go there";
      if (this.index < 0)
        this.gateDone({ loadMs: null, why });
      else
        this.next(null, why);
      return this.doing();
    }
    if (!this.arrived) {
      if (inPlay && at >= this.againAt)
        this.send(at);
      return doing(null);
    }
    // (a scene on arriving, a menu: the settling begins again after it)
    if (!inPlay)
      this.settled = 0;
    else if (!this.settled)
      this.settled = at;
    else if (at - this.settled >= (this.index < 0 ? GATE_SETTLE_MS : SETTLE_MS)) {
      if (this.index < 0)
        this.turnBack(at);
      else {
        const t = this.tally = new Tally(AREA_SECONDS, at);
        this.say(`${area.name}: measured from now, ${AREA_SECONDS} s`);
        this.filter = pad.intercept((draft) => {
          const w = walk((now() - t.from) / 1000);
          draft.left.x = w.left.x, draft.left.y = w.left.y;
          draft.right.x = w.right.x, draft.right.y = w.right.y;
        });
      }
    }
    return doing(null);
  }

  /** Every area's frames as one run; null when none was measured. */
  overall(): Result | null {
    return Tally.together(this.tallies);
  }

  /** No walk, no listener: he is the player's again. An area under way is left as it is, not measured. */
  stop(): void {
    this.walkOff();
    for (const s of this.subs.splice(0))
      s.off();
    this.index = AREAS.length;
    this.walking = 0;
    this.ask++;
  }
}
