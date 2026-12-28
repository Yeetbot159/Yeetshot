"""No plain std::min( or std::max( in the Xbox app where <windows.h>'s min and max macros are on: MSVC, which builds the app, stops
there (error C2589), and the compiler the app is checked with elsewhere does not. A test package of 4.0.44 failed on two of them in
its last step. std::max<float>(...) is let be by the macros. A header is held to it always, as any file may include it; a .cpp
unless it defines NOMINMAX. Reads the sources alone:

python -I -B tests/test_xbox_min_max.py
"""
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
bad = []
files = [f for d in ("app", "probe", "loader") for f in sorted((ROOT / "xbox" / d).glob("*")) if f.suffix in (".h", ".cpp")]
assert len(files) > 10, files
for f in files:
    text = f.read_text(encoding="utf-8")
    if f.suffix == ".cpp" and ("NOMINMAX" in text or "windows.h" not in text.lower() and "winrt/" not in text):
        continue
    for i, line in enumerate(text.splitlines(), 1):
        if re.search(r"(?<!\()\b(std::(min|max)|numeric_limits<[^>]*>::(min|max))\(", line.split("//")[0]):
            bad.append(f"{f.relative_to(ROOT)}:{i}: {line.strip()}")
if bad:
    raise SystemExit("windows.h's min and max macros break these:\n  " + "\n  ".join(bad))
print("the Xbox app's min and max are safe from windows.h's macros")
