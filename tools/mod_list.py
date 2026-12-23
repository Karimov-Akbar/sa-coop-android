"""The mod's update for the phones' launcher: libcoop.so of a release with mod.list, which names it and is signed with the
APK's key (src/android-launcher, ModUpdate.java).

    python tools/mod_list.py build/release/bin/libcoop.so <out folder> --key <the APK's key json> [--tag v0.3.6 | --tag test]

    python tools/mod_list.py --apk SA-COOP-Android-Launcher-0.3.6.1.apk <out folder> --key <key>
apk.list of the small APK for the launcher's own update (ApkUpdate.java), the same with "apk" for "mod". Both lists go up
after the file they name.

mod.list, its first line signed (RSA PKCS#1 v1.5, SHA-256) by the second:
    mod <version> <protocol> <apk level> <bytes> <sha256> <address>
    sign <base64>
Both files are attached to the release of that tag: the launcher asks .../releases/latest/download/mod.list, a testers'
APK also .../releases/download/test/mod.list (a prerelease: it is never the latest one)."""
import argparse
import base64
import hashlib
import re
import shutil
import sys
import zipfile
from pathlib import Path

from apk_level import APK_LEVEL
from jpatch import JPATCH_SHA256, JPATCH_SIZE
from apk_sign import load_or_make_key, rsa_sign

ROOT = Path(__file__).resolve().parent.parent
ASSETS = "https://github.com/Karimov-Akbar/sa-coop-android/releases/download/"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("mod")
    ap.add_argument("out")
    ap.add_argument("--key", required=True)
    ap.add_argument("--tag", help="the release's tag, v<version of Version.h> when missing")
    ap.add_argument("--assets", default=ASSETS, help="another address of the releases (a test's)")
    ap.add_argument("--apk", action="store_true", help="the file is the small APK: apk.list for it")
    args = ap.parse_args()
    text = (ROOT / "src/common/config/version/Version.h").read_text(encoding="utf-8")
    version = re.search(r'COOP_VERSION_STR\s+"([^"]+)"', text).group(1)
    protocol = re.search(r"kProtocolVersion\s*=\s*(\d+)", text).group(1)
    tag = args.tag or "v" + version
    if tag not in ("v" + version, "test"):  # the launchers would take the file as another version than the mod says it is
        sys.exit(f"the tag {tag} is not the mod's version {version} (Version.h)")
    if not Path(args.key).is_file():
        sys.exit(f"no key {args.key}: a new one would sign what no phone takes")
    data = Path(args.mod).read_bytes()
    kind, name = ("apk", f"SA-COOP-Android-Launcher-{version}.apk") if args.apk else ("mod", "libcoop.so")
    if args.apk:
        if Path(args.mod).name != name:
            sys.exit(f"the release's file is {name}")
        with zipfile.ZipFile(args.mod) as z:
            if any(n.startswith("assets/texdb/") for n in z.namelist()):
                sys.exit(f"{args.mod} is a full APK")
            mod = z.read("lib/arm64-v8a/libcoop.so")
    else:
        mod = data
        starts = [m.start() for m in re.finditer(b"\x7fELF", data)]
        if not any(hashlib.sha256(data[i:i + JPATCH_SIZE]).hexdigest() == JPATCH_SHA256 for i in starts):
            sys.exit(f"{args.mod} carries no JPatch (tools/build.py --jpatch)")
    if version.encode() not in mod:
        sys.exit(f"{args.mod} is not a build of {version}")
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    line = f"{kind} {version} {protocol} {APK_LEVEL} {len(data)} {hashlib.sha256(data).hexdigest()} {args.assets}{tag}/{name}"
    sign = base64.b64encode(rsa_sign(load_or_make_key(args.key), line.encode("utf-8"))).decode("ascii")
    (out / f"{kind}.list").write_bytes(f"{line}\nsign {sign}\n".encode("utf-8"))
    if not args.apk:
        shutil.copyfile(args.mod, out / "libcoop.so")
    print(f"{kind}.list: {version}, protocol {protocol}, APK level {APK_LEVEL}, {len(data)} bytes")


if __name__ == "__main__":
    main()
