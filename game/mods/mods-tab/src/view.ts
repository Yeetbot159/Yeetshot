// The Mods tab's texts and rules, apart from the drawing: a mod's name, its switch's words, its help on the list and
// its page, the list's own lines (Restart now, Safe start), About, the HUD page's places. Pure,
// so the drawing (main.tsx) and the tests read the same. The texts are the old drawing's (the renderer menu's draw_mods)
// and the loader's (a row's detail, note, state, warning and changes). The tab's own words are in the menu's language
// (longshot/i18n: strings/<lang>.json, keyed by the English, `{name}` a part filled in); the loader's are as it says them.

import { t } from "longshot/i18n";
import type { ModsHostMod, ModsHostTab } from "longshot/mods-host";

/** A page of the tab. */
export type Page =
  | { readonly kind: "list" }
  | { readonly kind: "mod"; readonly id: string }
  | { readonly kind: "permissions"; readonly id: string }
  | { readonly kind: "keybinds" }
  | { readonly kind: "commands" }
  | { readonly kind: "command"; readonly index: number }
  | { readonly kind: "hud" };

export const LIST: Page = { kind: "list" };

/** The page Back goes up to; null from the list (the menu closes). */
export function up(p: Page): Page | null {
  switch (p.kind) {
    case "list": return null;
    case "permissions": return { kind: "mod", id: p.id };
    case "command": return { kind: "commands" };
    default: return LIST;
  }
}

/** A row's name: its page's, else its folder under the mods folder, else its id. */
export function modName(r: ModsHostMod): string {
  if (r.page && r.page.name)
    return r.page.name;
  return r.folder || r.id;
}

/** What a mod's switch line says: on or off, waiting for permissions, not loaded, faulted. */
export function statusText(r: ModsHostMod): string {
  if (!r.enabled)
    return t("Off");
  switch (r.page?.status) {
    case "waiting": return t("On, waits for permissions");
    case "stopped": return t("On, stopped");
    case "failed": return t("On, its start failed");
    case "notLoaded": case "cannot": return t("On, not loaded");
    default: return t("On");
  }
}

/** The most bytes of UTF-8 an input's `help` takes (the UI refuses more: `longshot/ui`'s create faults). */
export const HELP_BYTES = 1024;

/** `s`'s length in bytes of UTF-8, as the UI counts it. */
export function utf8Bytes(s: string): number {
  let n = 0;
  for (const ch of s) {
    const c = ch.codePointAt(0)!;
    n += c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
  }
  return n;
}

/** `s` in `max` bytes: whole when it fits, else cut on a character (on a space when one is in its second half) and
 *  ended with "…". */
function cutTo(s: string, max: number): string {
  if (utf8Bytes(s) <= max)
    return s;
  let out = "", n = 0;
  for (const ch of s) {
    const b = utf8Bytes(ch);
    if (n + b > max - 3)   // (room for the "…", 3 bytes)
      break;
    out += ch;
    n += b;
  }
  const space = out.search(/\s\S*$/);
  return (space > out.length / 2 ? out.slice(0, space) : out).trimEnd() + "…";
}

/** A help box's text: the parts given (trimmed, the empty ones left out), each after a blank line, in
 *  {@link HELP_BYTES}, the first cut rather than the others ({@link fitHelp}). */
export function join(...parts: string[]): string {
  const [first = "", ...rest] = parts.map((p) => p.trim());
  return fitHelp(first, rest);
}

/** A help box's text: `first` and `after` (said on its line, kept whole: a mod's author), then the `kept` parts (the
 *  empty ones left out), each after a blank line, in {@link HELP_BYTES}. A mod's description (up to 1024 bytes) and
 *  the lines said after it can be more, so `first` is cut to the room the others leave, and only when they alone are
 *  too long is the whole cut at its end. */
export function fitHelp(first: string, kept: readonly string[], after = ""): string {
  const tail = kept.filter((p) => p !== "").join("\n\n");
  const all = [(first + after).trim(), tail].filter((p) => p !== "").join("\n\n");
  // (a UTF-16 unit is 3 bytes of UTF-8 at most, a pair 4: short text fits uncounted, and most fits counted once)
  if (all.length * 3 <= HELP_BYTES || utf8Bytes(all) <= HELP_BYTES)
    return all;
  const room = HELP_BYTES - (tail === "" ? 0 : utf8Bytes(tail) + 2) - utf8Bytes(after);
  // (less room than a few words: the others alone)
  const head = (first === "" || room < 32 ? after : cutTo(first, room) + after).trim();
  return cutTo([head, tail].filter((p) => p !== "").join("\n\n"), HELP_BYTES);
}

/** A mod's help on the list and its page's switch: what it is, by whom, and what its keys do, then the lines `after` it
 *  (a movable line's place): all kept whole, the description alone cut when they are too long together. */
export function modHelp(listBad: boolean, r: ModsHostMod, offAsked: string | null, onPage: boolean,
  after: readonly string[] = []): string {
  const by = r.page && r.page.author ? ` ${t("By {author}.", { author: r.page.author })}` : "";
  let hint = r.note ? `${r.note} ` : "";
  if (offAsked === r.id)
    hint = `${t("Turning it off stops {mods} too: they need it. Off again turns them all off.", { mods: r.dependents.join(", ") })} `;
  else if (r.asks && r.warning)
    hint += `${r.warning} ${onPage ? t("Accept turns it on.") : t("Its page's Accept accepts it.")} `;
  else if (r.build)
    hint += `${t("It waits for a build of the game (Longshot Builder).")} `;
  if (onPage)
    hint += r.live ? t("On and Off take effect at once, while you play.") : t("Its switch takes effect at the next start.");
  else if (r.system)
    hint += t("A mod of YeetShot's own: it stays first.");
  else if (r.cheatsFolder)
    hint += t("Opens its page: its switch and its cheats.");
  else
    hint += t("Opens its page: its switch, permissions and settings.");
  if (listBad && !r.listNoted)
    hint = `${t("profile.json is not a list of mods, so your switches are not read (the log says why).")} ${hint}`;
  // (a long description cut, its author kept whole after it)
  return fitHelp(r.detail.trim(), [hint.trim(), ...after.map((l) => l.trim())], by);
}

/** The list's Restart now line: its value and its help. */
export function restartLine(tab: ModsHostTab): { value: string; help: string } {
  const n = tab.rebuild.length;
  let help = t("The mods' order or switches changed: they apply at the next start.");
  if (n > 0)
    help += ` ${tab.builder
      ? (n === 1 ? t("1 mod has code that waits for a build: Longshot Builder builds the game first, then starts it again.")
        : t("{n} mods have code that waits for a build: Longshot Builder builds the game first, then starts it again.", { n }))
      : (n === 1 ? t("1 mod has code that waits for a build, and only Longshot Builder can build it: this game was not started "
        + "by it, so the code applies once you start the game from Longshot Builder.")
        : t("{n} mods have code that waits for a build, and only Longshot Builder can build it: this game was not started by "
        + "it, so the code applies once you start the game from Longshot Builder.", { n }))}`;
  return {
    value: n > 0 && tab.builder ? t("Build, then start") : t("To apply"),
    help: join(help, t("Enter saves the settings and starts the game again now. Progress since your last save is lost.")),
  };
}

/** The list's Safe start line: nothing to press (a safe start is the builder's or the game's): its label, value, help. */
export function safeLine(safe: number): { label: string; value: string; help: string } {
  if (safe === 1)
    return { label: t("Started without mods (safe start)"), value: t("Set for this game"), help: join(
      t("This game was started with Safe start (HOS_NO_MODS, the launcher's Safe start): no mods but YeetShot's own."),
      t("Start the game without it to have your mods again.")) };
  if (safe === 2)
    return { label: t("Started without mods (safe start)"), value: t("From the builder"), help: join(
      t("Started without mods (safe start): Longshot Builder started this game with no mods but YeetShot's own, and the "
        + "list is kept as it was."),
      t("Start the game again from Longshot Builder or the launcher to have your mods again.")) };
  return { label: t("Safe start"), value: t("From the builder"), help: t("A start with no mods but YeetShot's own, for a mod "
    + "that keeps the game from starting or playing: the launcher's Safe start, or Longshot.exe play --safe-start. The list "
    + "and your mods are kept.") };
}

/** A mod's state as its line in the list says it, in a word or two; `act`: the player has something to do (or to know),
 *  drawn in the warning colour, the rest muted. */
export function listStatus(r: ModsHostMod): { text: string; act: boolean } {
  if (!r.enabled)
    return { text: t("Off"), act: false };
  if (r.asks && r.warning)
    return { text: t("Needs your OK"), act: true };
  if (r.build)
    return { text: t("Waits for a build"), act: false };
  const p = r.page;
  switch (p?.status) {
    case "starting": return { text: t("Starting"), act: false };
    case "waiting": return { text: t("Waits for permissions"), act: true };
    case "stopped": return { text: t("Stopped"), act: true };
    case "failed": return { text: t("Failed"), act: true };
    case "notLoaded": return { text: t("Not loaded"), act: true };
    case "cannot": return { text: t("Cannot run"), act: true };
    default: break;
  }
  return { text: t("On"), act: false };
}

/** What a mod has, from the loader's line about it ("Has: a script. Permissions: ..."): its parts, without the label
 *  the page says beside them (its permissions are a page of their own). */
function hasOf(detail: string): string {
  const m = /^Has: (.*?)\.(?: Permissions: .*)?$/.exec(detail);
  const upper = (x: string) => x.charAt(0).toUpperCase() + x.slice(1);
  return m ? `${upper(m[1] ?? "")}.` : detail;
}

/** The loader's note about a mod, without the state it starts with when the page says that. */
function noteOf(r: ModsHostMod): string {
  const state = r.page?.state.trim() ?? "";
  const note = r.note.trim();
  return state && note.startsWith(state) ? note.slice(state.length).trim() : note;
}

/** The page's About lines: label and text, each said only when it has something, and once. */
export function about(r: ModsHostMod): [string, string][] {
  const out: [string, string][] = [];
  const p = r.page;
  if (modName(r) !== r.id)
    out.push([t("ID"), r.id]);
  if (p) {
    if (p.version)
      out.push([t("Version"), p.author ? t("{version}, by {author}", { version: p.version, author: p.author }) : p.version]);
    if (p.state)
      out.push([t("State"), p.state]);
    if (p.changes)
      out.push([t("Changes"), p.changes]);
  }
  out.push([t("Has"), hasOf(r.detail) || t("Nothing YeetShot uses.")]);
  if (r.modules)
    out.push([t("Code modules"), r.modules]);
  const note = noteOf(r);
  if (note)
    out.push([t("Notes"), note]);
  return out;
}

/** The HUD page's option of a place (`own`, a region, `hidden`). */
export function placeLabel(place: string): string {
  return place === "own" ? t("Its own place") : place === "hidden" ? t("Hidden") : place;
}

/** A permission's risk as a short mark beside it: a high one's alone (an unsafe one's words say what it can do). */
export function riskMark(risk: string): string {
  return risk === "high" ? t("High risk") : "";
}

/** A mod's name by its manifest id (its row's, else the id). */
export function nameOf(tab: ModsHostTab, id: string): string {
  const r = tab.mods.find((m) => m.page?.id === id);
  return r ? modName(r) : id;
}

/** The row id of a manifest id (what an edit names). */
export function rowIdOf(tab: ModsHostTab, id: string): string {
  return tab.mods.find((m) => m.page?.id === id)?.id ?? id;
}
