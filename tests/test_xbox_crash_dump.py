"""What xbox/tools/crash_dump.py prints of a console's crash dump: the error, where it was, the stack's room and the calls, from a dump
made here; and never what the memory held, a folder or a player's name. A file that is no dump, or a part of one, is said to be so.
No console or game file:

python -I -B tests/test_xbox_crash_dump.py
"""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

TOOL = Path(__file__).resolve().parents[1] / "xbox" / "tools" / "crash_dump.py"
GAME, NT = 0x7FF600000000, 0x7FFE00000000
STACK, TEB = 0x50000000, 0x60000000   # (1 MB reserved from STACK on)
SECRET = b"PLAYER-SAVE-DATA"


def made(code, info=(), at=GAME + 0x1234, rsp=STACK + 0x3000, exception=True):
    body = bytearray(32 + 12 * 4)
    streams = []

    def put(b):
        body.extend(b"\0" * (-len(body) % 8))
        where = len(body)
        body.extend(b)
        return where

    def context(rip):
        c = bytearray(0x4D0)
        struct.pack_into("<Q", c, 0x98, rsp), struct.pack_into("<Q", c, 0xF8, rip)
        return len(c), put(c)

    mods = b""
    for base, name in ((GAME, "Q:\\Users\\UserMgr0\\SecretName\\longshot_game.dll"), (NT, "C:\\Windows\\ntdll.dll")):
        text = name.encode("utf-16-le")
        mods += struct.pack("<QIIII", base, 0x100000, 0, 0x65A1B2C3, put(struct.pack("<I", len(text)) + text + b"\0\0")).ljust(108, b"\0")
    streams.append((4, put(struct.pack("<I", 2) + mods)))
    ctx, idle = context(at), context(NT + 0x99)
    threads = b"".join(struct.pack("<IIIIQQIIII", tid, 0, 0, 0, teb, 0, 0, 0, *c) for tid, teb, c in ((7, TEB, ctx), (8, 0, idle), (9, 0, idle)))
    streams.append((3, put(struct.pack("<I", 3) + threads)))
    if exception:
        e = struct.pack("<IIIIQQII", 7, 0, code, 0, 0, at, len(info), 0) + struct.pack("<15Q", *info, *[0] * (15 - len(info))) + struct.pack("<II", *ctx)
        streams.append((6, put(e)))
    stack = struct.pack("<8Q", GAME + 0x2222, 5, GAME, NT + 0x333, NT + 0x333, 0xDEAD, GAME + 0x4444, 0) + SECRET + b"\0" * (0x10000 - 80)
    teb = bytearray(0x2000)
    struct.pack_into("<Q", teb, 8, STACK + (1 << 20)), struct.pack_into("<Q", teb, 0x1478, STACK)
    # (the stack in two ranges that follow each other, as a dump of all memory has them)
    ranges = [(rsp, stack[:32]), (rsp + 32, stack[32:]), (TEB, bytes(teb))]
    memory = put(b"".join(b for _, b in ranges))
    streams.append((9, put(struct.pack("<QQ", len(ranges), memory) + b"".join(struct.pack("<QQ", a, len(b)) for a, b in ranges))))
    for i, (kind, where) in enumerate(streams):
        struct.pack_into("<III", body, 32 + 12 * i, kind, 0, where)
    struct.pack_into("<4sIII", body, 0, b"MDMP", 0xA793, len(streams), 32)
    return bytes(body)


def said(data, code=0):
    with tempfile.TemporaryDirectory() as d:
        f = Path(d) / "Longshot.exe.1.dmp"
        f.write_bytes(data)
        r = subprocess.run([sys.executable, "-I", "-B", str(TOOL), str(f)], capture_output=True, text=True)
    assert r.returncode == code and not r.stderr, (r.returncode, r.stdout, r.stderr)
    for private in ("SecretName", "UserMgr0", "Users", SECRET.decode(), "dead"):
        assert private not in r.stdout, r.stdout
    return r.stdout


out = said(made(0xC00000FD, (1, STACK + 0x2FF8)))
assert "error: 0xc00000fd, a thread's stack ran out\nat: longshot_game.dll+0x1234\n" in out, out
assert "the thread's stack: 1024 KB, 12 KB of it left" in out, out
assert "are among" not in out and "  longshot_game.dll+0x2222\n  ntdll.dll+0x333\n  longshot_game.dll+0x4444\nthreads: 3" in out, out
assert "     2  ntdll.dll+0x99" in out, out
assert "it was to write 0x18" in said(made(0xC0000005, (1, 0x18)))
assert "fail fast): abort()" in said(made(0xC0000409, (7,)))
assert "fail fast): reason 99" in said(made(0xC0000409, (99,)))
assert "at: no program file" in said(made(0xC0000005, (8, 0x10), at=0x10))
assert "error: none" in said(made(0, exception=False))
whole = made(0xC0000005, (0, 0))
assert "ends too early" in said(whole[:200], 1)
assert "not a crash dump" in said(b"PK\3\4" + b"\0" * 100, 1)
assert "too early" in said(b"MD", 1)
print("a crash dump's reason is read, and nothing of what the memory held")
