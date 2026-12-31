"""The Xbox loader (xbox/loader/pe_loader.c) reads a module's PE header and section table in the headers it copied into the image
(SizeOfHeaders bytes of the file). A file whose header or table lies past them is refused, before anything is read there: that
part of the image may hold no memory. No game, no Windows: the rule is cut out of the source.

    python -I -B tests/test_loader_headers.py [--cc gcc]
"""
import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser()
p.add_argument("--cc")
cc = p.parse_args().cc or shutil.which("gcc") or shutil.which("clang")
if not cc:
    sys.exit("no C compiler")
source = (ROOT / "xbox/loader/pe_loader.c").read_text(encoding="utf-8")
at = source.index("static int headers_hold(")
rule = source[at:source.index("\n}\n", at) + 3]
body = source[source.index("static int map_image("):]
used, first_read = body.index("!headers_hold(oh->SizeOfHeaders, (uint64_t)dos.e_lfanew, sizeof nt,"), body.index("table_at")
if used > first_read:
    sys.exit("FAIL: the section table is read before the rule is asked")
test = "#include <stdint.h>\n#include <stdio.h>\n" + rule + r'''
/* an ordinary DLL: the PE header (264 bytes) at 0x80, 240 of them optional from 24 on, 10 sections of 40 */
static int ask(uint64_t headers, uint64_t at, uint64_t optional, uint64_t n) { return headers_hold(headers, at, 264, optional, 24, n, 40); }
#define CHECK(x) do { if (!(x)) { printf("FAIL: %s\n", #x); bad = 1; } } while (0)
int main(void) {
    int bad = 0;
    CHECK(ask(0x400, 0x80, 240, 10));
    CHECK(ask(0x80 + 264 + 400, 0x80, 240, 10));       /* (to the byte) */
    CHECK(!ask(0x80 + 264 + 399, 0x80, 240, 10));      /* the last section's row */
    CHECK(!ask(0x80 + 263, 0x80, 240, 0));             /* the PE header itself */
    CHECK(!ask(0x400, 0x3f00, 240, 10));               /* the header past the headers */
    CHECK(!ask(0x400, 0x80, 0xffff, 1));               /* an optional header that pushes the table out */
    CHECK(!ask(0x400, 0x80, 240, 0xffff));
    CHECK(!ask(0x400, (uint64_t)(int64_t)-264, 240, 0));   /* a negative offset: the sum wraps round */
    CHECK(!ask(0x400, (uint64_t)(int64_t)-4, 240, 0));
    if (!bad) puts("PASS: a module whose headers do not hold its section table is refused");
    return bad;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    c, exe = Path(tmp, "t.c"), Path(tmp, "t.exe")
    c.write_text(test, encoding="utf-8")
    subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True)
    sys.exit(subprocess.run([str(exe)]).returncode)
