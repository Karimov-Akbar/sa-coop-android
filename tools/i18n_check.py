#!/usr/bin/env python3
"""
Checks that every text of the mod and of its launcher has all the languages (python tools/i18n_check.py, exit code 1 when
something is found).

A text stands in the code in Russian and in English: TR("...", "...") of the mod (src/android/shared/lang/Lang.h), Tr.t and
Tr.f of the launcher. A Russian literal anywhere else is a mistake, but for a log line and for a table's row, where the
English one follows it ({"Толстый", "Fat"}). The other languages are rows of {"English", "translation"}: the phone's own in
src/android/shared/lang/texts, else the PC's in src/common/config/texts. A text with no row would show in English, a row
nobody asks for is a leftover, and a translation must take the same %s and %d in the same order.
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MOD, LAUNCHER = ROOT / "src/android", ROOT / "src/android-launcher/java"
OWN, PC = MOD / "shared/lang/texts", ROOT / "src/common/config/texts"
RUSSIAN = re.compile("[А-Яа-яЁё]")
LITERAL = r'"((?:[^"\\\n]|\\.)*)"'
LITERALS = r'((?:\s*\+?\s*"(?:[^"\\\n]|\\.)*")+)'
PAIR = re.compile(r"(?<![\w.])(?:TR|Told|Tr\.t|Tr\.f)\(" + LITERALS + r"\s*," + LITERALS + r"\s*[,)]")
TABLE = re.compile(LITERALS + r"\s*,(?=" + LITERALS + ")")
ROW = re.compile(r'^\{"((?:[^"\\]|\\.)*)", "((?:[^"\\]|\\.)*)"\},$')
ARGUMENT = re.compile(r"%(?!%)[0-9.]*l*[a-z]")
TOKEN = re.compile(r'//[^\n]*|/\*.*?\*/|U?L?"(?:[^"\\\n]|\\.)*"|\'(?:[^\'\\\n]|\\.)*\'|[(){}]|[A-Za-z_]\w*', re.S)
LOGS = {"LOGI", "LOGW", "LOGE", "LOGD"}
# Russian that is no text to translate: letters of a keyboard, a font and a self-check, words of the release notes looked
# for, the languages' own names, reasons for the log
APART = {"Keyboard.cpp", "Font.cpp", "Ui.cpp", "Releases.java", "NetClient.cpp", "Exits.cpp", "SkinsMenu.cpp"}


def join(literals):
    return "".join(re.findall(LITERAL, literals))


def files(root):
    return [f for f in sorted(root.rglob("*")) if f.suffix in (".cpp", ".h", ".java") and "lang" not in f.parts and f.name != "Tr.java"]


def used(root):
    """the English texts of the calls and of the tables' rows"""
    out = set()
    for f in files(root):
        text = f.read_text(encoding="utf-8")
        out |= {join(m[2]) for m in PAIR.finditer(text)}
        out |= {join(m[2]) for m in TABLE.finditer(text) if RUSSIAN.search(m[1]) and not RUSSIAN.search(m[2])}
    return out - {""}


def table(path):
    return {m[1]: m[2] for m in map(ROW.match, path.read_text(encoding="utf-8").splitlines()) if m}


def languages():
    """{"pt": {English: translation}}: the phone's own rows over the PC's"""
    return {f.stem: {**table(PC / f.name), **table(f)} for f in sorted(OWN.glob("*.inc"))}


def stray(f):
    """Russian literals with no English one"""
    text = f.read_text(encoding="utf-8")
    paired = [m.span(1) for m in TABLE.finditer(text) if not RUSSIAN.search(m[2])]
    stack, last = [], None
    for m in TOKEN.finditer(text):
        tok = m.group()
        if tok.startswith(("//", "/*")):
            continue
        if tok == "(":
            stack.append(last)
        elif tok == ")":
            if stack:
                stack.pop()
        elif '"' in tok[:3] and RUSSIAN.search(tok) and not LOGS & set(stack) and not any(a <= m.start() < b for a, b in paired):
            yield text.count("\n", 0, m.start()) + 1, tok
        last = tok if tok[0].isalpha() or tok[0] == "_" else None


def main():
    found = []
    texts = used(MOD) | used(LAUNCHER)
    for root in (MOD, LAUNCHER):
        for f in files(root):
            if f.name not in APART:
                found += [f"{f.relative_to(ROOT).as_posix()}:{line}: {lit} has no English text" for line, lit in stray(f)]
    everywhere = "\n".join(join(m[0]) for root in (MOD, LAUNCHER) for f in files(root)
                           for m in re.finditer(LITERALS, f.read_text(encoding="utf-8")))
    said = set(everywhere.split("\n"))
    for lang, rows in languages().items():
        found += [f"{lang}: no \"{t}\"" for t in sorted(texts - rows.keys())]
        found += [f"{lang}: \"{rows[t]}\" takes other arguments than \"{t}\"" for t in sorted(texts & rows.keys())
                  if ARGUMENT.findall(t) != ARGUMENT.findall(rows[t])]
        found += [f"{lang}: no text \"{t}\" in the code" for t in table(OWN / f"{lang}.inc") if t not in said]
    print("\n".join(found) if found else f"i18n check: ok ({len(texts)} texts)")
    return 1 if found else 0


if __name__ == "__main__":
    m = PAIR.search('x(TR("Да, " "нет",\n  "a \\"b\\" " "c"));')
    assert join(m[1]) == "Да, нет" and join(m[2]) == 'a \\"b\\" c'
    sys.exit(main())
