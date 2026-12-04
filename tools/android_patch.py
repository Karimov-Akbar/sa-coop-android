#!/usr/bin/env python3
"""
Makes an APK of GTA SA 2.11.311 with AML (AndroidModLoader), which loads SA:COOP and other AML mods from
Android/data/<package>/mods (docs/ARCHITECTURE.md).

    python -I tools/android_patch.py GAME.apk OUT.apk --key KEY.json --aml libAML.so [--loader libSACOOP_loader.so]
        [--mod build/release/bin/libcoop.so] [--skinpacks "E:/GTA COOP/package/coop/skinpacks"]
        [--voices "E:/GTA COOP Tests/android/voices-mp3"] [--animpacks "E:/GTA COOP/package/coop/packs"]

What changes in the player's APK:
  * lib/arm64-v8a/libGame.so: its dependency "libVendor_mpg123.so" becomes "libSACOOP_loader.so" (19 bytes, the same
    length; nothing else of the game changes). The file must be the 2.11.311 one (SHA-256 below).
  * lib/arm64-v8a/libSACOOP_loader.so and libAML.so are added: the loader starts AML once the game has started.
  * with --mod, lib/arm64-v8a/libcoop.so too: the loader puts it into AML's folder of mods once this APK is installed
  * with --skygfx, lib/arm64-v8a/libSkyGFXMobile64.so (SkyGFX Mobile beta 0.4, made for 2.10): the loader puts it into
    AML's mods while [skygfx] enabled is not 0, and the mod fits it to this game in part (features/skygfx).
    (one file for the player to install; a newer libcoop.so put into mods/ by hand stays until another APK).
  * with --skinpacks, the PC mod's skin packs (<pack>/<name>.dff, .txd and peds.ide) as assets/coop/skinpacks/<pack>/...,
    stored uncompressed: the mod reads them in place from the installed APK (shared/platform/apk), nothing is unpacked.
  * with --voices, the skin voices made for the phone (tools/voices_mp3.py: <sex>/<scene>.mp3 and the lines' packs) as
    assets/coop/voices/..., stored uncompressed: the game opens them as its own assets (the cutscene's track).
  * with --animpacks, the PC mod's animation packs (<name>.ifp) as assets/coop/packs/<name>.ifp, stored uncompressed:
    the mod reads them in place (features/anims Packs.cpp) and loads them as the PC's coop/packs.
  * a PDALIFE copy: the call of its menu (com.android.support.Main.ServiceStart, the first instruction PDALIFE put into
    GameActivityBase.onCreate) becomes three nops, lib/arm64-v8a/libPDALIFE.so an empty library, assets/PDALIFE.* go.
    The menu's Java code called a native method of that library and the game closed at start without it. Its save (a
    ZIP of files/GTASAsf10.b in assets/res1, money without end, put into the game's folder at its first start: the
    "Resume" tile loaded it) becomes an empty ZIP: a player starts a new game (23.11).
  * the Rockstar account's window (sign in, sign up or skip) is not shown, neither at the start nor by the "Rockstar
    Games" tile of the menu: the game goes on as for a signed-in player (skip_sign_in, the switch of Rockstar.login in a
    dex; 26.11). Its gates are off by the game's own assets/rockstar/SDK.config (gatesconfig type 2, "disabled": the
    player counts as the game's owner).
  * AndroidManifest.xml: android.permission.RECORD_AUDIO for the voice chat's microphone (the game asks for none), a copy
    of one of its own uses-permission elements with the new name (add_permission); the mod asks the player at its first use.
  * the old signature goes, the APK is signed (scheme v2, tools/apk_sign.py) with the key of KEY.json, made on first use:
    a phone installs an update of the game only with the same key.
The other entries are copied byte for byte, uncompressed ones aligned to 4 bytes as zipalign does.
"""
import argparse
import hashlib
import io
import os
import struct
import sys
import zipfile
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import apk_sign  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
GAME_SHA256 = "4c6a7445e30b27afdda781302e4db9bac89c28fc1181b68b1eef16f84d6a282e"
OLD_NEEDED, NEW_NEEDED = b"libVendor_mpg123.so", b"libSACOOP_loader.so"
LIB = "lib/arm64-v8a/"
SKINPACKS = "assets/coop/skinpacks/"
VOICES = "assets/coop/voices/"
ANIMPACKS = "assets/coop/packs/"
assert len(OLD_NEEDED) == len(NEW_NEEDED)


def needed(elf: bytes):
    """DT_NEEDED names of a little-endian ELF64 file."""
    phoff, = struct.unpack_from("<Q", elf, 0x20)
    phentsize, phnum = struct.unpack_from("<HH", elf, 0x36)
    loads, dyn = [], None
    for i in range(phnum):
        p_type, _, p_offset, p_vaddr, _, p_filesz, _, _ = struct.unpack_from("<IIQQQQQQ", elf, phoff + i * phentsize)
        if p_type == 1:
            loads.append((p_vaddr, p_offset, p_filesz))
        elif p_type == 2:
            dyn = (p_offset, p_filesz)

    def off(vaddr):
        for va, fo, sz in loads:
            if va <= vaddr < va + sz:
                return fo + vaddr - va
        raise ValueError(hex(vaddr))
    entries, strtab = [], None
    for k in range(dyn[1] // 16):
        tag, val = struct.unpack_from("<qQ", elf, dyn[0] + k * 16)
        if tag == 0:
            break
        if tag == 5:
            strtab = off(val)
        entries.append((tag, val))
    return [elf[strtab + v:elf.index(b"\0", strtab + v)].decode() for t, v in entries if t == 1]


def patch_game(elf: bytes) -> bytes:
    if hashlib.sha256(elf).hexdigest() != GAME_SHA256:
        sys.exit("libGame.so is not the one of GTA SA 2.11.311: this APK is another version")
    old = b"\0" + OLD_NEEDED + b"\0"
    if elf.count(old) != 1:
        sys.exit("libGame.so: the dependency name was not found once")
    out = elf.replace(old, b"\0" + NEW_NEEDED + b"\0")
    names = needed(out)
    if NEW_NEEDED.decode() not in names or OLD_NEEDED.decode() in names:
        sys.exit(f"libGame.so: unexpected dependencies after the patch: {names}")
    return out


EMPTY_ZIP = b"PK\x05\x06" + bytes(18)  # an end of central directory alone: a ZIP with nothing in it


def save_bundle(data: bytes) -> bool:
    """PDALIFE's save: a ZIP of nothing but files/GTASAsf*.b (the game's save slots)."""
    try:
        with zipfile.ZipFile(io.BytesIO(data)) as z:
            names = [n for n in z.namelist() if not n.endswith("/")]
    except zipfile.BadZipFile:
        return False
    return bool(names) and all(n.startswith("files/GTASAsf") for n in names)


def uleb(d, o):
    r = s = 0
    while True:
        b = d[o]
        o += 1
        r |= (b & 0x7F) << s
        s += 7
        if b < 0x80:
            return r, o


def drop_pdalife_menu(dex: bytes):
    """The dex with the menu's call at the start of a method made nops, or None when the dex has no such call."""
    ss, so, ts, to, ps, po, fs, fo, ms, mo, cs, co = struct.unpack_from("<12I", dex, 0x38)

    def string(i):
        off, = struct.unpack_from("<I", dex, so + 4 * i)
        _, o = uleb(dex, off)
        return dex[o:dex.index(b"\0", o)]

    def method(i):
        c, _, n = struct.unpack_from("<HHI", dex, mo + 8 * i)
        return string(struct.unpack_from("<I", dex, to + 4 * c)[0]), string(n)
    target = [i for i in range(ms) if method(i) == (b"Lcom/android/support/Main;", b"ServiceStart")]
    if not target:
        return None
    sites = []
    for k in range(cs):
        data_off = struct.unpack_from("<8I", dex, co + 32 * k)[6]
        if not data_off:
            continue
        sf, o = uleb(dex, data_off)
        inf, o = uleb(dex, o)
        dm, o = uleb(dex, o)
        vm, o = uleb(dex, o)
        for _ in range(sf + inf):
            _, o = uleb(dex, o)
            _, o = uleb(dex, o)
        for _ in range(dm + vm):
            _, o = uleb(dex, o)
            _, o = uleb(dex, o)
            code, o = uleb(dex, o)
            # invoke-static {v}, Main.ServiceStart as the method's first instruction: 71 10 <method> <register>
            if code and dex[code + 16] == 0x71 and dex[code + 17] == 0x10 and \
                    struct.unpack_from("<H", dex, code + 18)[0] == target[0]:
                sites.append(code + 16)
    if not sites:
        return None  # the dex that holds the menu's own code
    if len(sites) > 1:
        sys.exit(f"the PDALIFE menu is called from {len(sites)} places, expected one")
    out = bytearray(dex)
    out[sites[0]:sites[0] + 6] = bytes(6)  # three nops
    return sealed(out)


def sealed(out: bytearray) -> bytes:
    out[12:32] = hashlib.sha1(out[32:]).digest()  # the dex header's signature, then its checksum
    out[8:12] = struct.pack("<I", zlib.adler32(out[12:]))
    return bytes(out)


def skip_sign_in(dex: bytes):
    """The dex with the Rockstar account's window gone, or None when the dex has no Rockstar.login. The game asks for it
    at every start (RockstarServices.rockstarShowInitial: Rockstar.login with the tag {rockstar:socialclub.gameload}) and
    by the "Rockstar Games" tile of its menu (rockstarSignIn: {rockstar:socialclub.signin}). Rockstar.login picks the
    window by the tag (a packed-switch: gameload, signin, signup) and calls the game back when it closes, or at once for a
    signed-in player (GCState.user() not null: the gameload case's if-nez). The three cases of the switch lead to that
    call: the game goes on as for a signed-in player, and no window is shown."""
    ss, so, ts, to, ps, po, fs, fo, ms, mo, cs, co = struct.unpack_from("<12I", dex, 0x38)

    def string(i):
        off, = struct.unpack_from("<I", dex, so + 4 * i)
        _, o = uleb(dex, off)
        return dex[o:dex.index(b"\0", o)]

    def method(i):
        c, _, n = struct.unpack_from("<HHI", dex, mo + 8 * i)
        return string(struct.unpack_from("<I", dex, to + 4 * c)[0]), string(n)
    found = {}
    for i in range(ms):
        m = method(i)
        if m in ((b"Lrockstarmobile/Rockstar;", b"login"), (b"Lrockstarmobile/GCState;", b"user"),
                 (b"Lrockstarmobile/Rockstar$Callback;", b"callback")):
            found.setdefault(m[1], []).append(i)
    if b"login" not in found:
        return None
    if len(found[b"login"]) != 1:
        sys.exit(f"Rockstar.login: unexpected methods {found}")
    login = found[b"login"][0]
    code = None
    for k in range(cs):
        data_off = struct.unpack_from("<8I", dex, co + 32 * k)[6]
        if not data_off:
            continue
        sf, o = uleb(dex, data_off)
        inf, o = uleb(dex, o)
        dm, o = uleb(dex, o)
        vm, o = uleb(dex, o)
        for _ in range(sf + inf):
            _, o = uleb(dex, o)
            _, o = uleb(dex, o)
        for count in (dm, vm):
            idx = 0
            for _ in range(count):
                diff, o = uleb(dex, o)
                idx += diff
                _, o = uleb(dex, o)
                off, o = uleb(dex, o)
                if idx == login:
                    code = off
    if not code:
        return None  # a dex that calls it alone
    if len(found.get(b"user", [])) != 1 or len(found.get(b"callback", [])) != 1:
        sys.exit(f"the dex of Rockstar.login: unexpected methods {found}")
    user, callback = found[b"user"][0], found[b"callback"][0]
    size, = struct.unpack_from("<I", dex, code + 12)
    insns = dex[code + 16:code + 16 + 2 * size]
    # invoke-static {}, GCState.user(); move-result-object vA; if-nez vA, +off: 71 00 <user> 00 00, 0c A, 39 A <off>
    sites = []
    for at in range(0, len(insns) - 12, 2):
        if insns[at:at + 2] == b"\x71\x00" and struct.unpack_from("<H", insns, at + 2)[0] == user and \
                insns[at + 4:at + 6] == b"\0\0" and insns[at + 6] == 0x0C and insns[at + 8] == 0x39 and \
                insns[at + 9] == insns[at + 7]:
            sites.append(at + 8)
    if len(sites) != 1:
        sys.exit(f"Rockstar.login: the start-up branch was found {len(sites)} times, expected once")
    at = sites[0]
    off, = struct.unpack_from("<h", insns, at + 2)
    target = at + 2 * off
    # where it jumps: invoke-interface {v}, Rockstar$Callback.callback() (72 10 <callback>), the signed-in player's way
    if not 0 < off < 0x80 or insns[target:target + 2] != b"\x72\x10" or \
            struct.unpack_from("<H", insns, target + 2)[0] != callback:
        sys.exit("Rockstar.login: the start-up branch does not lead to the game's callback")
    # packed-switch vA, +B (2b A B32): its payload (ident 0x0100, 3 cases from 0, targets relative to the switch, in units)
    switches = []
    for sw in range(0, len(insns) - 6, 2):
        if insns[sw] != 0x2B:
            continue
        b, = struct.unpack_from("<i", insns, sw + 2)
        p = sw + 2 * b
        if 0 <= p and p + 20 <= len(insns) and struct.unpack_from("<HHi", insns, p) == (0x0100, 3, 0):
            switches.append((sw, p))
    if len(switches) != 1:
        sys.exit(f"Rockstar.login: {len(switches)} switches of the three tags, expected one")
    sw, p = switches[0]
    out = bytearray(dex)
    struct.pack_into("<3i", out, code + 16 + p + 8, *([(target - sw) // 2] * 3))
    return sealed(out)


class RawZip:
    """Writes a signed APK in one pass: raw copies of another ZIP's entries and new ones (data of stored entries aligned
    to 4 bytes, as zipalign does), then the v2 signing block between the entries and the central directory."""

    def __init__(self, path):
        self.f = open(path, "wb")
        self.central = []
        self.digest = apk_sign.ChunkDigest()

    def _write(self, data):
        self.f.write(data)
        self.digest.update(data)

    def _header(self, name, method, crc, csize, usize, dostime, dosdate, ext_attr):
        fname = name.encode("utf-8")
        flags = 0x800 if any(ord(c) > 127 for c in name) else 0
        pos = self.f.tell()
        extra = b""
        if method == 0:
            pad = (-(pos + 30 + len(fname) + 6)) % 4
            extra = struct.pack("<HHH", 0xD935, 2 + pad, 4) + b"\0" * pad  # zipalign's alignment field
        self._write(struct.pack("<IHHHHHIIIHH", 0x04034B50, 20, flags, method, dostime, dosdate, crc, csize, usize,
                                len(fname), len(extra)) + fname + extra)
        self.central.append((fname, flags, method, dostime, dosdate, crc, csize, usize, ext_attr, pos))

    def copy(self, src_file, info: zipfile.ZipInfo):
        src_file.seek(info.header_offset)
        h = src_file.read(30)
        if h[:4] != b"PK\x03\x04":
            sys.exit(f"bad local header of {info.filename}")
        nlen, xlen = struct.unpack_from("<HH", h, 26)
        src_file.seek(info.header_offset + 30 + nlen + xlen)
        dostime = (info.date_time[3] << 11) | (info.date_time[4] << 5) | (info.date_time[5] // 2)
        dosdate = ((info.date_time[0] - 1980) << 9) | (info.date_time[1] << 5) | info.date_time[2]
        self._header(info.filename, info.compress_type, info.CRC, info.compress_size, info.file_size, dostime, dosdate,
                     info.external_attr)
        left = info.compress_size
        while left:
            chunk = src_file.read(min(left, 1 << 22))
            if not chunk:
                sys.exit(f"{info.filename} is cut short")
            self._write(chunk)
            left -= len(chunk)

    def add(self, name, data: bytes):
        c = zlib.compressobj(9, zlib.DEFLATED, -15)
        body = c.compress(data) + c.flush()
        self._header(name, 8, zlib.crc32(data), len(body), len(data), 0, (2008 - 1980) << 9 | 33, 0)
        self._write(body)

    def add_stored(self, name, data: bytes):
        self._header(name, 0, zlib.crc32(data), len(data), len(data), 0, (2008 - 1980) << 9 | 33, 0)
        self._write(data)

    def close(self, key):
        start = self.f.tell()  # where the signing block goes; the end record names it while digesting
        cd = b"".join(struct.pack("<IHHHHHHIIIHHHHHII", 0x02014B50, 20, 20, flags, method, dostime, dosdate, crc,
                                  csize, usize, len(fname), 0, 0, 0, 0, ext_attr, pos) + fname
                      for fname, flags, method, dostime, dosdate, crc, csize, usize, ext_attr, pos in self.central)

        def end(cd_offset):
            return struct.pack("<IHHHHIIH", 0x06054B50, 0, 0, len(self.central), len(self.central), len(cd), cd_offset, 0)
        self.digest.end_part()
        self.digest.update(cd)
        self.digest.end_part()
        self.digest.update(end(start))
        self.digest.end_part()
        block = apk_sign.signing_block(key, self.digest.top())
        if start + len(block) + len(cd) >= 0xFFFFFFFF or len(self.central) >= 0xFFFF:
            sys.exit("the APK is too large for a ZIP without ZIP64")
        self.f.write(block + cd + end(start + len(block)))
        self.f.close()


# ---- binary AndroidManifest.xml (AXML: a string pool, the resource map, then the XML's nodes as chunks)
RES_STRING_POOL, START_ELEMENT, END_ELEMENT = 0x0001, 0x0102, 0x0103
TYPE_STRING = 0x03


def axml_strings(d: bytes, at: int):
    """the string pool chunk at `at`: (strings, utf8, its size)"""
    t, hs, size, count, styles, flags, start, _ = struct.unpack_from("<HHIIIIII", d, at)
    assert t == RES_STRING_POOL and styles == 0, "a string pool with styles: not a manifest this knows"
    utf8 = bool(flags & 0x100)
    offs = struct.unpack_from("<%dI" % count, d, at + hs)
    out = []
    for o in offs:
        q = at + start + o
        if utf8:
            q += 2 if d[q] & 0x80 else 1  # its length in UTF-16 units
            n = d[q]
            if n & 0x80:
                n, q = ((n & 0x7F) << 8) | d[q + 1], q + 2
            else:
                q += 1
            out.append(d[q:q + n].decode("utf-8"))
        else:
            n, = struct.unpack_from("<H", d, q)
            if n & 0x8000:
                n, q = ((n & 0x7FFF) << 16) | struct.unpack_from("<H", d, q + 2)[0], q + 4
            else:
                q += 2
            out.append(d[q:q + 2 * n].decode("utf-16-le"))
    return out, utf8, size


def axml_pool(strings, utf8: bool) -> bytes:
    data = bytearray()
    offs = []
    for v in strings:
        offs.append(len(data))
        if utf8:
            b = v.encode("utf-8")
            n16 = len(v.encode("utf-16-le")) // 2
            assert n16 < 0x8000 and len(b) < 0x8000
            data += bytes([0x80 | n16 >> 8, n16 & 0xFF]) if n16 >= 0x80 else bytes([n16])
            data += bytes([0x80 | len(b) >> 8, len(b) & 0xFF]) if len(b) >= 0x80 else bytes([len(b)])
            data += b + b"\0"
        else:
            b = v.encode("utf-16-le")
            assert len(b) // 2 < 0x8000
            data += struct.pack("<H", len(b) // 2) + b + b"\0\0"
    while len(data) % 4:
        data += b"\0"
    hs = 0x1C
    start = hs + 4 * len(strings)
    head = struct.pack("<HHIIIIII", RES_STRING_POOL, hs, start + len(data), len(strings), 0, 0x100 if utf8 else 0, start, 0)
    return head + struct.pack("<%dI" % len(strings), *offs) + bytes(data)


def add_permission(d: bytes, perm: str) -> bytes:
    """the manifest with <uses-permission android:name=perm/>: a copy of one of its own with one attribute (android:name)
    after it, its value the new string at the pool's end (the indices of the old ones stay, and it is not an attribute's
    name, so the resource map stays too). As it was when it has that permission already."""
    t, hs, total = struct.unpack_from("<HHI", d, 0)
    assert t == 0x0003 and total == len(d), "not a binary AndroidManifest.xml"
    strings, utf8, pool_size = axml_strings(d, hs)
    if perm in strings:
        return d
    p = hs + pool_size
    copy = None
    while p < len(d):
        ct, _, cs = struct.unpack_from("<HHI", d, p)
        if ct == START_ELEMENT and copy is None:
            name, = struct.unpack_from("<I", d, p + 0x14)
            nattr, = struct.unpack_from("<H", d, p + 0x1C)
            if strings[name] == "uses-permission" and nattr == 1:
                vtype = d[p + 0x24 + 0x0F]
                if vtype == TYPE_STRING:
                    start = p
        if ct == END_ELEMENT and copy is None and "start" in locals():
            name, = struct.unpack_from("<I", d, p + 0x14)
            if strings[name] == "uses-permission":
                copy = (start, p + cs)  # its start element to its end element
        p += cs
    assert copy, "no uses-permission element to copy"
    index = len(strings)
    node = bytearray(d[copy[0]:copy[1]])
    struct.pack_into("<I", node, 0x24 + 0x08, index)       # the attribute's raw value
    struct.pack_into("<I", node, 0x24 + 0x10, index)       # its typed value: the string's index
    body = d[hs + pool_size:copy[1]] + bytes(node) + d[copy[1]:]
    pool = axml_pool(strings + [perm], utf8)
    out = struct.pack("<HHI", 0x0003, hs, hs + len(pool) + len(body)) + pool + body
    again, _, _ = axml_strings(out, hs)
    assert again == strings + [perm]
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("apk")
    ap.add_argument("out")
    ap.add_argument("--loader", default=str(ROOT / "build/release/bin/libSACOOP_loader.so"))
    ap.add_argument("--empty", default=str(ROOT / "build/stub/libempty.so"))
    ap.add_argument("--aml", required=True, help="libAML.so (arm64) of AndroidModLoader")
    ap.add_argument("--key", required=True, help="the signing key (JSON), made when missing: keep it")
    ap.add_argument("--mod", help="libcoop.so to put into the APK")
    ap.add_argument("--skygfx", help="libSkyGFXMobile64.so to put into the APK")
    ap.add_argument("--skinpacks", help="the PC mod's package/coop/skinpacks to store in the APK")
    ap.add_argument("--voices", help="the skin voices made by tools/voices_mp3.py to store in the APK")
    ap.add_argument("--animpacks", help="the PC mod's package/coop/packs (animation files) to store in the APK")
    ap.add_argument("--icon", default=str(ROOT / "tools/icon"),
                    help="the launcher icon in place of the game's: mipmap-*/ic_launcher*.webp made by tools/make_icon.py")
    args = ap.parse_args()

    loader = Path(args.loader).read_bytes()
    if NEW_NEEDED.decode() not in Path(args.loader).name or loader[:4] != b"\x7fELF":
        sys.exit(f"not the loader: {args.loader}")
    key = apk_sign.load_or_make_key(args.key)
    src = zipfile.ZipFile(args.apk)
    names = {i.filename for i in src.infolist()}
    if LIB + "libGame.so" not in names:
        sys.exit("no lib/arm64-v8a/libGame.so: not GTA SA 2.11.311")
    part = Path(args.out + ".part")
    out = RawZip(part)
    # the game's launcher icon files (the adaptive icon's front layer and the old launchers' two) by ours, the same names
    icons = {}
    for f in sorted(Path(args.icon).glob("mipmap-*/ic_launcher*.webp")):
        data = f.read_bytes()
        if data[:4] != b"RIFF" or data[8:12] != b"WEBP":
            sys.exit(f"not a WebP picture: {f}")
        icons["res/" + f.relative_to(args.icon).as_posix()] = data
    if len(icons) != 15 or not set(icons) <= names:
        sys.exit(f"{args.icon}: not the 15 icon files of the game (tools/make_icon.py makes them)")
    signins = 0
    with open(args.apk, "rb") as raw:
        for info in src.infolist():
            n = info.filename
            if n.startswith("META-INF/") and (n.endswith((".SF", ".RSA", ".DSA", ".EC")) or n == "META-INF/MANIFEST.MF"):
                continue  # the old signature
            if n in ("assets/PDALIFE.bin", "assets/PDALIFE.conf", LIB + NEW_NEEDED.decode(), LIB + "libAML.so",
                     LIB + "libcoop.so", LIB + "libSkyGFXMobile64.so") or n.startswith((SKINPACKS, VOICES, ANIMPACKS)):
                continue
            fixed = None
            if n.startswith("classes") and n.endswith(".dex"):
                dex = src.read(info)
                menu = drop_pdalife_menu(dex)
                signin = skip_sign_in(menu or dex)
                signins += signin is not None
                fixed = signin or menu
            if n == LIB + "libGame.so":
                out.add(n, patch_game(src.read(info)))
            elif n == "AndroidManifest.xml":
                out.add(n, add_permission(src.read(info), "android.permission.RECORD_AUDIO"))
            elif fixed:
                out.add(n, fixed)
            elif n in icons:
                out.add_stored(n, icons[n])
            elif n == LIB + "libPDALIFE.so":
                out.add(n, Path(args.empty).read_bytes())
            elif n.startswith("assets/res") and info.file_size < (1 << 20) and save_bundle(src.read(info)):
                out.add(n, EMPTY_ZIP)
                print(f"{n}: PDALIFE's save, an empty ZIP now")
            else:
                out.copy(raw, info)
    if signins != 1:
        sys.exit(f"Rockstar.login was found in {signins} dex files, expected one")
    out.add(LIB + NEW_NEEDED.decode(), loader)
    aml = Path(args.aml).read_bytes()
    if aml[:4] != b"\x7fELF" or b"AMLInterface" not in aml:
        sys.exit(f"not AML: {args.aml}")
    out.add(LIB + "libAML.so", aml)
    if args.mod:
        mod = Path(args.mod).read_bytes()
        if mod[:4] != b"\x7fELF" or b"GetModInfo" not in mod:
            sys.exit(f"not an AML mod: {args.mod}")
        out.add(LIB + "libcoop.so", mod)
    if args.skygfx:
        sky = Path(args.skygfx).read_bytes()
        if sky[:4] != b"ELF" or b"GetModInfo" not in sky:
            sys.exit(f"not an AML mod: {args.skygfx}")
        out.add(LIB + "libSkyGFXMobile64.so", sky)
    if args.skinpacks:
        base, stored = Path(args.skinpacks), 0
        for f in sorted(base.rglob("*")):
            rel = f.relative_to(base).as_posix().lower()
            if f.is_file() and rel.count("/") == 1 and rel.endswith((".dff", ".txd", "/peds.ide")):
                out.add_stored(SKINPACKS + rel, f.read_bytes())
                stored += 1
        if not stored:
            sys.exit(f"no skin packs in {args.skinpacks}")
        print(f"{stored} files of the skin packs stored")
    if args.voices:
        base, stored = Path(args.voices), 0
        for f in sorted(base.rglob("*")):
            rel = f.relative_to(base).as_posix().lower()
            if f.is_file() and rel.split("/")[0] in ("female", "male", "names", "speech") and not rel.endswith(".part.mp3"):
                out.add_stored(VOICES + rel, f.read_bytes())
                stored += 1
        if not stored:
            sys.exit(f"no voices in {args.voices}")
        print(f"{stored} files of the skin voices stored")
    if args.animpacks:
        files = [f for f in sorted(Path(args.animpacks).glob("*.ifp")) if f.is_file()]
        if not files:
            sys.exit(f"no animation packs in {args.animpacks}")
        for f in files:
            data = f.read_bytes()
            if data[:4] not in (b"ANP3", b"ANP2"):
                sys.exit(f"not an animation file of San Andreas: {f}")
            out.add_stored(ANIMPACKS + f.name.lower(), data)
        print(f"{len(files)} animation packs stored")
    out.close(key)
    os.replace(part, args.out)
    print(f"{args.out}: {Path(args.out).stat().st_size} bytes")


if __name__ == "__main__":
    main()
