// The benchmark's numbers (benchmark.tsx), from the frames the renderer recorded: no game, no clock, no drawing, so the
// tests check them alone. Every time is in ms unless its name says otherwise.

import type { FrameStats, StatsHistory, SystemInfo, SystemLoad } from "longshot";

/** A frame this long is a freeze a player sees, whatever the frame rate. */
export const FREEZE_MS = 100;
/** The parts of a frame as stats.history has them, in its order, and the render thread's. */
const PARTS = ["game", "renderer", "GPU at the present", "pacing", "render thread", "GPU work", "main thread"] as const;
const RENDER_PARTS = ["recording", "GPU", "idle"] as const;

/** What a benchmark found. */
export interface Result {
  /** The seconds chosen. */
  readonly seconds: number;
  readonly frames: number;
  /** The seconds the recorded frames cover: fewer than chosen when some were not read in time. */
  readonly covered: number;
  readonly fps: number;
  /** The rate of the slowest 1% of the frames (the FPS counter's, over the whole run). */
  readonly low: number;
  readonly longest: number;
  readonly freezes: number;
  readonly freezeMs: number;
  /** Frames that built shaders or left draws out. */
  readonly marked: number;
  readonly parts: readonly number[];
  readonly renderThread: readonly number[];
  readonly gpuMs: number | null;
  readonly targetMs: number;
  readonly cpu: number | null;
  readonly gpu: number | null;
  readonly ramMb: number | null;
  readonly ramLimitMb: number | null;
}

/** The mean of what was added; null for nothing. */
class Mean {
  sum = 0;
  n = 0;
  add(v: number | null): void {
    if (v !== null)
      this.sum += v, this.n++;
  }
  get(): number | null {
    return this.n ? this.sum / this.n : null;
  }
}

/** The frames of one run, added as they are read. */
export class Tally {
  /** The frames read so far go up to here (present clock): the next read's `since`. */
  next: number;
  private readonly ms: number[] = [];
  private readonly parts = PARTS.map(() => 0);
  private readonly renderThread = RENDER_PARTS.map(() => 0);
  private marked = 0;
  private targetMs = 0;
  private readonly gpuMs = new Mean();
  private readonly cpu = new Mean();
  private readonly gpu = new Mean();
  private ramMb: number | null = null;
  private ramLimitMb: number | null = null;

  constructor(readonly seconds: number, readonly from: number) {
    this.next = from;
  }
  /** When the run ends (present clock). */
  get end(): number {
    return this.from + this.seconds * 1000;
  }

  /** The frames read (stats.history(next, true)): those that began within the run and were shown after its start. One
   *  that began before it (the menu's last) is not the run's; one still going at the end is, to its own end, so a
   *  freeze there counts whole. */
  add(h: StatsHistory): void {
    const at = new Float64Array(h.at), ms = new Float32Array(h.ms), parts = new Float32Array(h.parts);
    const rt = new Float32Array(h.renderThread), marked = new Uint8Array(h.marked);
    for (let i = 0; i < h.count; i++) {
      const began = at[i]! - ms[i]!;
      if (at[i]! <= this.next || began < this.from || began >= this.end || !(ms[i]! > 0))
        continue;
      this.ms.push(ms[i]!);
      for (let k = 0; k < PARTS.length; k++)
        this.parts[k]! += parts[i * PARTS.length + k] ?? 0;
      for (let k = 0; k < RENDER_PARTS.length; k++)
        this.renderThread[k]! += rt[i * RENDER_PARTS.length + k] ?? 0;
      this.marked += marked[i] ? 1 : 0;
    }
    if (h.count)
      this.next = Math.max(this.next, h.next);
  }

  /** What only a read of the moment says: the GPU's time, the cap, the load. */
  sample(s: FrameStats, load: SystemLoad | null): void {
    this.targetMs = s.targetMs;
    this.gpuMs.add(s.gpuMs > 0 ? s.gpuMs : null);
    if (!load)
      return;
    this.cpu.add(load.cpu);
    this.gpu.add(load.gpu);
    if (load.ramMb !== null)
      this.ramMb = Math.max(this.ramMb ?? 0, load.ramMb);
    this.ramLimitMb = load.ramLimitMb;
  }

  /** Several runs' frames as one run's, each frame counted alike; null when there is none. */
  static together(runs: readonly Tally[]): Result | null {
    const all = new Tally(runs.reduce((a, t) => a + t.seconds, 0), 0);
    for (const t of runs) {
      for (const v of t.ms)
        all.ms.push(v);
      t.parts.forEach((v, k) => (all.parts[k]! += v));
      t.renderThread.forEach((v, k) => (all.renderThread[k]! += v));
      all.marked += t.marked;
      all.targetMs = t.targetMs || all.targetMs;
      for (const k of ["gpuMs", "cpu", "gpu"] as const)
        all[k].sum += t[k].sum, all[k].n += t[k].n;
      if (t.ramMb !== null)
        all.ramMb = Math.max(all.ramMb ?? 0, t.ramMb);
      all.ramLimitMb = t.ramLimitMb ?? all.ramLimitMb;
    }
    return all.result();
  }

  /** The run's numbers; null when no frame was recorded. */
  result(): Result | null {
    const n = this.ms.length;
    if (!n)
      return null;
    const slowest = Float32Array.from(this.ms).sort().reverse(), total = this.ms.reduce((a, b) => a + b, 0);
    const few = Math.max(1, Math.floor(n / 100)), low = slowest.subarray(0, few).reduce((a, b) => a + b, 0) / few;
    const freezes = this.ms.filter((v) => v >= FREEZE_MS);
    return { seconds: this.seconds, frames: n, covered: total / 1000, fps: n * 1000 / total, low: 1000 / low,
      longest: slowest[0]!, freezes: freezes.length, freezeMs: freezes.reduce((a, b) => a + b, 0), marked: this.marked,
      parts: this.parts.map((v) => v / n), renderThread: this.renderThread.map((v) => v / n), gpuMs: this.gpuMs.get(),
      targetMs: this.targetMs, cpu: this.cpu.get(), gpu: this.gpu.get(), ramMb: this.ramMb,
      ramLimitMb: this.ramLimitMb };
  }
}

/** The frame rate was at its cap: a faster console would show the same. */
export const capped = (r: Result): boolean => r.targetMs > 0 && r.fps >= 0.97 * 1000 / r.targetMs;

/** The log's lines, always in English: what a player sends with a report. Numbers and the hardware only, nothing of the
 *  game's or the save's; `where` names a tour's area. */
export function report(r: Result, sys: SystemInfo | null, s: FrameStats | null, where = ""): string[] {
  const head = where ? `benchmark: ${where}: ` : "benchmark: ";
  const f = (v: number) => v.toFixed(1), gb = (mb: number) => (mb / 1024).toFixed(2);
  const lines = [`${head}${r.seconds} s, ${r.frames} frames: ${f(r.fps)} fps on average, 1% low ${f(r.low)} fps, `
    + `longest frame ${Math.round(r.longest)} ms; ${r.freezes} of ${FREEZE_MS} ms or more, ${f(r.freezeMs / 1000)} s in `
    + `all; ${r.marked} made shaders or left draws out; `
    + (r.targetMs > 0 ? `capped at ${Math.round(1000 / r.targetMs)} fps` : "no cap")
    + (r.covered < 0.95 * r.seconds ? `; only ${f(r.covered)} s of it was recorded` : "")];
  const parts = PARTS.map((p, k) => `${p} ${f(r.parts[k]!)}`).join(", ");
  const rt = r.renderThread.some((v) => v > 0)
    ? "; the render thread: " + RENDER_PARTS.map((p, k) => `${p} ${f(r.renderThread[k]!)}`).join(", ") : "";
  lines.push(`${head}a frame's ms: ${parts}${rt}` + (r.gpuMs !== null ? `; the GPU's own time ${f(r.gpuMs)}` : ""));
  const load = [r.cpu !== null ? `CPU ${Math.round(r.cpu)}%` : "", r.gpu !== null ? `GPU ${Math.round(r.gpu)}%` : "",
    r.ramMb !== null ? `RAM ${gb(r.ramMb)}${r.ramLimitMb !== null ? " of " + gb(r.ramLimitMb) : ""} GB at most` : ""];
  const on = [...(sys ? [sys.version, sys.cpu, sys.gpu] : []), s?.renderSize ?? "", s?.renderUpscale ?? "", ...load]
    .filter((v) => v !== "");
  if (on.length)
    lines.push(head + on.join(", "));
  return lines;
}
