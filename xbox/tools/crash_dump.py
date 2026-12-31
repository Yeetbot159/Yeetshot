"""What a crash dump the Xbox kept says about the crash, as a few lines of text that can be posted.

The console's Dev Portal lists the dumps (Crash data: Longshot.exe.<number>.dmp, 4 to 5 GB). A dump is a copy of the game's whole
memory: NEVER post or send one. This reads it on your PC and prints only the error, where in which program file it happened, and the
calls that led there, as numbers. None of the memory's contents, no folder and no name of yours are in what it prints.

    python crash_dump.py Longshot.exe.6612.dmp

Python 3.8 or newer, nothing to install, nothing sent anywhere.
"""
import struct
import sys

CODES = {
    0xC0000005: "a read or write of memory that is not there",
    0xC0000006: "a page of a file that could not be read (its drive)",
    0xC0000017: "no memory",
    0xC000001D: "an instruction the processor does not have",
    0xC0000025: "an error it could not go on from",
    0xC0000094: "a division by zero",
    0xC00000FD: "a thread's stack ran out",
    0xC000012D: "the memory limit was reached",
    0xC0000374: "the heap is damaged",
    0xC0000409: "the program ended itself at once (fail fast)",
    0xC000027B: "an error of the app's framework (a stowed exception)",
    0xE06D7363: "a C++ exception nothing caught",
    0x80000003: "a breakpoint",
}
FAST = {2: "a stack buffer was overrun", 3: "a damaged list", 5: "a wrong argument", 7: "abort()", 10: "a call to a wrong place"}
KINDS = {0: "read", 1: "write", 8: "run"}
CALLS = 40
STACK_LOOK = 256 << 10


class Dump:
    def __init__(self, f):
        self.f = f
        magic, _, streams, table = struct.unpack("<4sIII", self.at(0, 16))
        if magic != b"MDMP":
            raise ValueError("this is not a crash dump this program knows (it begins with %s)" % magic.hex())
        self.streams = {}
        for i in range(min(streams, 256)):
            kind, size, rva = struct.unpack("<III", self.at(table + 12 * i, 12))
            if kind:
                self.streams.setdefault(kind, (size, rva))
        self.modules = self._modules()
        self.ranges = self._ranges()
        self.threads = self._threads()

    def at(self, offset, size):
        self.f.seek(offset)
        b = self.f.read(size)
        if len(b) != size:
            raise ValueError("the dump ends too early: was all of it downloaded?")
        return b

    def _modules(self):
        out = []
        if 4 in self.streams:
            rva = self.streams[4][1]
            for i in range(min(struct.unpack("<I", self.at(rva, 4))[0], 4096)):
                base, size, _, stamp, name = struct.unpack("<QIIII", self.at(rva + 4 + 108 * i, 24))
                length = struct.unpack("<I", self.at(name, 4))[0]
                text = self.at(name + 4, min(length, 4096)).decode("utf-16-le", "replace")
                out.append((base, size, stamp, text.replace("/", "\\").rsplit("\\", 1)[-1]))   # (its folder may name the player)
        return sorted(out)

    def _ranges(self):
        """Where the memory at an address is in the file"""
        out = []
        if 9 in self.streams:
            rva = self.streams[9][1]
            count, file_at = struct.unpack("<QQ", self.at(rva, 16))
            table = self.at(rva + 16, 16 * min(count, 4 << 20))
            for start, size in struct.iter_unpack("<QQ", table):
                out.append((start, size, file_at))
                file_at += size
        if 5 in self.streams:
            rva = self.streams[5][1]
            for i in range(min(struct.unpack("<I", self.at(rva, 4))[0], 1 << 20)):
                start, size, where = struct.unpack("<QII", self.at(rva + 4 + 16 * i, 16))
                out.append((start, size, where))
        return sorted(out)

    def _threads(self):
        out = {}
        if 3 in self.streams:
            rva = self.streams[3][1]
            for i in range(min(struct.unpack("<I", self.at(rva, 4))[0], 65536)):
                b = struct.unpack("<IIIIQQIIII", self.at(rva + 4 + 48 * i, 48))
                out[b[0]] = {"teb": b[4], "stack": (b[5], b[6], b[7]), "context": (b[8], b[9])}
        return out

    def memory(self, address, size):
        """What of the memory from address on is there, size bytes at most (over ranges that follow each other)"""
        from bisect import bisect_right
        got = b""
        i = bisect_right(self.ranges, (address, float("inf"), 0)) - 1
        while 0 <= i < len(self.ranges) and len(got) < size:
            start, length, where = self.ranges[i]
            skip = address + len(got) - start
            if skip < 0 or skip >= length:
                break
            got += self.at(where + skip, min(size - len(got), length - skip))
            i += 1
        return got

    def place(self, address):
        for base, size, _, name in self.modules:
            if base <= address < base + size:
                return "%s+%#x" % (name, address - base)
        return None

    def registers(self, where):
        """rsp and rip of an x64 thread's context"""
        size, rva = where
        if size < 0x100:
            return None
        b = self.at(rva, 0x100)
        return struct.unpack_from("<Q", b, 0x98)[0], struct.unpack_from("<Q", b, 0xF8)[0]


def calls(dump, thread, rsp):
    """The places in program files the stack names from rsp on: the calls that led there, and some old ones among them"""
    stack = dump.memory(rsp, STACK_LOOK)
    if not stack and thread:
        start, size, rva = thread["stack"]
        if start <= rsp < start + size:
            stack = dump.at(rva + rsp - start, min(STACK_LOOK, start + size - rsp))
    out = []
    for (word,) in struct.iter_unpack("<Q", stack[:len(stack) & ~7]):
        place = dump.place(word) if word > 0xFFFF else None   # (the start of a file is its address, no call)
        if place and not place.endswith("+0x0") and (not out or out[-1] != place):
            out.append(place)
            if len(out) == CALLS:
                break
    return out


def report(dump):
    lines = []
    thread = regs = None
    if 6 in dump.streams:
        b = dump.at(dump.streams[6][1], 168)
        tid, _, code, _, _, address, n, _ = struct.unpack_from("<IIIIQQII", b)
        info = struct.unpack_from("<15Q", b, 40)[:min(n, 15)]
        thread, regs = dump.threads.get(tid), dump.registers(struct.unpack_from("<II", b, 160))
        what = CODES.get(code, "an error this program has no words for")
        if code == 0xC0000409 and info:
            what += ": %s" % FAST.get(info[0], "reason %d" % info[0])
        lines.append("error: %#010x, %s" % (code, what))
        lines.append("at: %s" % (dump.place(address) or "no program file (%#x)" % address))
        if code in (0xC0000005, 0xC0000006) and len(info) >= 2:
            lines.append("it was to %s %#x%s" % (KINDS.get(info[0], "use"), info[1], ", status %#x" % info[2] if len(info) > 2 else ""))
    else:
        lines.append("error: none. The dump holds no error of the program's: the console closed the game for a reason of its own")
    if thread:
        teb = dump.memory(thread["teb"], 0x1480)
        if len(teb) == 0x1480 and regs:
            base, whole = struct.unpack_from("<Q", teb, 8)[0], struct.unpack_from("<Q", teb, 0x1478)[0]
            if whole <= regs[0] <= base:
                lines.append("the thread's stack: %d KB, %d KB of it left" % ((base - whole) >> 10, (regs[0] - whole) >> 10))
    if regs:
        lines.append("the calls that led there, the last first (old ones may be among them):")
        lines += ["  " + c for c in calls(dump, thread, regs[0])]
    where = {}
    for t in dump.threads.values():
        r = dump.registers(t["context"])
        if r:
            place = dump.place(r[1]) or "no program file"
            where[place] = where.get(place, 0) + 1
    lines.append("threads: %d; where they stood:" % len(dump.threads))
    lines += ["  %4d  %s" % (n, p) for p, n in sorted(where.items(), key=lambda x: (-x[1], x[0]))[:12]]
    lines.append("program files (when each was made, as a number):")
    lines += ["  %s %#x" % (name, stamp) for _, _, stamp, name in dump.modules if name.lower().startswith(("longshot", "yeetshot", "d3d12", "dxgi", "mkw", "umd", "ntdll"))]
    return "\n".join(lines)


def main(argv):
    if len(argv) != 2 or argv[1] in ("-h", "--help"):
        print(__doc__)
        return 2
    try:
        with open(argv[1], "rb") as f:
            print(report(Dump(f)))
    except (OSError, ValueError, struct.error) as e:
        print("could not be read: %s" % (e.strerror if isinstance(e, OSError) else e))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
