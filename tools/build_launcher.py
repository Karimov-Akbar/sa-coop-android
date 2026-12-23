#!/usr/bin/env python3
"""
SA:COOP's launcher on the phone (src/android-launcher, the user's choice of 12.12: an Android screen before the game):
its Java built into one dex, and its files, in build/launcher:
    classes.dex                       the launcher's code (com.sacoop.launcher, minimal API 28 as the game's)
    libsacooplauncher.so              its C++ (src/android-launcher/jni, tools/build.py launcher): the open games' requests
    assets/sacoop/launcher/...        fonts, pictures and sounds of the PC launcher and the design
tools/android_patch.py --launcher build/launcher puts both into the APK and makes LauncherActivity the app's icon.

Needs a JDK 17 (JAVA_HOME, or E:/Android/jdk17) and the SDK's platform android-34 and build-tools (d8):
    python tools/build_launcher.py [--test]
--test: the launcher of a testers' APK, whose mod also takes the builds of the prerelease "test" (ModUpdate.java).
"""
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

import i18n_check
from apk_level import APK_LEVEL

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "src" / "android-launcher"
OUT = ROOT / "build" / "launcher"
SDK = Path(os.environ.get("ANDROID_SDK", "E:/Android/Sdk"))
JDK = Path(os.environ.get("JAVA_HOME", "E:/Android/jdk17"))
ANDROID_JAR = SDK / "platforms" / "android-34" / "android.jar"


def build_tools():
    tools = sorted((SDK / "build-tools").glob("*"), key=lambda p: [int(x) if x.isdigit() else 0 for x in re.split(r"[.-]", p.name)])
    if not tools:
        sys.exit(f"no build-tools in {SDK}")
    return tools[-1]


def build_info(test):
    """BuildInfo.java: the mod's version and network protocol of src/common, as the list of open games needs them"""
    text = (ROOT / "src/common/config/version/Version.h").read_text(encoding="utf-8")
    version = re.search(r'COOP_VERSION_STR\s+"([^"]+)"', text).group(1)
    protocol = re.search(r"kProtocolVersion\s*=\s*(\d+)", text).group(1)
    return ("package com.sacoop.launcher;\n\n/** made by tools/build_launcher.py from src/common/config/version/Version.h */\n"
            f"final class BuildInfo {{\n    static final String VERSION = \"{version}\";\n    static final int PROTOCOL = {protocol}, APK_LEVEL = {APK_LEVEL};\n"
            f"    static final boolean TEST = {'true' if test else 'false'};  // --test: a testers' APK\n\n"
            "    private BuildInfo() {}\n}\n")


def texts():
    """Texts.java: what the launcher says in each other language, {English, translation, ...} of the mod's tables"""
    keys = sorted(i18n_check.used(i18n_check.LAUNCHER))
    out = ["package com.sacoop.launcher;\n\n/** made by tools/build_launcher.py from the mod's tables (tools/i18n_check.py) */\nfinal class Texts {\n"
           "    static String[] of(String lang) {\n        switch (lang) {\n"]
    tables = i18n_check.languages()
    out += [f'            case "{lang}": return {lang.capitalize()}.T;\n' for lang in tables]
    out.append("            default: return new String[0];\n        }\n    }\n")
    for lang, rows in tables.items():  # a class each: only the chosen one is loaded
        out.append(f"\n    private static final class {lang.capitalize()} {{\n        static final String[] T = {{\n")
        out += [f'            "{k}", "{rows[k]}",\n' for k in keys if k in rows]
        out.append("        };\n    }\n")
    return "".join(out) + "\n    private Texts() {}\n}\n"


def main():
    javac = JDK / "bin" / ("javac.exe" if os.name == "nt" else "javac")
    if not javac.exists():
        sys.exit(f"no javac in {JDK}: set JAVA_HOME to a JDK 17")
    if not ANDROID_JAR.exists():
        sys.exit(f"no {ANDROID_JAR}: the SDK's platform android-34 is needed")
    if OUT.exists():
        shutil.rmtree(OUT)
    gen = OUT / "gen" / "com" / "sacoop" / "launcher"
    gen.mkdir(parents=True)
    (gen / "BuildInfo.java").write_text(build_info("--test" in sys.argv[1:]), encoding="utf-8")
    (gen / "Texts.java").write_text(texts(), encoding="utf-8")
    sources = sorted(str(p) for p in (SRC / "java").rglob("*.java")) + [str(p) for p in sorted(gen.glob("*.java"))]
    classes = OUT / "classes"
    env = dict(os.environ, JAVA_HOME=str(JDK))
    r = subprocess.run([str(javac), "--release", "11", "-encoding", "UTF-8", "-Xlint:-options", "-g:none",
                        "-classpath", str(ANDROID_JAR), "-d", str(classes)] + sources, capture_output=True, text=True, env=env)
    if r.returncode != 0:
        sys.exit("javac failed:\n" + r.stdout + r.stderr)
    if r.stderr.strip():
        print(r.stderr.strip())
    d8 = build_tools() / "lib" / "d8.jar"
    java = JDK / "bin" / ("java.exe" if os.name == "nt" else "java")
    class_files = [str(p) for p in classes.rglob("*.class")]
    r = subprocess.run([str(java), "-cp", str(d8), "com.android.tools.r8.D8", "--release", "--min-api", "28",
                        "--lib", str(ANDROID_JAR), "--output", str(OUT)] + class_files, capture_output=True, text=True, env=env)
    if r.returncode != 0 or not (OUT / "classes.dex").exists():
        sys.exit("d8 failed:\n" + r.stdout + r.stderr)
    assets = OUT / "assets" / "sacoop" / "launcher"
    shutil.copytree(SRC / "assets", assets)
    # the C++ part (tools/build.py's target launcher): the request to an open game and the host's answer
    r = subprocess.run([sys.executable, str(ROOT / "tools" / "build.py"), "launcher"], cwd=ROOT, capture_output=True, text=True,
                       env=dict(os.environ, PYTHONUTF8="1"))
    native = ROOT / "build" / "release" / "bin" / "libsacooplauncher.so"
    if r.returncode != 0 or not native.is_file():
        sys.exit("tools/build.py launcher failed:\n" + r.stdout[-4000:] + r.stderr[-2000:])
    shutil.copy2(native, OUT / native.name)
    size = sum(f.stat().st_size for f in assets.rglob("*") if f.is_file())
    print(f"launcher: {OUT / 'classes.dex'} ({(OUT / 'classes.dex').stat().st_size} bytes), assets {size >> 10} KB")


if __name__ == "__main__":
    main()
