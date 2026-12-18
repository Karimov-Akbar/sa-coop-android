"""The drive-by button's picture (the swap-gun widget in a car, features/driveby) from a PNG: 128x128, grey and alpha a
pixel, as src/android/features/driveby/DriveByIcon.h. The picture is the one of the Manual Driveby Button mod for the
mobile game (its mobile.txd import), given by the user on 06.12.2026.

    python -I tools/gen_driveby_icon.py <hud_driveby.png> <pillow's folder>
"""
import sys
from pathlib import Path

sys.path.insert(0, sys.argv[2])
from PIL import Image  # noqa: E402

SIZE = 128
im = Image.open(sys.argv[1]).convert("RGBA").resize((SIZE, SIZE), Image.LANCZOS)
px = im.load()
out = []
for y in range(SIZE):
    for x in range(SIZE):
        r, g, b, a = px[x, y]
        out += [(r * 30 + g * 59 + b * 11) // 100, a]
lines = [", ".join(str(v) for v in out[i:i + 32]) for i in range(0, len(out), 32)]
text = ("#pragma once\n// Made by tools/gen_driveby_icon.py from the Manual Driveby Button mod's hud_driveby.png: 128x128, grey and\n"
        "// alpha a pixel, rows from the top.\n#include <cstdint>\n\nnamespace coop::driveby {\n\n"
        f"constexpr int kIconSize = {SIZE};\ninline constexpr uint8_t kIcon[{len(out)}] = {{\n" + ",\n".join(lines) +
        "};\n\n}  // namespace coop::driveby\n")
dst = Path(__file__).resolve().parent.parent / "src/android/features/driveby/DriveByIcon.h"
dst.write_text(text, encoding="utf-8", newline="\n")
print(dst, len(out), "bytes")
