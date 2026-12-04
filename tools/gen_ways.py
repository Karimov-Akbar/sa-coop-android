"""The PC's cutscene ways (src/client/features/story/cutscene-partner/cutscene_ways.txt, worked out by the csanim scripts)
-> src/android/features/host-scenes/Ways.cpp: the same text in the phone's mod, in parts a compiler takes.

    python -I tools/gen_ways.py "E:/GTA COOP/src/client/features/story/cutscene-partner/cutscene_ways.txt" src/android/features/host-scenes/Ways.cpp

A new ways file of the PC is a new kProtocolVersion there: run this again with it (the two must not differ in a game).
"""
import sys

src, out = sys.argv[1], sys.argv[2]
lines = [l.rstrip('\r\n') for l in open(src, encoding='utf-8')]
assert all(')"' not in l for l in lines), 'a raw string cannot hold it'
parts, cur = [], []
size = 0
for l in lines:
    if l.startswith('#'):
        continue
    if size + len(l) + 1 > 60000 and cur:
        parts.append('\n'.join(cur) + '\n')
        cur, size = [], 0
    cur.append(l)
    size += len(l) + 1
if cur:
    parts.append('\n'.join(cur) + '\n')
with open(out, 'w', encoding='utf-8', newline='\n') as f:
    f.write('// The PC\'s cutscene_ways.txt by tools/gen_ways.py (its comments left out): the second CJ\'s and the next partners\'\n')
    f.write('// ways (NAME, NAME#1, NAME#2) through each cutscene. A line: time (s), x, y, z of the feet, heading (rad), mark\n')
    f.write('// (1: he is put there, 2: no way known from there on).\n')
    f.write('#include <cstddef>\n\nnamespace coop::hostscenes {\n\n')
    f.write('extern const char* const kWaysParts[];\nextern const size_t kWaysCount;\n\n')
    f.write('const char* const kWaysParts[] = {\n')
    for p in parts:
        f.write('    R"(' + p + ')",\n')
    f.write('};\nconst size_t kWaysCount = sizeof kWaysParts / sizeof kWaysParts[0];\n\n}  // namespace coop::hostscenes\n')
print(len(parts), 'parts')
