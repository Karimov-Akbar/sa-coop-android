"""The APK's launcher icon from one square picture: the game's own mipmap files (res/mipmap-*/ic_launcher*.webp, the same
names and sizes) into a folder that tools/android_patch.py puts into the APK (--icon, tools/icon by default).
    python -I tools/make_icon.py <picture.png> tools/icon <a folder with Pillow and numpy>

The game's icon is adaptive (res/mipmap-anydpi/ic_launcher.xml: a colour behind, ic_launcher_foreground in front), and
Android 8 and newer show only that: a 108 dp layer whose middle 72 dp the launcher cuts to its shape (a circle, a
squircle). The picture fills those 72 dp, and the layer's edge round it carries the picture's own edge on (no seam
where a launcher shows a little more or moves the layer; mirrored, the logo's letters came out backwards there).
ic_launcher and ic_launcher_round are the old launchers' (before Android 8): the picture in a rounded square and in a
circle."""
import io
import sys
from pathlib import Path

if len(sys.argv) != 4:
    sys.exit(__doc__)
sys.path.insert(0, sys.argv[3])
import numpy as np  # noqa: E402
from PIL import Image, ImageDraw  # noqa: E402

DENSITIES = {"mdpi": 1.0, "hdpi": 1.5, "xhdpi": 2.0, "xxhdpi": 3.0, "xxxhdpi": 4.0}

src = Image.open(sys.argv[1]).convert("RGB")
if abs(src.width - src.height) > 2:
    sys.exit(f"the picture is not square: {src.width}x{src.height}")
out = Path(sys.argv[2])


def fit(size):
    return src.resize((size, size), Image.LANCZOS)


def masked(img, shape, radius=0.0):
    """img with its outside transparent: shape 'circle' or 'round' (a square with corners of that part of the side),
    drawn 4 times as large and brought down for smooth edges"""
    big = img.width * 4
    m = Image.new("L", (big, big), 0)
    d = ImageDraw.Draw(m)
    if shape == "circle":
        d.ellipse((0, 0, big - 1, big - 1), fill=255)
    else:
        d.rounded_rectangle((0, 0, big - 1, big - 1), radius=int(big * radius), fill=255)
    rgba = img.convert("RGBA")
    rgba.putalpha(m.resize(img.size, Image.LANCZOS))
    return rgba


def on_canvas(img, size):
    c = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    c.paste(img, ((size - img.width) // 2, (size - img.height) // 2), img)
    return c


def webp(img):
    b = io.BytesIO()
    img.save(b, "WEBP", quality=92, method=6)
    return b.getvalue()


written = 0
for name, k in DENSITIES.items():
    folder = out / f"mipmap-{name}"
    folder.mkdir(parents=True, exist_ok=True)
    layer = round(108 * k)
    inner = round(72 * k)
    pad = (layer - inner) // 2
    a = np.asarray(fit(inner))
    a = np.pad(a, ((pad, layer - inner - pad), (pad, layer - inner - pad), (0, 0)), mode="edge")
    (folder / "ic_launcher_foreground.webp").write_bytes(webp(Image.fromarray(a)))
    legacy = round(48 * k)
    body = round(legacy * 0.92)  # the old icons leave an edge, as the game's own does
    (folder / "ic_launcher.webp").write_bytes(webp(on_canvas(masked(fit(body), "round", 0.12), legacy)))
    (folder / "ic_launcher_round.webp").write_bytes(webp(on_canvas(masked(fit(body), "circle"), legacy)))
    written += 3
print(f"{written} icon files in {out}")
