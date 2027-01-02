"""The line between the generic Switch emulation (host/, gpu/) and the game (game/), in the source, without a game.

- host/ and gpu/ include nothing of game/ but game/game.h (what the game gives them);
- game/ includes nothing of host/ or gpu/ but host/game_host.h (what the host gives the game) and the lift's runtime
  (a64.h, gen/rt: Ctx, the guest's registers and memory); a <...> system header Linux finds in host/posix (<windows.h>:
  the Win32 API's stand-in there) is the system's; a crate that compiles vendored C may include it, from the folder its
  build script adds (third_party/: the script crate's QuickJS-ng), never host/ or gpu/;
- no file of host/ or gpu/ names a symbol after the game's title (an identifier with the title's initials as its
  prefix, hos_ or not) outside its comments and strings: the game's hooks have generic names in game/game.h;
- a host symbol game/ declares for itself (an extern or a prototype of a function or variable host/ defines) is declared
  by host/game_host.h too (or a header it includes): the header is all the game takes, no side door beside it;
- the data every lifted store or replace site touches (the page marks a64_dirty, the GPU page bitmap a64_gpu_pages, the
  replace sites' thread-local hos_site_callee) is the game module's: builder/rt/a64_rt.c defines each, and no file of
  host/, gpu/ or game/ defines one (the runtime reaches the callee through hos_site_callee_get and _set: Windows cannot
  import thread-local data).

An include, "..." or <...>, is followed as the build finds it (builder/crates/build-compile's plan): a "..." from the
file's own folder first, then the -I folders, the host's and the game's -I host/posix and -I host, the renderer's
-I host/posix and -I gpu/vk, and the lift's runtime; an include in a comment is none. Then the check is run over the tree
with a crossing planted, one at a time, and must fail on each: a game header included from host/nn_hid.c, an game_ symbol
there, a game header reached through the renderer's -I gpu/vk, a host header reached with <...> from game/, and a host
symbol game/ declares that host/game_host.h does not. A check that passes everything is no check. Standard library only.

python -I -B tests/test_game_boundary.py
"""
import os
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCES = (".c", ".cc", ".cpp", ".h", ".hh", ".hpp", ".inc", ".inl", ".def")
# (third-party code the renderer compiles: not Longshot's, and none of it is the game's)
NOT_OURS = ("gpu/vk/eden/", "gpu/vk/sirit/", "third_party/")
GAME_FOR_THE_HOST = {"game/game.h"}
HOST_FOR_THE_GAME = {"host/game_host.h"}
RUNTIME = {"a64.h", "a64_config.h"}   # (gen/rt: the lift's runtime headers, builder/rt in the repository)
# (the Win32 API's headers on Linux, <windows.h> and its kin: host/posix stands in for the system's, which Windows' own
# headers are; a <...> include found there is the system's, not the host's)
POSIX = "host/posix/"
# (a game crate's build script's own -I, to vendored code under third_party/: game/crates/script/build.rs's QuickJS-ng)
VENDORED = {"game/crates/script/": ("third_party/quickjs-ng",)}
INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*(["<])([^">\n]+)[">]', re.M)
# (the -I folders, as the plan gives them: the host's and the game's, the renderer's)
INCLUDE_DIRS = {"host": ("host/posix", "host"), "game": ("host/posix", "host"), "gpu": ("host/posix", "gpu/vk")}
# (a file-level declaration of a function or variable of the host's: an extern, or a prototype; and a definition there)
DECLARED = re.compile(r"^[ \t]*(?:extern[ \t]+)?(?!return\b|else\b|static\b|typedef\b)(?:[A-Za-z_]\w*[ \t\*]+)+"
                      r"\**((?:hos|rx)_\w+)[ \t]*(?:\([^;{]*\)|\[[^\]]*\])?[ \t]*((?:,[ \t]*\**[ \t]*(?:hos|rx)_\w+[ \t]*)*);", re.M)
DEFINED = re.compile(r"^(?!static\b|extern\b|typedef\b)(?:[A-Za-z_]\w*[ \t\*]+)+\**((?:hos|rx)_\w+)[ \t]*"
                     r"(?:\([^;]*?\)\s*\{|(?:\[[^\]]*\])?[ \t]*(?:=[^;]*)?[;,])", re.M)
# (the title's initials, spelled o{2}t so this file does not name them: tests/test_no_game_title.py)
TITLED = re.compile(r"\b(?:hos_)?o{2}t_\w+")
# (the game module's data: the lift runtime's, defined there alone)
MODULE_DATA = ("a64_dirty", "a64_gpu_pages", "hos_site_callee")
LIFT_RUNTIME = "builder/rt/a64_rt.c"
MODULE_DATA_DEFINED = re.compile(r"^[ \t]*(?:(?:_Thread_local|thread_local|static|volatile|__thread)[ \t]+)*"
                                 r"(?:uint8_t|uint64_t|unsigned char|unsigned long long)[ \t]+(%s)\b[ \t]*(?:\[[^\]]*\])?[ \t]*[;=]"
                                 % "|".join(MODULE_DATA), re.M)


TOKEN = re.compile(r"/\*[\s\S]*?(?:\*/|$)|//[^\n]*|\"(?:\\.|[^\"\\\n])*\"|'(?:\\.|[^'\\\n])*'")


def strip(text):
    """The C or C++ text without its comments and its string and character literals (lines kept)"""
    def one(m):
        s = m.group(0)
        if s[0] in "\"'":
            return s[0] * 2
        return "\n" * s.count("\n")
    return TOKEN.sub(one, text)


def files(tree, top):
    for dirpath, _, names in os.walk(tree / top):
        for name in sorted(names):
            p = Path(dirpath, name)
            rel = p.relative_to(tree).as_posix()
            if name.endswith(SOURCES) and not rel.startswith(NOT_OURS) and "/third_party/" not in rel:
                yield rel


def comments_out(text):
    """The text without its comments (lines kept; strings left, an include's among them)"""
    return re.sub(r"/\*.*?\*/|//[^\n]*", lambda m: "\n" * m.group(0).count("\n"), text, flags=re.S)


def includes(text):
    """(quote, name) of each include outside the comments"""
    return INCLUDE.findall(comments_out(text))


def resolve(tree, rel, inc, quote='"'):
    """Where #include "inc" (or <inc>) of the file rel is found, as a path from the tree's root, or None (a system or
    generated header)"""
    here = Path(rel).parent
    dirs = tuple(Path(d) for d in INCLUDE_DIRS.get(rel.split("/")[0], ()))
    vendored = tuple(Path(d) for top, ds in VENDORED.items() if rel.startswith(top) for d in ds)
    for base in ((here,) if quote == '"' else ()) + dirs + vendored:
        cand = os.path.normpath((base / inc).as_posix()).replace(os.sep, "/")
        if (tree / cand).is_file():
            return cand
    if quote != '"':
        return None
    # (a path spelled into another top folder, there or not: where it points)
    spelled = os.path.normpath((here / inc).as_posix()).replace(os.sep, "/")
    return spelled if spelled.split("/")[0] in ("host", "game", "gpu") and spelled.split("/")[0] != rel.split("/")[0] else None


SEEN = {"files": 0, "includes": 0}


def problems(tree, read):
    """Every crossing of the line in the tree (read(rel) gives a file's text)"""
    out = []
    SEEN.update(files=0, includes=0)
    for top in ("host", "gpu"):
        for rel in files(tree, top):
            text = read(rel)
            SEEN["files"] += 1
            for quote, inc in includes(text):
                SEEN["includes"] += 1
                to = resolve(tree, rel, inc, quote)
                if to and to.startswith("game/") and to not in GAME_FOR_THE_HOST:
                    out.append('%s includes %s: the host and the renderer reach the game through game/game.h' % (rel, to))
            for name in sorted(set(TITLED.findall(strip(text)))):
                out.append("%s names %s: a generic file names the game's hooks by game/game.h's names" % (rel, name))
    # (what host/game_host.h declares, with the headers of host/ and gpu/ it includes, followed; what host/ defines)
    given, todo = "", ["host/game_host.h"]
    seen = set(todo)
    while todo:
        h = todo.pop()
        text = comments_out(read(h))
        given += text
        for quote, inc in includes(text):
            to = resolve(tree, h, inc, quote)
            if to and to.startswith(("host/", "gpu/")) and to not in seen and (tree / to).is_file():
                seen.add(to)
                todo.append(to)
    given_names = set(re.findall(r"\b(?:hos|rx)_\w+\b", given))
    host_defined = set()
    for rel in files(tree, "host"):
        if rel.endswith((".c", ".cc", ".cpp")):
            text = comments_out(read(rel))
            for m in DEFINED.finditer(text):
                host_defined.add(m.group(1))
                if m.group(0).endswith(","):   # (the others a definition of several names gives: a, *b, c[2] = ...)
                    rest = text[m.end():text.find(";", m.end())]
                    host_defined.update(re.findall(r"(?:^|,)\s*\**\s*((?:hos|rx)_\w+)", rest))
    for rel in files(tree, "game"):
        SEEN["files"] += 1
        text = read(rel)
        for m in DECLARED.finditer(comments_out(text)):
            for name in [m.group(1)] + re.findall(r"(?:hos|rx)_\w+", m.group(2)):
                if name in host_defined and name not in given_names:
                    out.append("%s declares %s, the host's, which host/game_host.h does not give: a side door" % (rel, name))
        for quote, inc in includes(text):
            SEEN["includes"] += 1
            to = resolve(tree, rel, inc, quote)
            if to is None:
                if quote == '"' and inc not in RUNTIME:
                    out.append('%s includes "%s", which is neither the game\'s nor host/game_host.h' % (rel, inc))
            elif not to.startswith("game/") and to not in HOST_FOR_THE_GAME and not (quote == "<" and to.startswith(POSIX)) and not (
                    to.startswith("third_party/") and any(rel.startswith(top) for top in VENDORED)):
                out.append("%s includes %s: the game reaches the host through host/game_host.h" % (rel, to))
    # (the game module's data: defined by the lift runtime, by nothing of host/, gpu/ or game/)
    for top in ("host", "gpu", "game"):
        for rel in files(tree, top):
            for name in MODULE_DATA_DEFINED.findall(strip(read(rel))):
                out.append("%s defines %s, the game module's: builder/rt/a64_rt.c defines it" % (rel, name))
    runtime = set(MODULE_DATA_DEFINED.findall(strip(read(LIFT_RUNTIME))))
    for name in MODULE_DATA:
        if name not in runtime:
            out.append("%s does not define %s: the game module holds it" % (LIFT_RUNTIME, name))
    return out


def main():
    def read(rel):
        return (ROOT / rel).read_text(encoding="utf-8", errors="replace")

    found = problems(ROOT, read)
    if SEEN["files"] < 100 or SEEN["includes"] < 500:
        raise SystemExit("FAIL: only %(files)d files and %(includes)d includes read: the check reads the wrong tree" % SEEN)
    if found:
        raise SystemExit("FAIL: the game's line is crossed:\n  " + "\n  ".join(found))
    print("PASS: host/ and gpu/ reach game/ through game.h, game/ the host through game_host.h, "
          "no generic file names a symbol after the game's title, and the game module's data is the lift runtime's alone "
          "(%(files)d files, %(includes)d includes)" % SEEN)

    # (the check must see a crossing: each planted alone, in memory)
    planted = (
        ("host/nn_hid.c", '#include "../game/phases.h"\n', "a game header's include"),
        ("host/nn_hid.c", "int " + "o" "ot_planted(void);\n", "a name after the title"),
        ("gpu/vk/settings/display.cpp", '#include "../../game/phases.h"\n', "a game header through the renderer's -I gpu/vk"),
        ("game/crates/script/shim/qjs_shim.c", "#include <control.h>\n", "a host header through -I host, with <...>"),
        ("game/crates/script/shim/qjs_shim.c", "void hos_restart_ask(void);\n",
         "a host symbol host/game_host.h does not give"),
        ("host/mark_bitmap.c", "uint8_t a64_gpu_pages[A64_DIRTY_PAGES / 8];\n", "the GPU page bitmap defined by the host"),
        ("host/game_call.c", "_Thread_local uint64_t hos_site_callee;\n", "the replace sites' callee defined by the host"),
    )
    given = "".join(comments_out(read(h)) for h in ("host/game_host.h", "host/hos.h", "host/romfs.h"))
    if re.search(r"\bhos_restart_ask\b", given):
        raise SystemExit("FAIL: the planted side door, hos_restart_ask, is given by host/game_host.h now: plant another")
    for at, line, what in planted:
        def read_planted(rel, at=at, line=line):
            return line + read(rel) if rel == at else read(rel)
        if not [p for p in problems(ROOT, read_planted) if p.startswith(at)]:
            raise SystemExit("FAIL: %s planted in %s is not seen" % (what, at))
    print("PASS: each crossing planted is seen: " + ", ".join(what for _, _, what in planted))
    # (and the vendored code's folder lets nothing of the host through: a host header planted in the script crate's shim)
    shim = "game/crates/script/shim/qjs_shim.c"
    def read_shim(rel):
        return '#include "hos.h"\n' + read(rel) if rel == shim else read(rel)
    if not [p for p in problems(ROOT, read_shim) if p.startswith(shim + " includes host/hos.h")]:
        raise SystemExit("FAIL: host/hos.h's include planted in %s is not seen" % shim)
    print("PASS: a host header's include planted in the script crate's shim is seen")


if __name__ == "__main__":
    main()
