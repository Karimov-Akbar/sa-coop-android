#!/usr/bin/env python3
"""
CI only: the files of the draft release "ci-inputs" that a whole APK needs, into a folder:

    python tools/ci_inputs.py <folder>          (GITHUB_TOKEN and GITHUB_REPOSITORY come from the workflow)

  * game.apk: the game's APK of 2.11.311, joined from its pieces game.apk.000, .001, ... (a release file must be under
    2 GiB) and checked against game.apk.sha256 ("<sha256>  <bytes>");
  * libAML.so, libSkyGFXMobile64.so, libJPatch64.so with its LICENSE and pc-textures.zip (android_patch.py --textures) as they are.
The draft is never published: only the owner and the repository's own workflows see it. The token goes only to
api.github.com: the asset's download is a redirect to a signed address that refuses a second authorization.
"""
import hashlib
import json
import os
import sys
import urllib.request
from pathlib import Path

TAG = "ci-inputs"
WHOLE = ("libAML.so", "libSkyGFXMobile64.so", "libJPatch64.so", "LICENSE", "pc-textures.zip")  # LICENSE: JPatch's

if len(sys.argv) != 2:
    sys.exit(__doc__)
out = Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)
repo = os.environ["GITHUB_REPOSITORY"]
token = os.environ["GITHUB_TOKEN"]


def request(url, accept):
    r = urllib.request.Request(url, headers={"User-Agent": "sa-coop-android-ci", "Accept": accept})
    r.add_unredirected_header("Authorization", "Bearer " + token)  # not passed on to the redirect's host
    return urllib.request.urlopen(r, timeout=600)


def assets():
    page = 1
    while True:
        with request(f"https://api.github.com/repos/{repo}/releases?per_page=100&page={page}",
                     "application/vnd.github+json") as r:
            rels = json.loads(r.read())
        for rel in rels:
            if rel["tag_name"] == TAG:
                found = {}
                with request(f"https://api.github.com/repos/{repo}/releases/{rel['id']}/assets?per_page=100",
                             "application/vnd.github+json") as r:
                    for a in json.loads(r.read()):
                        if a["state"] == "uploaded":
                            found[a["name"]] = a
                return found
        if len(rels) < 100:
            sys.exit(f"no release {TAG}: run android_ci_inputs.py of the tests' scripts")
        page += 1


def fetch(asset, sink):
    with request(asset["url"], "application/octet-stream") as r:
        done = 0
        while chunk := r.read(8 << 20):
            sink(chunk)
            done += len(chunk)
    if done != asset["size"]:
        sys.exit(f"{asset['name']}: {done} bytes of {asset['size']}")


have = assets()
for name in WHOLE:
    with open(out / name, "wb") as f:
        fetch(have[name], f.write)
    print(name, have[name]["size"], "bytes")

pieces = sorted(n for n in have if n.startswith("game.apk.") and n[9:].isdigit())
assert pieces and pieces == [f"game.apk.{i:03d}" for i in range(len(pieces))], pieces
lines = []
fetch(have["game.apk.sha256"], lines.append)
want, size = b"".join(lines).decode().split()
sha = hashlib.sha256()
with open(out / "game.apk", "wb") as f:
    def take(chunk):
        sha.update(chunk)
        f.write(chunk)
    for p in pieces:
        fetch(have[p], take)
    got = f.tell()
if got != int(size) or sha.hexdigest() != want:
    sys.exit(f"game.apk: {got} bytes, sha256 {sha.hexdigest()}, wanted {size} and {want}")
print("game.apk", size, "bytes from", len(pieces), "pieces, sha256 matches")
