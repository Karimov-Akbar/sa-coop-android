#!/usr/bin/env python3
"""
The game's texture databases (assets/texdb/<db>/<db>.*), read and added to.

    python -I tools/texdb.py check GAME.apk PACK      what PACK (a folder or a zip) would change in the game's APK

A database is <db>.txt (a line for every texture: its name, width, height and the marks of the renderer) and, for each
kind of video chip (dxt, etc, pvr), <db>.<kind>.dat (the pictures), .toc (the size of .dat, then where each picture
starts, 0xFFFFFFFF for a name that only points to another) and .tmb (an 8x8 picture of each texture that has data, in
the order of the .txt). <db>.unc.tmb has the same small pictures for a chip without any of those formats; the .sz files
are not read by the game at all (2.11.311 has no such name in it). A picture is 16 bytes and its pixels with the
smaller copies: the low half of the name's hash, the GL format, width, height (0x8000: it has smaller copies), the
bytes that follow after the next word plus 4, the RLE mark (0: not packed).

The game asks for "<texture>_<txd of the model>" when the line of <texture> says hassibling=1, then for "<texture>"
(TextureDatabaseRuntime::GetTexture 0x79693C). The phone's files give the wrong one of two pictures of the same name in
a few hundred places (16.12.2026, compared with the PC's TXDs): PACK holds the right ones, as one more small database
per <db> in the same four files, and merge() puts them into the game's: a name the game has gets the new picture, a new
name is added at the end. A line `"name" "mark=hassibling"` of PACK only tells the game that the texture has others of
its name for some sets; letter case counts everywhere (the game compares hashes of the names as they are).
"""
import io
import re
import struct
import sys
import zipfile
from pathlib import Path

KINDS = ("dxt", "etc", "pvr")
NONE = 0xFFFFFFFF
HEAD = struct.Struct("<HHHHII")


def name_hash(name: str) -> int:
    h = 0
    for c in name.encode("latin1"):
        h = (h * 33 + c) & 0xFFFFFFFF
    return (h + (h >> 5)) & 0xFFFFFFFF


def lines(txt: bytes):
    """[(name, the line, has a picture)] of a .txt, and the lines before the first texture (the categories)"""
    head, out = [], []
    for line in txt.decode("latin1").splitlines():
        m = re.match(r'\s*"([^"]+)"', line)
        if m:
            out.append((m.group(1), line, '"affiliate=' not in line and '"mark=' not in line))
        elif line.strip():
            if out:
                raise ValueError("a category after the textures: " + line)
            head.append(line)
    return head, out


def picture(data: bytes, at: int) -> bytes:
    """the whole record (its head too) at `at`"""
    size = HEAD.unpack_from(data, at)[4]
    if size < 4 or at + 12 + size > len(data):
        raise ValueError(f"a broken picture at {at}")
    return data[at:at + 12 + size]


def thumbs(tmb: bytes):
    out, at = [], 0
    while at < len(tmb):
        out.append(picture(tmb, at))
        at += len(out[-1])
    return out


def offsets(toc: bytes, dat_size: int, count: int):
    v = struct.unpack(f"<{len(toc) // 4}I", toc)
    if len(v) != count + 1 or v[0] != dat_size:
        raise ValueError("the .toc does not belong to this .txt and .dat")
    return v[1:]


def merge(game, pack, db: str):
    """{file name: bytes} of the game's database `db` with the pack's textures in. `game` and `pack` give a file of
    assets/texdb/<db>/ by its name."""
    head, old = lines(game(f"{db}.txt"))
    _, new = lines(pack(f"{db}.txt"))
    where = {}
    for i, (name, _, _) in enumerate(old):
        where.setdefault(name, i)
    if len({n for n, _, _ in new}) != len(new):
        raise ValueError(f"{db}: a name twice in the pack")
    merged = list(old)
    place = []  # of every texture of the pack in the new list; None: only a mark, its picture stays
    for name, line, data in new:
        if '"mark=' in line:
            if name not in where:
                raise ValueError(f"{db}: {name} is marked, but the game has no such texture")
            _, was, has = merged[where[name]]
            merged[where[name]] = (name, was if "hassibling=1" in was else was + " hassibling=1", has)
            place.append(None)
            continue
        if not data and re.search(r'"affiliate=([^"]+)"', line).group(1) not in where.keys() | {n for n, _, d in new if d}:
            raise ValueError(f"{db}: {name} points to nowhere: {line}")
        if name in where:
            place.append(where[name])
            merged[where[name]] = (name, line, data)
        else:
            place.append(len(merged))
            merged.append((name, line, data))
    out = {f"{db}.txt": ("\n".join(head + [line for _, line, _ in merged]) + "\n").encode("latin1")}

    def small(kind):  # a .tmb: one picture for every texture that has data
        g, p = thumbs(game(f"{db}.{kind}.tmb")), thumbs(pack(f"{db}.{kind}.tmb"))
        g, p = iter(g), iter(p)
        rec = [next(g) if data else None for _, _, data in old] + [None] * (len(merged) - len(old))
        for at, (_, _, data) in zip(place, new):
            if at is not None:
                rec[at] = next(p) if data else None
        if next(g, None) or next(p, None):
            raise ValueError(f"{db}.{kind}.tmb has more pictures than textures")
        return b"".join(r for r in rec if r)

    for kind in KINDS:
        gd, pd = game(f"{db}.{kind}.dat"), pack(f"{db}.{kind}.dat")
        go = offsets(game(f"{db}.{kind}.toc"), len(gd), len(old))
        po = offsets(pack(f"{db}.{kind}.toc"), len(pd), len(new))
        rec = [(gd, o) for o in go] + [(b"", NONE)] * (len(merged) - len(old))
        for at, o, (name, _, data) in zip(place, po, new):
            if (o != NONE) != data or (data and HEAD.unpack_from(pd, o)[0] != name_hash(name) & 0xFFFF):
                raise ValueError(f"{db}.{kind}: the picture of {name} is another texture's")
            if at is not None:
                rec[at] = (pd, o)
        dat, toc = io.BytesIO(), []
        for src, o in rec:
            toc.append(NONE if o == NONE else dat.tell())
            if o != NONE:
                dat.write(picture(src, o))
        out[f"{db}.{kind}.dat"] = dat.getvalue()
        out[f"{db}.{kind}.toc"] = struct.pack(f"<{len(toc) + 1}I", dat.tell(), *toc)
        out[f"{db}.{kind}.tmb"] = small(kind)
    out[f"{db}.unc.tmb"] = small("unc")
    return out


class Pack:
    """the textures to put in: <db>/<db>.txt and the rest, in a folder or a zip"""

    def __init__(self, path):
        path = Path(path)
        if path.is_dir():
            self.files = {f.relative_to(path).as_posix().lower(): f.read_bytes() for f in path.rglob("*") if f.is_file()}
        else:
            with zipfile.ZipFile(path) as z:
                self.files = {n.lower(): z.read(n) for n in z.namelist() if not n.endswith("/")}
        self.dbs = sorted(n.split("/")[0] for n in self.files if n.count("/") == 1 and n == "{0}/{0}.txt".format(n.split("/")[0]))
        if not self.dbs:
            raise ValueError(f"no texture database in {path}")

    def reader(self, db):
        return lambda name: self.files[f"{db}/{name}"]


def replaced(apk: zipfile.ZipFile, pack: Pack):
    """{name of the APK's entry: its new bytes} for every file of the game's databases the pack changes"""
    names = {n.lower(): n for n in apk.namelist()}
    out = {}
    for db in pack.dbs:
        base = f"assets/texdb/{db}/"
        for name, data in merge(lambda n: apk.read(names[base + n]), pack.reader(db), db).items():
            out[names[base + name]] = data
    return out


if __name__ == "__main__":
    if len(sys.argv) != 4 or sys.argv[1] != "check":
        sys.exit(__doc__)
    with zipfile.ZipFile(sys.argv[2]) as game_apk:
        for entry, data in sorted(replaced(game_apk, Pack(sys.argv[3])).items()):
            before = game_apk.getinfo(entry).file_size
            print(f"{entry}: {before} -> {len(data)} ({len(data) - before:+})")
