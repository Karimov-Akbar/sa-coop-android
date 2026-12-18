"""The mod's update for the phones' launcher: libcoop.so of a release with mod.list, which names it and is signed with the
APK's key (src/android-launcher, ModUpdate.java).

    python tools/mod_list.py build/release/bin/libcoop.so <out folder> --key <the APK's key json> [--tag v0.3.6 | --tag test]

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
from pathlib import Path

from apk_level import APK_LEVEL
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
    if version.encode() not in data:
        sys.exit(f"{args.mod} is not a build of {version}")
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    line = f"mod {version} {protocol} {APK_LEVEL} {len(data)} {hashlib.sha256(data).hexdigest()} {args.assets}{tag}/libcoop.so"
    sign = base64.b64encode(rsa_sign(load_or_make_key(args.key), line.encode("utf-8"))).decode("ascii")
    (out / "mod.list").write_bytes(f"{line}\nsign {sign}\n".encode("utf-8"))
    shutil.copyfile(args.mod, out / "libcoop.so")
    print(f"mod.list: {version}, protocol {protocol}, APK level {APK_LEVEL}, {len(data)} bytes")


if __name__ == "__main__":
    main()
