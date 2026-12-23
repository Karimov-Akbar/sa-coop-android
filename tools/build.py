#!/usr/bin/env python3
"""
SA:COOP for Android: GTA SA 2.11.311, arm64-v8a, Android 9+ (NDK clang).

    python tools/build.py           libcoop.so (the mod, an AML mod) and libSACOOP_loader.so (the loader the patcher
                                    puts into an APK of 2.11.311 to start AML)
    python tools/build.py --debug   with -O0
    python tools/build.py --with "E:/GTA COOP Tests/android/bot"
                                    the mod with the test bot's sources (the PC's --with), into build/test/bin

The NDK is taken from E:/Android/Sdk/ndk/27.3.13750724, or ANDROID_NDK. Output in build/<release|debug>/bin: the
stripped libraries for the phone and the same with symbols (*.so.dbg) for reading crash addresses.
"""
import argparse
import concurrent.futures as futures
import hashlib
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

from jpatch import JPATCH_SHA256

ROOT = Path(__file__).resolve().parent.parent

NDK = Path(os.environ.get("ANDROID_NDK", "E:/Android/Sdk/ndk/27.3.13750724"))
BIN = NDK / "toolchains" / "llvm" / "prebuilt" / "windows-x86_64" / "bin"
CC, CXX, STRIP = BIN / "clang.exe", BIN / "clang++.exe", BIN / "llvm-strip.exe"
TARGET = "--target=aarch64-linux-android28"  # minSdk of the game
OUT = ROOT / "build"

WARN = ["-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-missing-field-initializers", "-Wno-invalid-offsetof"]
# 16 KB pages: phones with Android 15+ may have them, a library aligned to 4 KB does not load there
LINK = ["-shared", "-Wl,--gc-sections", "-Wl,--build-id=sha1", "-Wl,-z,max-page-size=16384", "-Wl,-z,relro,-z,now"]


# src/common (NatTraversal's HTTP is the mod's JNI, shared/platform/http), and ENet with its POSIX socket layer
COMMON = ["src/common/lib/log/Log.cpp", "src/common/lib/util/Util.cpp", "src/common/lib/ini/Ini.cpp",
          "src/common/api/net/Net.cpp", "src/common/api/net/Kex.cpp", "src/common/lib/crypto/Crypto.cpp", "src/common/api/nat-traversal/NatTraversal.cpp",
          "src/common/api/lobby/Lobby.cpp", "src/common/lib/save/SaveTitle.cpp", "src/common/lib/i18n/I18n.cpp",
          "src/common/api/nat-traversal/JoinWay.cpp", "src/common/api/nat-traversal/PacketShapes.cpp",
          "src/common/api/nat-traversal/TcpWay.cpp", "src/common/api/nat-traversal/TracePath.cpp",
          "src/common/api/nat-traversal/ZtLink.cpp", "src/common/api/nat-traversal/ZtWay.cpp"]
# The core of ZeroTier One 1.16.2 (node/, MPL 2.0), taken as the PC's build takes it (see its tools/build.py): the
# joiner's way to a host whose packets its network keeps out (common/api/nat-traversal/ZtLink.h), no ZT_SDK
ZT = "third_party/zerotier"
ZT_INC = [f"{ZT}/include", f"{ZT}/ext/prometheus-cpp-lite-1.0/core/include",
          f"{ZT}/ext/prometheus-cpp-lite-1.0/simpleapi/include", f"{ZT}/ext"]
ENET =[f"third_party/enet/{f}.c" for f in ("callbacks", "compress", "host", "list", "packet", "peer", "protocol", "unix")]
ENET_DEFS = ["-DHAS_FCNTL=1", "-DHAS_POLL=1", "-DHAS_GETADDRINFO=1", "-DHAS_GETNAMEINFO=1", "-DHAS_INET_PTON=1",
             "-DHAS_INET_NTOP=1", "-DHAS_MSGHDR_FLAGS=1", "-DHAS_SOCKLEN_T=1"]


def glob(base, *patterns):
    out = []
    for p in patterns:
        out += sorted(str(x.relative_to(ROOT)).replace("\\", "/") for x in (ROOT / base).glob(p))
    return out


def parse_depfile(text: str):
    """Files of a make-style dependency file; handles 'E:/' drive colons and '\\ ' escaped spaces."""
    text = text.replace("\\\r\n", " ").replace("\\\n", " ")
    m = re.search(r":\s", text)  # the rule separator is a colon followed by whitespace
    if not m:
        return []
    body, files, cur, i = text[m.end():], [], "", 0
    while i < len(body):
        c = body[i]
        if c == "\\" and i + 1 < len(body) and body[i + 1] == " ":
            cur += " "
            i += 2
            continue
        if c.isspace():
            if cur:
                files.append(cur)
                cur = ""
        else:
            cur += c
        i += 1
    if cur:
        files.append(cur)
    return files


def needs_rebuild(obj: Path, dep: Path, src: Path, cmd: list) -> bool:
    if not obj.exists() or not dep.exists():
        return True
    # the command of its last compile: a changed flag is a new object too (12.12, the PC's build: a define dropped from
    # its flags stayed in the objects for 17 test builds, since neither their sources nor their headers changed)
    stamp = obj.with_suffix(".flags")
    if not stamp.exists() or stamp.read_text(encoding="utf-8") != " ".join(cmd):
        return True
    t = obj.stat().st_mtime
    if src.stat().st_mtime > t:
        return True
    for f in parse_depfile(dep.read_text(errors="ignore")):
        fp = Path(f) if Path(f).is_absolute() else ROOT / f
        try:
            if fp.stat().st_mtime > t:
                return True
        except OSError:
            return True
    return False


# JPatch 1.11 inside libcoop.so (--jpatch): an APK without it gets it with the launcher's update of the mod
JPATCH_CPP = "src/android/features/aml-compat/JPatch.cpp"


def MOD_OF_OTHERS(out, sources):
    return {"out": out, "sources": sources + ["third_party/aml/mod/logger.cpp"],
            "includes": ["third_party/mods/common", "third_party/mods/sautils", "third_party/aml", "third_party/aml/mod"],
            # as ndk-build builds them: no RTTI (SAUtils' interface has virtuals nobody defines), no exceptions
            "defines": ["-DNDEBUG", "-fvisibility=default", "-fno-rtti", "-fno-exceptions"], "libs": ["-llog", "-ldl"],
            "ldflags": ["-static-libstdc++", "-Wl,--exclude-libs,ALL"]}


def targets():
    return {
        # The loader: plain C and libc only, see Loader.c. libVendor_mpg123.so is a dependency for the linker's sake
        # (the game's mp3 functions are found through it), linked from a stub with the same name.
        "loader": {"out": "libSACOOP_loader.so", "sources": glob("src/android-loader", "**/*.c"),
                   "includes": ["src", "src/android-loader"], "defines": ["-DCOOP_ANDROID"],
                   "libs": ["-Wl,--no-as-needed", "-lVendor_mpg123", "-Wl,--as-needed", "-llog", "-ldl", "-landroid"],
                   "ldflags": ["-nostdlib++"], "stub": "libVendor_mpg123.so"},
        # The server inside the mod (the phone hosts): the PC's src/server, built with its own include folders as on
        # the PC; the mod reaches it by server/app/embed/Embed.h.
        "mod": {"out": "libcoop.so",
                "sources": glob("src/android", "**/*.cpp") + glob("src/server", "**/*.cpp") + COMMON + ENET
                           + glob(f"{ZT}/node", "*.cpp") + [f"{ZT}/osdep/OSUtils.cpp"],
                "includes": ["src", "src/android", "third_party/aml", "third_party/enet/include", f"{ZT}/include", ZT],
                "includes_for": {"src/server/": ["src", "src/server", "third_party/enet/include", f"{ZT}/include", ZT],
                                 f"{ZT}/": ZT_INC,
                                 JPATCH_CPP: ["src", "src/android", "src/android-loader", "third_party/aml"]},
                "defines": ["-DCOOP_ANDROID"] + ENET_DEFS,
                # libc++ is linked in and its symbols stay hidden: only AML's entry points are exported
                # --no-undefined: a symbol of ours declared and never defined failed only at dlopen on the phone (23.11)
                "libs": ["-llog", "-ldl", "-lm", "-lOpenSLES"],
                "ldflags": ["-static-libstdc++", "-Wl,--exclude-libs,ALL", "-Wl,--no-undefined"]},
        # The launcher's C++ (src/android-launcher/jni, 12.12): the open games' request key and the host's sealed answer
        # by common/api/lobby, the network check (UPnP, STUN, a ZeroTier node) and the titles of saves, as the PC
        # launcher's; JNI for com.sacoop.launcher.Native, nothing of the game or AML
        "launcher": {"out": "libsacooplauncher.so",
                     "sources": ["src/android-launcher/jni/Launcher.cpp", "src/common/api/lobby/Lobby.cpp",
                                 "src/common/lib/crypto/Crypto.cpp", "src/common/lib/util/Util.cpp",
                                 "src/common/lib/log/Log.cpp", "src/common/lib/save/SaveTitle.cpp",
                                 "src/common/api/nat-traversal/NatTraversal.cpp",
                                 "src/common/api/nat-traversal/ZtLink.cpp"]
                                + glob(f"{ZT}/node", "*.cpp") + [f"{ZT}/osdep/OSUtils.cpp"],
                     "includes": ["src", f"{ZT}/include", ZT], "includes_for": {f"{ZT}/": ZT_INC},
                     "defines": ["-DCOOP_ANDROID"], "libs": ["-llog", "-ldl", "-lm"],
                     "ldflags": ["-static-libstdc++", "-Wl,--exclude-libs,ALL", "-Wl,--no-undefined"]},
        # Other authors' AML mods fitted to 2.11.311 (third_party/mods): AML finds their entry points by name, so the
        # default visibility; the file names are theirs for 64-bit, the loader puts ours in place of theirs
        "moresettings": MOD_OF_OTHERS("libMoreSettings64.so", ["third_party/mods/moresettings/main.cpp"]),
        "gps": MOD_OF_OTHERS("libGPS64.so", ["third_party/mods/gps/main.cpp", "third_party/aml/mod/config.cpp"]),
        "sautils": MOD_OF_OTHERS("libSAUtils64.so", ["third_party/mods/sautils/main.cpp",
                                                     "third_party/mods/sautils/sautils_2_10_x64.cpp",
                                                     "third_party/mods/sautils/sa_scripting.cpp"]),
    }


def make_stub(name, soname=None):
    """An empty library in build/android/stub: a link-time stand-in, or the patcher's replacement of libPDALIFE.so."""
    stubdir = OUT / "stub"
    stubdir.mkdir(parents=True, exist_ok=True)
    stub_c = stubdir / "stub.c"
    stub_c.write_text("/* empty: see tools/build_android.py */\n")
    cmd = [str(CC), TARGET, "-shared", "-nostdlib", "-Wl,-z,max-page-size=16384", str(stub_c), "-o", str(stubdir / name)]
    if soname:
        cmd.insert(4, f"-Wl,-soname,{soname}")
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        print(r.stdout + r.stderr)
    return stubdir if r.returncode == 0 else None


def compile_one(src, obj, cmd):
    obj.parent.mkdir(parents=True, exist_ok=True)
    stamp = obj.with_suffix(".flags")
    stamp.unlink(missing_ok=True)
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    if r.returncode == 0:
        stamp.write_text(" ".join(cmd), encoding="utf-8")
    return src, r.returncode, (r.stdout + r.stderr).strip()


def build_target(name, t, debug, pool, variant=None):
    opt = ["-O0", "-g"] if debug else ["-O2", "-g"]
    base = [TARGET, "-fPIC", "-fvisibility=hidden", "-ffunction-sections", "-fdata-sections", "-fno-strict-aliasing"]
    base += opt + t["defines"]
    objdir = OUT / ("debug" if debug else "release") / "obj" / name
    jobs, objs = [], []
    for src in t["sources"]:
        is_c = src.endswith(".c")
        obj = objdir / (re.sub(r"[\\/:\s]+", "_", src).rsplit(".", 1)[0] + ".o")
        objs.append(obj)
        own = not src.startswith("third_party/")
        includes = next((inc for prefix, inc in t.get("includes_for", {}).items() if src.startswith(prefix)), t["includes"])
        cmd = [str(CC if is_c else CXX)] + base + [f"-I{ROOT / i}" for i in includes]
        if src == JPATCH_CPP and t.get("jpatch"):
            cmd.append(f'-DCOOP_JPATCH="{t["jpatch"]}"')
        cmd += (["-std=c11"] if is_c else ["-std=c++20"]) + (WARN if own else ["-w"])
        cmd += ["-MMD", "-MF", str(obj.with_suffix(".d")), "-c", str(ROOT / src), "-o", str(obj)]
        if needs_rebuild(obj, obj.with_suffix(".d"), ROOT / src, cmd):
            jobs.append(pool.submit(compile_one, src, obj, cmd))
    ok = True
    for j in jobs:
        src, rc, out = j.result()
        print(f"  [{name}] {src} {'ok' if rc == 0 else 'FAILED'}")
        if out:
            print(out)
        ok &= rc == 0
    if not ok:
        return False

    bindir = OUT / (variant or ("debug" if debug else "release")) / "bin"
    bindir.mkdir(parents=True, exist_ok=True)
    libdirs = []
    if t.get("stub"):  # an empty library that only gives the loader its DT_NEEDED entry
        stubdir = make_stub(t["stub"], t["stub"])
        if not stubdir:
            return False
        libdirs.append(f"-L{stubdir}")
    dbg = bindir / (t["out"] + ".dbg")
    cmd = [str(CXX), TARGET] + LINK + t["ldflags"] + [f"-Wl,-soname,{t['out']}", "-o", str(dbg)]
    cmd += [str(o) for o in objs] + libdirs + t["libs"]
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    if r.returncode != 0:
        print(r.stdout + r.stderr)
        print(f"  [{name}] link FAILED")
        return False
    out = bindir / t["out"]
    r = subprocess.run([str(STRIP), "--strip-unneeded", str(dbg), "-o", str(out)], capture_output=True, text=True)
    if r.returncode != 0:
        print(r.stdout + r.stderr)
        return False
    print(f"  [{name}] -> {out.relative_to(ROOT)} ({out.stat().st_size} bytes)")
    return True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("what", nargs="*", default=[])
    ap.add_argument("--debug", action="store_true")
    ap.add_argument("--clean", action="store_true")
    ap.add_argument("--with", dest="extra", help="a folder of test sources for the mod: the output goes to build/test/bin")
    ap.add_argument("--jpatch", help="the folder with libJPatch64.so 1.11 and its LICENSE for the mod to carry (a release's)")
    args = ap.parse_args()
    if args.clean:
        shutil.rmtree(OUT, ignore_errors=True)
        print("cleaned")
        return 0
    if not CXX.exists():
        print(f"NDK not found: {CXX}")
        return 1
    all_t = targets()
    if args.jpatch:
        folder = Path(args.jpatch).resolve()
        if hashlib.sha256((folder / "libJPatch64.so").read_bytes()).hexdigest() != JPATCH_SHA256 or not (folder / "LICENSE").is_file():
            sys.exit(f"not JPatch 1.11 with its LICENSE: {folder}")
        all_t["mod"]["jpatch"] = folder.as_posix()
    if args.extra:  # its objects sit beside the others (same flags), only the libraries go elsewhere
        extra = Path(args.extra)
        all_t["mod"]["sources"] += [str(f) for f in sorted(extra.rglob("*.cpp"))]
    ok = make_stub("libempty.so") is not None
    with futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        for name in args.what or list(all_t):
            ok &= build_target(name, all_t[name], args.debug, pool, "test" if args.extra else None)
    print("BUILD OK" if ok else "BUILD FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
