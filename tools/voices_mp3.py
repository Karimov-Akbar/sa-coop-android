#!/usr/bin/env python3
"""
The PC mod's skin voices (package/coop/voices) made for the phone's game:

    python -I tools/voices_mp3.py "E:/GTA COOP/package/coop/voices" <out> <ffmpeg.exe>

  * <sex>/<SCENE>.ogg, a cutscene's whole track with CJ's lines in another voice (Vorbis, 32 kHz stereo), becomes
    <out>/<sex>/<scene>.mp3 in lower case: MPEG-2 layer III, 22050 Hz, mono, 48 kbit/s, as the game's own cutscene
    tracks are on the phone (assets/audio/streams/cutscene.osw: Track_NNN.mp3). The track keeps its length.
  * The lines' packs (<sex>/lines.pak: CJ's lines of the missions in another voice, names.pak: the others' lines with
    his name cut, speech.pak: what people say by themselves, his name cut; "SCLN", version 1, the count, then id,
    offset, bytes and rate of each line, its sound 16-bit mono) become one file a line, <out>/<sex>/lines/<id>.mp3,
    <out>/names/<id>.mp3 and <out>/speech/<id>.mp3, as the game's own sounds are on the phone (assets/audio/sfx/*.osw:
    Bank_NNN/sound_NNN.mp3, MPEG-2 layer III, 22050 Hz, mono, 48 kbit/s). A story line's id is 2000 + 200 x (bank -
    147) + sound, a speech line's (bank << 16) | sound, as the PC's.
The patcher stores <out> in the APK as assets/coop/voices/ (tools/android_patch.py --voices): the game opens an asset
by a path it puts in lower case (OS_NormalizeFilename), so the names are lower case. A file newer than its source is
kept. Runs the encoder on all cores.
"""
import os
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

MP3 = ["-ar", "22050", "-ac", "1", "-c:a", "libmp3lame", "-b:a", "48k", "-id3v2_version", "0"]


def run(ffmpeg, args, dst: Path, data=None):
    dst.parent.mkdir(parents=True, exist_ok=True)
    part = dst.with_suffix(".part.mp3")
    r = subprocess.run([ffmpeg, "-hide_banner", "-loglevel", "error", "-y"] + args + MP3 + [str(part)], input=data,
                       capture_output=True)
    if r.returncode != 0 or not part.exists() or part.stat().st_size == 0:
        part.unlink(missing_ok=True)
        return f"failed: {r.stderr.decode(errors='replace').strip()[:200]}"
    os.replace(part, dst)
    return "made"


def convert(ffmpeg, src: Path, dst: Path):
    if dst.exists() and dst.stat().st_mtime >= src.stat().st_mtime:
        return "kept"
    return run(ffmpeg, ["-i", str(src), "-vn", "-map_metadata", "-1"], dst)


def encode(ffmpeg, pcm: bytes, rate: int, dst: Path, stamp: float):
    if dst.exists() and dst.stat().st_mtime >= stamp:
        return "kept"
    return run(ffmpeg, ["-f", "s16le", "-ar", str(rate), "-ac", "1", "-i", "pipe:0"], dst, pcm)


def read_pack(path: Path):
    """the lines of a SCLN pack: (id, pcm, rate); every number checked as the PC mod checks it"""
    b = path.read_bytes()
    if len(b) < 16 or b[:4] != b"SCLN" or struct.unpack_from("<I", b, 4)[0] != 1:
        sys.exit(f"{path}: not a lines pack")
    count = struct.unpack_from("<I", b, 8)[0]
    if count == 0 or 16 + count * 16 > len(b):
        sys.exit(f"{path}: its count")
    out = []
    for i in range(count):
        lid, offset, size, rate = struct.unpack_from("<IIII", b, 16 + i * 16)
        if size < 2 or size % 2 or offset + size > len(b) or not 4000 <= rate <= 48000:
            sys.exit(f"{path}: line {lid}")
        out.append((lid, b[offset:offset + size], rate))
    return out


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    voices, out, ffmpeg = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3]
    jobs = []
    for sex in ("female", "male"):
        for src in sorted((voices / sex).glob("*.ogg")):
            jobs.append((src, out / sex / (src.stem.lower() + ".mp3")))
    if not jobs:
        sys.exit(f"no cutscene voices in {voices}")
    lines = []  # (pcm, rate, dst, the pack's time)
    for pack, folder in ((voices / "female" / "lines.pak", out / "female" / "lines"),
                         (voices / "male" / "lines.pak", out / "male" / "lines"),
                         (voices / "names.pak", out / "names"), (voices / "speech.pak", out / "speech")):
        if pack.exists():
            stamp = pack.stat().st_mtime
            lines += [(pcm, rate, folder / f"{lid}.mp3", stamp) for lid, pcm, rate in read_pack(pack)]
    with ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        results = list(pool.map(lambda j: (j, convert(ffmpeg, *j)), jobs))
        said = list(pool.map(lambda l: encode(ffmpeg, *l), lines))
    failed = [(j, r) for j, r in results if r.startswith("failed")]
    for (src, _), r in failed:
        print(f"{src}: {r}")
    made = sum(r == "made" for _, r in results)
    size = sum(dst.stat().st_size for (_, dst), r in results if not r.startswith("failed"))
    print(f"{len(jobs)} cutscene tracks: {made} made, {len(jobs) - made - len(failed)} kept, {len(failed)} failed; "
          f"{size / 1e6:.0f} MB")
    lfailed = [r for r in said if r.startswith("failed")]
    for r in lfailed[:5]:
        print(r)
    lsize = sum(l[2].stat().st_size for l, r in zip(lines, said) if not r.startswith("failed"))
    print(f"{len(lines)} lines: {said.count('made')} made, {said.count('kept')} kept, {len(lfailed)} failed; "
          f"{lsize / 1e6:.0f} MB")
    sys.exit(1 if failed or lfailed else 0)


if __name__ == "__main__":
    main()
