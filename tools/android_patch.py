#!/usr/bin/env python3
"""
Makes an APK of GTA SA 2.11.311 with AML (AndroidModLoader), which loads SA:COOP and other AML mods from
Android/data/<package>/mods (docs/ARCHITECTURE.md).

    python -I tools/android_patch.py GAME.apk OUT.apk --key KEY.json --aml libAML.so [--loader libSACOOP_loader.so]
        [--mod build/release/bin/libcoop.so] [--skinpacks "E:/GTA COOP/package/coop/skinpacks"]
        [--voices "E:/GTA COOP Tests/android/voices-mp3"] [--animpacks "E:/GTA COOP/package/coop/packs"]
        [--jpatch "E:/GTA COOP Tests/android/jpatch"]

What changes in the player's APK:
  * lib/arm64-v8a/libGame.so: its dependency "libVendor_mpg123.so" becomes "libSACOOP_loader.so" (19 bytes, the same
    length; nothing else of the game changes). The file must be the 2.11.311 one (SHA-256 below).
  * lib/arm64-v8a/libSACOOP_loader.so and libAML.so are added: the loader starts AML once the game has started.
  * with --mod, lib/arm64-v8a/libcoop.so too: the loader puts it into AML's folder of mods once this APK is installed,
    and assets/coop/licenses/ the licenses of the ZeroTier core it carries
  * with --skygfx, lib/arm64-v8a/libSkyGFXMobile64.so (SkyGFX Mobile beta 0.4, made for 2.10): the loader puts it into
    AML's mods while [skygfx] enabled is not 0, and the mod fits it to this game in part (features/skygfx).
  * with --jpatch FOLDER, lib/arm64-v8a/libJPatch64.so (JPatch 1.11 by RusJJ for 2.10, its file as it is, in the APK by
    its author's leave) and its LICENSE in assets/coop/licenses: the loader puts it into AML's mods while [jpatch] enabled
    is not 0 and the player has no copy of his own, and the mod fits it to this game in part (features/aml-compat).
  * with --ports, the other authors' AML mods fitted to this game (third_party/mods, tools/build.py: libSAUtils64.so,
    libGPS64.so, libMoreSettings64.so) in lib/arm64-v8a and their licences in assets/coop/licenses: the loader puts
    one into AML's mods only in place of the player's own copy of that mod made for 2.10 (theirs becomes *.2.10.bak).
    (one file for the player to install; a newer libcoop.so put into mods/ by hand stays until another APK).
  * with --skinpacks, the PC mod's skin packs (<pack>/<name>.dff, .txd and peds.ide) as assets/coop/skinpacks/<pack>/...,
    stored uncompressed: the mod reads them in place from the installed APK (shared/platform/apk), nothing is unpacked.
  * with --voices, the skin voices made for the phone (tools/voices_mp3.py: <sex>/<scene>.mp3 and the lines' packs) as
    assets/coop/voices/..., stored uncompressed: the game opens them as its own assets (the cutscene's track).
  * with --animpacks, the PC mod's animation packs (<name>.ifp) as assets/coop/packs/<name>.ifp, stored uncompressed:
    the mod reads them in place (features/anims Packs.cpp) and loads them as the PC's coop/packs.
  * with --textures, the game's texture databases (assets/texdb/<db>/<db>.*) with the pictures of that pack in place of
    the wrong ones the phone's files have (tools/texdb.py), stored as the game's own are.
  * a PDALIFE copy: the call of its menu (com.android.support.Main.ServiceStart, the first instruction PDALIFE put into
    GameActivityBase.onCreate) becomes three nops, lib/arm64-v8a/libPDALIFE.so an empty library, assets/PDALIFE.* go.
    The menu's Java code called a native method of that library and the game closed at start without it. Its save (a
    ZIP of files/GTASAsf10.b in assets/res1, money without end, put into the game's folder at its first start: the
    "Resume" tile loaded it) becomes an empty ZIP: a player starts a new game (23.11).
  * the Rockstar account's window (sign in, sign up or skip) is not shown, neither at the start nor by the "Rockstar
    Games" tile of the menu: the game goes on as for a signed-in player (skip_sign_in, the switch of Rockstar.login in a
    dex; 26.11). Its gates are off by the game's own assets/rockstar/SDK.config (gatesconfig type 2, "disabled": the
    player counts as the game's owner).
  * the game's Java loop (GameThread$ExecutorThread.guardedRun) asks GameNative.implIsInitialized() on every round
    before its view's focus, not after it (idle_wait): without the focus it went round at full speed, and the mod sleeps
    a frame in that native method when no frame was drawn (app/patches IdleWait.cpp; 07.12).
  * AndroidManifest.xml: android.permission.RECORD_AUDIO for the voice chat's microphone (the game asks for none), a copy
    of one of its own uses-permission elements with the new name (add_permission); the mod asks the player at its first use.
    With --launcher MANAGE_EXTERNAL_STORAGE too, for the open folder of mods (OpenFolder.java; off till the player allows it).
  * with --slim FOLDER (12.12): no game data (assets/audio, texdb, anim) and no mod packs in the APK, they go to
    FOLDER as archives with data.list (Bundles), for the launcher to download;
  * with --launcher (tools/build_launcher.py's build/launcher, 12.12), SA:COOP's launcher: its dex as the next
    classesN.dex, its files under assets/sacoop/launcher stored, and LauncherActivity the app's icon (add_launcher: the
    game's MAIN/LAUNCHER filter becomes MAIN/DEFAULT, the launcher starts the game by its name).
  * the old signature goes, the APK is signed (scheme v2, tools/apk_sign.py) with the key of KEY.json, made on first use:
    a phone installs an update of the game only with the same key.
The other entries are copied byte for byte, uncompressed ones aligned to 4 bytes as zipalign does.
"""
import argparse
import re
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
import texdb  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
GAME_SHA256 = "4c6a7445e30b27afdda781302e4db9bac89c28fc1181b68b1eef16f84d6a282e"
OLD_NEEDED, NEW_NEEDED = b"libVendor_mpg123.so", b"libSACOOP_loader.so"
LIB = "lib/arm64-v8a/"
SKINPACKS = "assets/coop/skinpacks/"
VOICES = "assets/coop/voices/"
ANIMPACKS = "assets/coop/packs/"
LICENSES = "assets/coop/licenses/"
# the ported mods: file, licence, author and the licence's name (the loader knows the same files)
PORTS = {"libSAUtils64.so": ("third_party/mods/sautils/LICENSE", "SAUtils 1.6 by RusJJ", "MIT"),
         "libGPS64.so": ("third_party/mods/gps/LICENSE", "GTA:SA GPS 1.4.2 by DK22Pac, JuniorDjjr, juicermv and RusJJ",
                         "zlib; this is an altered version"),
         "libMoreSettings64.so": ("third_party/mods/moresettings/LICENSE", "MoreSettings 1.6 by RusJJ", "MIT")}
from jpatch import JPATCH, JPATCH_SHA256  # noqa: E402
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


def idle_wait(dex: bytes):
    """The dex with the game's loop asking GameNative.implIsInitialized() on every round, or None when the dex has no
    GameThread$ExecutorThread.guardedRun. Its round: the queued events, then, if its view is there and has the focus and
    the game is initialised, a frame (implOnDrawFrame). Without the focus nothing waits and it goes round again at once,
    a core at full speed while the app is in the background: Android closed the game for it (07.12). The same 15 code
    units now ask the native method first (the mod sleeps in it when no frame was drawn since its last round), then the
    view and its focus, with both answers anded: the frame is drawn in the same cases as before."""
    ss, so, ts, to, ps, po, fs, fo, ms, mo, cs, co = struct.unpack_from("<12I", dex, 0x38)

    def string(i):
        off, = struct.unpack_from("<I", dex, so + 4 * i)
        _, o = uleb(dex, off)
        return dex[o:dex.index(b"\0", o)]

    def method(i):
        c, _, n = struct.unpack_from("<HHI", dex, mo + 8 * i)
        return string(struct.unpack_from("<I", dex, to + 4 * c)[0]), string(n)
    wanted = {(b"Lcom/rockstargames/oswrapper/GameThread$ExecutorThread;", b"guardedRun"): "run",
              (b"Lcom/rockstargames/oswrapper/GameNative;", b"implIsInitialized"): "init",
              (b"Lcom/rockstargames/oswrapper/GameNative;", b"implOnDrawFrame"): "draw",
              (b"Lcom/rockstargames/oswrapper/GameView;", b"getHasFocus"): "focus"}
    found = {}
    for i in range(ms):
        k = wanted.get(method(i))
        if k:
            found.setdefault(k, []).append(i)
    if "run" not in found:
        return None
    if any(len(found.get(k, [])) != 1 for k in ("run", "init", "draw", "focus")):
        sys.exit(f"GameThread: unexpected methods {found}")
    run, init, draw, focus = (found[k][0] for k in ("run", "init", "draw", "focus"))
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
                if idx == run:
                    code = off
    if not code:
        sys.exit("GameThread.guardedRun: no code")
    size, = struct.unpack_from("<I", dex, code + 12)
    insns = dex[code + 16:code + 16 + 2 * size]
    h = lambda i: struct.pack("<H", i)
    # if-eqz v0 (the view), +0x12; invoke-virtual {v0}, getHasFocus; move-result v0; const/4 v2, 1; if-ne v0, v2, +0x0b;
    # invoke-static {}, implIsInitialized; move-result v0; if-eqz v0, +5; invoke-static {v4}, implOnDrawFrame
    old = (b"\x38\x00\x12\x00" + b"\x6e\x10" + h(focus) + b"\x00\x00" + b"\x0a\x00" + b"\x12\x12" + b"\x33\x20\x0b\x00" +
           b"\x71\x00" + h(init) + b"\x00\x00" + b"\x0a\x00" + b"\x38\x00\x05\x00" + b"\x71\x10" + h(draw) + b"\x04\x00")
    # invoke-static {}, implIsInitialized; move-result v2; if-eqz v0, +0x0e; invoke-virtual {v0}, getHasFocus;
    # move-result v0; and-int/2addr v0, v2; if-eqz v0, +7; nop; nop: the same targets (the round's end, the frame)
    new = (b"\x71\x00" + h(init) + b"\x00\x00" + b"\x0a\x02" + b"\x38\x00\x0e\x00" + b"\x6e\x10" + h(focus) + b"\x00\x00" +
           b"\x0a\x00" + b"\xb5\x20" + b"\x38\x00\x07\x00" + b"\x00\x00\x00\x00")
    assert len(new) == 30 and old[:30] != new
    sites = [at for at in range(0, len(insns) - len(old) + 1, 2) if insns[at:at + len(old)] == old]
    if len(sites) != 1:
        sys.exit(f"GameThread.guardedRun: its frame's test was found {len(sites)} times, expected once")
    out = bytearray(dex)
    out[code + 16 + sites[0]:code + 16 + sites[0] + 30] = new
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


RES_XML_RESOURCE_MAP, NONE = 0x0180, 0xFFFFFFFF
ANDROID_PROCESS = ("process", 0x01010011)


def knows_attribute(d: bytes, name: str, res_id: int) -> bytes:
    """the manifest that can name one attribute of the system more: an attribute's name is found by the resource map, whose
    ids belong to the pool's first strings, so the new name goes right after them and every later string moves by one"""
    _, hs, _ = struct.unpack_from("<HHI", d, 0)
    strings, utf8, pool_size = axml_strings(d, hs)
    p = hs + pool_size
    t, map_hs, map_size = struct.unpack_from("<HHI", d, p)
    assert t == RES_XML_RESOURCE_MAP, "no resource map after the manifest's strings"
    ids = list(struct.unpack_from("<%dI" % ((map_size - map_hs) // 4), d, p + map_hs))
    if res_id in ids:
        return d
    at = len(ids)
    pool = axml_pool(strings[:at] + [name] + strings[at:], utf8)
    body = bytearray(struct.pack("<HHI", RES_XML_RESOURCE_MAP, map_hs, map_size + 4)) + struct.pack("<%dI" % (at + 1), *ids, res_id)
    p += map_size
    while p < len(d):
        t, _, cs = struct.unpack_from("<HHI", d, p)
        node = bytearray(d[p:p + cs])
        places = [0x0C, 0x10, 0x14]  # the comment, then prefix and uri of a namespace or uri and name of an element
        assert t in (0x0100, 0x0101, START_ELEMENT, END_ELEMENT), f"a chunk {t:#x} in the manifest"
        if t == START_ELEMENT:
            first, size, count = struct.unpack_from("<HHH", node, 0x18)
            assert size == 20
            for i in range(count):
                a = 0x10 + first + 20 * i
                places += [a, a + 4, a + 8] + ([a + 0x10] if node[a + 0x0F] == TYPE_STRING else [])
        for q in places:
            v, = struct.unpack_from("<I", node, q)
            if v != NONE and v >= at:
                struct.pack_into("<I", node, q, v + 1)
        body += node
        p += cs
    return struct.pack("<HHI", 0x0003, hs, hs + len(pool) + len(body)) + pool + bytes(body)


GAME_ACTIVITY = "com.rockstargames.gtasa.GameActivity"
LAUNCHER_ACTIVITY = "com.sacoop.launcher.LauncherActivity"
LAUNCHER_PROCESS = ":launcher"
LAUNCHER_ASSETS = "assets/sacoop/launcher/"


def add_launcher(d: bytes) -> bytes:
    """the manifest with SA:COOP's launcher as the app's icon (the user's choice of 12.12): a copy of the game's activity
    element named LauncherActivity, with a copy of the game's MAIN/LAUNCHER intent filter, and the game's own filter
    made MAIN/DEFAULT (the launcher starts it by its name; its TV filter stays). New strings go at the pool's end, so the
    old indices and the resource map stay, as in add_permission. It runs in a process of its own (android:process): the
    game's quit leaves its process alive with the game and the mod in it, and a game started there would go on where it
    was, without the launcher's choice and with the mod's old file (12.12)."""
    t, hs, total = struct.unpack_from("<HHI", d, 0)
    assert t == 0x0003 and total == len(d), "not a binary AndroidManifest.xml"
    if LAUNCHER_ACTIVITY in axml_strings(d, hs)[0]:
        return d
    d = knows_attribute(d, *ANDROID_PROCESS)
    strings, utf8, pool_size = axml_strings(d, hs)
    ids_at = hs + pool_size + struct.unpack_from("<H", d, hs + pool_size + 2)[0]

    def res_id(index):  # the system's id of an attribute's name, past every real one when it has none
        size = struct.unpack_from("<I", d, hs + pool_size + 4)[0]
        return struct.unpack_from("<I", d, ids_at + 4 * index)[0] if ids_at + 4 * index < hs + pool_size + size else NONE
    chunks, p = [], hs + pool_size
    while p < len(d):
        ct, _, cs = struct.unpack_from("<HHI", d, p)
        chunks.append((ct, p, cs))
        p += cs

    def name(q):
        return strings[struct.unpack_from("<I", d, q + 0x14)[0]]

    def attr(q, aname):  # the attribute of that name of the element at q: its offset, or None
        count, = struct.unpack_from("<H", d, q + 0x1C)
        for i in range(count):
            a = q + 0x24 + 20 * i
            n, = struct.unpack_from("<I", d, a + 4)
            if n < len(strings) and strings[n] == aname:
                return a
        return None

    def value(a):
        return strings[struct.unpack_from("<I", d, a + 0x10)[0]] if a is not None and d[a + 0x0F] == TYPE_STRING else None

    def subtree(i):  # the index of the end chunk of the element whose start chunk is i
        depth = 0
        for j in range(i, len(chunks)):
            if chunks[j][0] == START_ELEMENT:
                depth += 1
            elif chunks[j][0] == END_ELEMENT:
                depth -= 1
                if depth == 0:
                    return j
        raise AssertionError("an element without its end")

    act = next(i for i, (ct, q, _) in enumerate(chunks)
               if ct == START_ELEMENT and name(q) == "activity" and value(attr(q, "name")) == GAME_ACTIVITY)
    act_end = subtree(act)
    filt = None
    i = act + 1
    while i < act_end and filt is None:
        ct, q, _ = chunks[i]
        if ct == START_ELEMENT and name(q) == "intent-filter":
            end = subtree(i)
            cats = [j for j in range(i, end) if chunks[j][0] == START_ELEMENT and name(chunks[j][1]) == "category"
                    and value(attr(chunks[j][1], "name")) == "android.intent.category.LAUNCHER"]
            if cats:
                filt = (i, end, cats[0])
            i = end + 1
        else:
            i += 1
    assert filt, "the game's activity has no LAUNCHER filter"

    extra = [LAUNCHER_ACTIVITY, LAUNCHER_PROCESS]
    if "android.intent.category.DEFAULT" not in strings:
        extra.append("android.intent.category.DEFAULT")
    new = strings + extra
    cls, default = new.index(LAUNCHER_ACTIVITY), new.index("android.intent.category.DEFAULT")

    def piece(i):
        _, q, cs = chunks[i]
        return bytearray(d[q:q + cs])

    def set_string(node: bytearray, base: int, a: int, index: int):  # a: the attribute's offset in d, base: the node's
        struct.pack_into("<I", node, a - base + 0x08, index)  # its raw value
        struct.pack_into("<I", node, a - base + 0x10, index)  # its typed value

    start = piece(act)
    set_string(start, chunks[act][1], attr(chunks[act][1], "name"), cls)
    # no singleTask for the launcher: with it the app's icon would open a new launcher over the running game; a standard
    # one finished after starting the game leaves the task to the game, and the icon brings that task back
    mode = attr(chunks[act][1], "launchMode")
    if mode is not None:
        k = (mode - chunks[act][1] - 0x24) // 20
        del start[mode - chunks[act][1]:mode - chunks[act][1] + 20]
        count, = struct.unpack_from("<H", start, 0x1C)
        struct.pack_into("<H", start, 0x1C, count - 1)
        struct.pack_into("<I", start, 4, len(start))
        for off in (0x1E, 0x20, 0x22):  # the id, class and style attributes' places, 1-based
            v, = struct.unpack_from("<H", start, off)
            if v > k + 1:
                struct.pack_into("<H", start, off, v - 1)
    # android:process among the others by its id: the system looks them up in that order
    count, = struct.unpack_from("<H", start, 0x1C)
    names = [struct.unpack_from("<I", start, 0x24 + 20 * i + 4)[0] for i in range(count)]
    k = next((i for i in range(count) if res_id(names[i]) > ANDROID_PROCESS[1]), count)
    ns, = struct.unpack_from("<I", start, 0x24)  # android's namespace, as its first attribute has it
    value = new.index(LAUNCHER_PROCESS)
    start[0x24 + 20 * k:0x24 + 20 * k] = struct.pack("<IIIHBBI", ns, strings.index(ANDROID_PROCESS[0]), value, 8, 0, TYPE_STRING, value)
    struct.pack_into("<H", start, 0x1C, count + 1)
    struct.pack_into("<I", start, 4, len(start))
    for off in (0x1E, 0x20, 0x22):
        v, = struct.unpack_from("<H", start, off)
        if v > k:
            struct.pack_into("<H", start, off, v + 1)
    launcher = bytes(start) + b"".join(bytes(piece(j)) for j in range(filt[0], filt[1] + 1)) + bytes(piece(act_end))
    body = bytearray()
    for i in range(len(chunks)):
        node = piece(i)
        if i == filt[2]:
            set_string(node, chunks[i][1], attr(chunks[i][1], "name"), default)
        body += node
        if i == act_end:
            body += launcher
    pool = axml_pool(new, utf8)
    out = struct.pack("<HHI", 0x0003, hs, hs + len(pool) + len(body)) + pool + bytes(body)
    again, _, _ = axml_strings(out, hs)
    assert again == new
    return out


TYPE_INT_HEX, TYPE_INT_BOOLEAN = 0x11, 0x12
ANDROID_NAME, ANDROID_EXPORTED, ANDROID_SCHEME, ANDROID_FGS_TYPE = 0x01010003, 0x01010010, 0x01010027, 0x01010599
NET_SERVICE = "com.sacoop.launcher.NetService"
JOIN_SCHEME = "sacoop"


def add_elements(d: bytes, parent_test, place, build) -> bytes:
    """the manifest with new elements in the element parent_test picks (its start chunk's name and attributes), at its
    start (place "first") or before its end ("last"). build(intern, attribute, element) gives their chunks: intern(text)
    a string's index (new ones at the pool's end, as add_permission), attribute(res_id, type, data, raw) one attribute
    of android's (its name by the resource map, so knows_attribute must have made it known), element(name, attrs,
    children) a start chunk, its children and its end"""
    t, hs, total = struct.unpack_from("<HHI", d, 0)
    assert t == 0x0003 and total == len(d), "not a binary AndroidManifest.xml"
    strings, utf8, pool_size = axml_strings(d, hs)
    p = hs + pool_size
    _, map_hs, map_size = struct.unpack_from("<HHI", d, p)
    ids = list(struct.unpack_from("<%dI" % ((map_size - map_hs) // 4), d, p + map_hs))
    new = list(strings)
    ns = None
    chunks, q = [], p + map_size
    while q < len(d):
        ct, _, cs = struct.unpack_from("<HHI", d, q)
        chunks.append((ct, q, cs))
        if ct == START_ELEMENT and ns is None and struct.unpack_from("<H", d, q + 0x1C)[0]:
            ns, = struct.unpack_from("<I", d, q + 0x24)  # android's namespace, as an attribute has it
        q += cs

    def intern(text):
        if text not in new:
            new.append(text)
        return new.index(text)

    def attribute(res_id, typ, data, raw=NONE):
        assert res_id in ids, f"the manifest cannot name the attribute {res_id:#x}"
        return (res_id, struct.pack("<IIIHBBI", ns, ids.index(res_id), raw, 8, 0, typ, data))

    def element(name, attrs, children=b""):
        attrs = sorted(attrs)  # the system looks them up by their ids' order
        body = b"".join(a for _, a in attrs)
        start = struct.pack("<HHIIIIIHHHHHH", START_ELEMENT, 0x10, 0x24 + len(body), 1, NONE, NONE, intern(name), 0x14, 0x14,
                            len(attrs), 0, 0, 0) + body
        return start + children + struct.pack("<HHIIIII", END_ELEMENT, 0x10, 0x18, 1, NONE, NONE, intern(name))

    def name(q):
        return strings[struct.unpack_from("<I", d, q + 0x14)[0]]

    target = next(i for i, (ct, q, _) in enumerate(chunks) if ct == START_ELEMENT and parent_test(name(q), q, strings))
    depth, end = 0, None
    for j in range(target, len(chunks)):
        depth += chunks[j][0] == START_ELEMENT
        depth -= chunks[j][0] == END_ELEMENT
        if depth == 0:
            end = j
            break
    added = build(intern, attribute, element)
    at = chunks[target][1] + chunks[target][2] if place == "first" else chunks[end][1]
    body = d[p:at] + added + d[at:]
    pool = axml_pool(new, utf8)
    out = struct.pack("<HHI", 0x0003, hs, hs + len(pool) + len(body)) + pool + body
    again, _, _ = axml_strings(out, hs)
    assert again == new
    return out


def element_named(tag, value):
    """parent_test of add_elements: the element tag whose android:name is value"""
    def test(name, q, strings):
        if name != tag:
            return False
        count, = struct.unpack_from("<H", PATCHED[0], q + 0x1C)
        for i in range(count):
            a = q + 0x24 + 20 * i
            n, v = struct.unpack_from("<I", PATCHED[0], a + 4)[0], struct.unpack_from("<I", PATCHED[0], a + 0x10)[0]
            if strings[n] == "name" and PATCHED[0][a + 0x0F] == TYPE_STRING and strings[v] == value:
                return True
        return False
    return test


PATCHED = [b""]  # the manifest element_named looks into


def add_net_service(d: bytes) -> bytes:
    """SA:COOP's foreground service (src/android-launcher NetService, the user's choice of 14.12 «Держать связь»): the
    game's process stays going while it plays online and is out of sight (Android freezes a cached app's threads, and the
    session timed out). In the game's own process (no android:process), started by the mod; its type dataSync with its
    permissions (the game's targetSdk 36 wants both), and the notifications' one (Android 13 shows it only with that)."""
    for perm in ("android.permission.FOREGROUND_SERVICE", "android.permission.FOREGROUND_SERVICE_DATA_SYNC",
                 "android.permission.POST_NOTIFICATIONS"):
        d = add_permission(d, perm)
    _, hs, _ = struct.unpack_from("<HHI", d, 0)
    if NET_SERVICE in axml_strings(d, hs)[0]:
        return d
    d = knows_attribute(d, "foregroundServiceType", ANDROID_FGS_TYPE)
    d = knows_attribute(d, "exported", ANDROID_EXPORTED)
    PATCHED[0] = d
    return add_elements(d, lambda name, q, strings: name == "application", "last", lambda intern, attribute, element: element(
        "service", [attribute(ANDROID_NAME, TYPE_STRING, intern(NET_SERVICE), intern(NET_SERVICE)),
                    attribute(ANDROID_EXPORTED, TYPE_INT_BOOLEAN, 0),
                    attribute(ANDROID_FGS_TYPE, TYPE_INT_HEX, 1)]))  # FOREGROUND_SERVICE_TYPE_DATA_SYNC


def add_join_link(d: bytes) -> bytes:
    """the launcher opens sacoop://join?c=<code>&p=<password> (the invite link's page on the mod's site gives it on
    Android, the user's choice of 14.12 «На сайте мода»): a VIEW filter of BROWSABLE links of that scheme"""
    _, hs, _ = struct.unpack_from("<HHI", d, 0)
    if JOIN_SCHEME in axml_strings(d, hs)[0]:
        return d
    d = knows_attribute(d, "scheme", ANDROID_SCHEME)
    PATCHED[0] = d

    def build(intern, attribute, element):
        named = lambda tag, value: element(tag, [attribute(ANDROID_NAME, TYPE_STRING, intern(value), intern(value))])
        return element("intent-filter", [], named("action", "android.intent.action.VIEW")
                       + named("category", "android.intent.category.DEFAULT")
                       + named("category", "android.intent.category.BROWSABLE")
                       + element("data", [attribute(ANDROID_SCHEME, TYPE_STRING, intern(JOIN_SCHEME), intern(JOIN_SCHEME))]))
    return add_elements(d, element_named("activity", LAUNCHER_ACTIVITY), "last", build)


SLIM = {"assets/audio/": "audio", "assets/texdb/": "texdb", "assets/anim/": "anim"}  # the game's big data, by group
DATA_URL = "https://github.com/Karimov-Akbar/sa-coop-android/releases/download/data/"  # a release of its own: every
# version's data.list may name its archives, an unchanged one is never uploaded or downloaded twice


class Bundles:
    """--slim: the data the small APK does not hold, as archives the launcher downloads (src/android-launcher,
    Bundles.java). All stored with one date, in the order of their names: the same files make the same archive, its name
    carries a hash of them, and a phone that has them does not download them again. The files go in lower case: the app's
    own storage tells case apart, and the loader asks in lower case (src/android-loader)."""
    MAX = 400 << 20  # an archive this big at most, so a broken download costs no more than that

    def __init__(self, folder):
        self.folder, self.cur, self.done, self.count = Path(folder), None, [], {}
        self.folder.mkdir(parents=True, exist_ok=True)

    def add(self, group, name, data: bytes):
        path = "game/" + "".join(chr(ord(c) + 32) if "A" <= c <= "Z" else c for c in name)
        if self.cur and (self.cur["group"] != group or self.cur["bytes"] + len(data) > self.MAX):
            self.close()
        if not self.cur:
            tmp = self.folder / "building.part"
            self.cur = {"group": group, "bytes": 0, "files": [], "tmp": tmp, "hash": hashlib.sha256(),
                        "zip": zipfile.ZipFile(tmp, "w", zipfile.ZIP_STORED)}
        zi = zipfile.ZipInfo(path, (1980, 1, 1, 0, 0, 0))
        zi.compress_type, zi.external_attr, zi.create_system = zipfile.ZIP_STORED, 0o644 << 16, 0
        self.cur["zip"].writestr(zi, data)
        self.cur["files"].append((path, len(data)))
        self.cur["hash"].update(f"{path}\0{len(data)}\0{hashlib.sha256(data).hexdigest()}\n".encode("utf-8"))
        self.cur["bytes"] += len(data)

    def close(self):
        cur, self.cur = self.cur, None
        if not cur:
            return
        cur["zip"].close()
        n = self.count[cur["group"]] = self.count.get(cur["group"], 0) + 1
        name = f"{cur['group']}-{n}-{cur['hash'].hexdigest()[:12]}"
        final = self.folder / (name + ".zip")
        if final.exists():
            cur["tmp"].unlink()
        else:
            cur["tmp"].rename(final)
        h = hashlib.sha256()
        with open(final, "rb") as f:
            while block := f.read(1 << 20):
                h.update(block)
        self.done.append((name, final.stat().st_size, h.hexdigest(), cur["files"]))
        print(f"bundle {name}: {final.stat().st_size >> 20} MB, {len(cur['files'])} files")

    def write(self, game: str):
        self.close()
        lines = [f"game {game}"]
        for name, size, sha, files in self.done:
            lines.append(f"bundle {name} {size} {sha} {DATA_URL}{name}.zip")
            lines += [f"file {n} {path}" for path, n in files]
        (self.folder / "data.list").write_bytes(("\n".join(lines) + "\n").encode("utf-8"))
        listed = {name + ".zip" for name, *_ in self.done}
        old = [f.name for f in self.folder.glob("*.zip") if f.name not in listed]
        total = sum(b[1] for b in self.done)
        print(f"data.list: {len(self.done)} bundles, {total / 2**20:.0f} MB" + (f"; not in it: {', '.join(old)}" if old else ""))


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
    ap.add_argument("--jpatch", help="the folder with libJPatch64.so 1.11 and its LICENSE to put into the APK")
    ap.add_argument("--ports", help="the folder of the AML mods fitted to 2.11.311 (tools/build.py's build/release/bin)")
    ap.add_argument("--skinpacks", help="the PC mod's package/coop/skinpacks to store in the APK")
    ap.add_argument("--voices", help="the skin voices made by tools/voices_mp3.py to store in the APK")
    ap.add_argument("--animpacks", help="the PC mod's package/coop/packs (animation files) to store in the APK")
    ap.add_argument("--textures", help="the textures to put into the game's databases (tools/texdb.py): a folder or a zip")
    ap.add_argument("--launcher", help="tools/build_launcher.py's build/launcher: SA:COOP's launcher as the app's icon")
    ap.add_argument("--slim", help="a folder for the data archives: the APK without the game's big data and the mod's "
                                   "packs, the launcher downloads them by data.list (needs --launcher)")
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
    textures = texdb.replaced(src, texdb.Pack(args.textures)) if args.textures else {}  # {the game's file: its new bytes}
    if textures:
        print(f"{len(textures)} files of the texture databases changed by {args.textures}")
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
    if args.slim and not args.launcher:
        sys.exit("--slim needs --launcher: nothing else downloads the data")
    slim = Bundles(args.slim) if args.slim else None

    def keep(group, name, data):  # the mod's packs: in the APK stored, or in the archives of the small one
        if slim:
            slim.add(group, name, data)
        else:
            out.add_stored(name, data)

    signins = 0
    idles = 0
    with open(args.apk, "rb") as raw:
        for info in src.infolist():
            n = info.filename
            if n.startswith("META-INF/") and (n.endswith((".SF", ".RSA", ".DSA", ".EC")) or n == "META-INF/MANIFEST.MF"):
                continue  # the old signature
            if n in ("assets/PDALIFE.bin", "assets/PDALIFE.conf", LIB + NEW_NEEDED.decode(), LIB + "libAML.so",
                     LIB + "libcoop.so", LIB + "libSkyGFXMobile64.so", LIB + JPATCH) or n.startswith((SKINPACKS, VOICES, ANIMPACKS, LAUNCHER_ASSETS)) \
                    or n in {LIB + name for name in PORTS}:
                continue
            if slim and any(n.startswith(p) for p in SLIM):
                continue  # into the archives after this pass, in the order of their names
            fixed = None
            if n.startswith("classes") and n.endswith(".dex"):
                dex = src.read(info)
                menu = drop_pdalife_menu(dex)
                signin = skip_sign_in(menu or dex)
                signins += signin is not None
                idle = idle_wait(signin or menu or dex)
                idles += idle is not None
                fixed = idle or signin or menu
            if n == LIB + "libGame.so":
                out.add(n, patch_game(src.read(info)))
            elif n == "AndroidManifest.xml":
                manifest = add_permission(src.read(info), "android.permission.RECORD_AUDIO")
                if args.launcher:
                    # the open folder of mods (OpenFolder.java): a right the player gives in the phone's settings or not
                    manifest = add_permission(manifest, "android.permission.MANAGE_EXTERNAL_STORAGE")
                    # the launcher's own update (ApkUpdate.java): the system asks the player itself
                    manifest = add_permission(manifest, "android.permission.REQUEST_INSTALL_PACKAGES")
                    manifest = add_join_link(add_net_service(add_launcher(manifest)))
                out.add(n, manifest)
            elif fixed:
                out.add(n, fixed)
            elif n in icons:
                out.add_stored(n, icons[n])
            elif n in textures:
                out.add_stored(n, textures[n])
            elif n == LIB + "libPDALIFE.so":
                out.add(n, Path(args.empty).read_bytes())
            elif n.startswith("assets/res") and info.file_size < (1 << 20) and save_bundle(src.read(info)):
                out.add(n, EMPTY_ZIP)
                print(f"{n}: PDALIFE's save, an empty ZIP now")
            else:
                out.copy(raw, info)
    if signins != 1:
        sys.exit(f"Rockstar.login was found in {signins} dex files, expected one")
    if idles != 1:
        sys.exit(f"GameThread.guardedRun was found in {idles} dex files, expected one")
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
        # The mod carries the core of ZeroTier One (MPL 2.0, which asks to tell where its source is) and two libraries of
        # its own under MIT: their licenses go beside it
        zt = ROOT / "third_party" / "zerotier"
        out.add(LICENSES + "ZeroTier.txt", (
            "libcoop.so carries the core of ZeroTier One 1.16.2 (c) ZeroTier, Inc., under the Mozilla Public License 2.0. "
            "Its source: third_party/zerotier of https://github.com/Karimov-Akbar/sa-coop-android\n\n").encode("utf-8")
            + (zt / "LICENSE-MPL.txt").read_bytes())
        out.add(LICENSES + "prometheus-cpp-lite.txt", (zt / "ext" / "prometheus-cpp-lite-1.0" / "LICENSE").read_bytes())
        out.add(LICENSES + "nlohmann-json.txt", (zt / "ext" / "nlohmann" / "LICENSE.MIT").read_bytes())
        out.add(LICENSES + "CLEO.txt", (ROOT / "third_party" / "cleo" / "LICENSES.txt").read_bytes())
    if args.skygfx:
        sky = Path(args.skygfx).read_bytes()
        if sky[:4] != b"ELF" or b"GetModInfo" not in sky:
            sys.exit(f"not an AML mod: {args.skygfx}")
        out.add(LIB + "libSkyGFXMobile64.so", sky)
    if args.jpatch:
        data = (Path(args.jpatch) / JPATCH).read_bytes()
        if hashlib.sha256(data).hexdigest() != JPATCH_SHA256:
            sys.exit(f"not JPatch 1.11: {args.jpatch}/{JPATCH}")
        out.add(LIB + JPATCH, data)
        out.add(LICENSES + "JPatch.txt", (
            "libJPatch64.so is JPatch 1.11 by RusJJ (https://github.com/AndroidModLoader/JPatch), unchanged. It is in this APK "
            "by its author's leave, and his licence below holds for it.\n\n").encode("utf-8")
            + (Path(args.jpatch) / "LICENSE").read_bytes())
    if args.ports:
        for name, (licence, what, kind) in PORTS.items():
            data = (Path(args.ports) / name).read_bytes()
            if data[:4] != b"\x7fELF" or b"GetModInfo" not in data:
                sys.exit(f"not an AML mod: {name} in {args.ports}")
            out.add(LIB + name, data)
            out.add(LICENSES + name[:-3] + ".txt", (
                f"{name} is {what} ({kind}), fitted to GTA:SA 2.11.311 by SA:COOP. Its source: "
                f"{Path(licence).parent.as_posix()} of https://github.com/Karimov-Akbar/sa-coop-android\n\n").encode("utf-8")
                + (ROOT / licence).read_bytes())
    if args.skinpacks:
        base, stored = Path(args.skinpacks), 0
        for f in sorted(base.rglob("*")):
            rel = f.relative_to(base).as_posix().lower()
            if f.is_file() and rel.count("/") == 1 and rel.endswith((".dff", ".txd", "/peds.ide")):
                keep("skins-" + re.sub(r"[^a-z0-9.-]", "-", rel.split("/")[0]), SKINPACKS + rel, f.read_bytes())
                stored += 1
        if not stored:
            sys.exit(f"no skin packs in {args.skinpacks}")
        print(f"{stored} files of the skin packs stored")
    if args.voices:
        base, stored = Path(args.voices), 0
        for f in sorted(base.rglob("*")):
            rel = f.relative_to(base).as_posix().lower()
            if f.is_file() and rel.split("/")[0] in ("female", "male", "names", "speech") and not rel.endswith(".part.mp3"):
                keep("voices", VOICES + rel, f.read_bytes())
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
            keep("anims", ANIMPACKS + f.name.lower(), data)
        print(f"{len(files)} animation packs stored")
    if slim:
        for prefix, group in SLIM.items():
            for info in sorted((i for i in src.infolist() if i.filename.startswith(prefix) and i.file_size), key=lambda i: i.filename):
                slim.add(group, info.filename, textures.get(info.filename) or src.read(info))
        slim.write("2.11.311")
    if args.launcher:
        base = Path(args.launcher)
        dex = (base / "classes.dex").read_bytes()
        if dex[:4] != b"dex\n":
            sys.exit(f"not a dex: {base / 'classes.dex'}")
        taken = [int(m.group(1) or 1) for m in (re.fullmatch(r"classes(\d*)\.dex", x) for x in names) if m]
        out.add(f"classes{max(taken) + 1}.dex", dex)
        files = [f for f in sorted((base / LAUNCHER_ASSETS).rglob("*")) if f.is_file()]
        for f in files:  # stored: the sounds are opened as file descriptors (SoundPool)
            out.add_stored(LAUNCHER_ASSETS + f.relative_to(base / LAUNCHER_ASSETS).as_posix(), f.read_bytes())
        native = base / "libsacooplauncher.so"
        if not native.is_file() or native.read_bytes()[:4] != b"\x7fELF":
            sys.exit(f"no {native}: tools/build_launcher.py builds it")
        out.add(LIB + native.name, native.read_bytes())
        print(f"launcher: classes{max(taken) + 1}.dex, {native.name}, {len(files)} files")
    out.close(key)
    os.replace(part, args.out)
    print(f"{args.out}: {Path(args.out).stat().st_size} bytes")


if __name__ == "__main__":
    main()
