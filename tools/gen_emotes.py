"""The PC's U window list (src/client/features/anims/Emotes.cpp, BuildList) -> the phone's table of emotes.

    python -I tools/gen_emotes.py "E:/GTA COOP/src/client/features/anims/Emotes.cpp" src/android/features/anims/EmoteList.h

Pairs (two players, a call first: G_EMOTE) carry what the other plays and how far apart. The packs (AddPacks: the
mod's animation files, coop\\packs on the PC, assets/coop/packs in the APK) come after them, kind PACKS, block
"P_<FILE>" as the PC names it, with their titles and authors (kPacks).
"""
import re
import sys

src, out = sys.argv[1], sys.argv[2]
text = open(src, encoding='utf-8').read()
body = text[text.index('void BuildList() {'):]
body = body[:body.index('\n}\n')]

STR = r'(nullptr|"[^"]*")'
TRX = r'TR\("((?:[^"\\]|\\.)*)",\s*"((?:[^"\\]|\\.)*)"\)'
add = re.compile(r'\badd\((\d+),\s*(\w+),\s*' + TRX + r',\s*' + STR + r',\s*' + STR + r',\s*' + STR + r',\s*' + STR +
                 r',\s*([A-Z_ |0]+)(?:,\s*' + STR + r'(?:,\s*([\d.f]+)(?:,\s*' + STR + r')?)?)?\)', re.S)
ground = re.compile(r'\bonGround\((\d+),\s*' + TRX + r',\s*' + STR + r',\s*' + STR + r',\s*([A-Z_ |0]+)\)', re.S)

def literal(apart):  # a C++ float of the PC's apart (1.0f, 1.2f), 0.0f for none
    v = (apart or '0').rstrip('f')
    return (v if '.' in v else v + '.0') + 'f'


rows = []
for m in add.finditer(body):
    eid, kind, ru, en, block, a_in, main, a_out, flags, other, apart, out_block = m.groups()
    rows.append((int(eid), kind, ru, en, block, a_in, main, a_out, flags.strip(), out_block or 'nullptr',
                 other or 'nullptr', literal(apart)))
for m in ground.finditer(body):
    eid, ru, en, block, main, flags = m.groups()
    rows.append((int(eid), 'POSE', ru, en, block, 'nullptr', main, '"getup"', flags.strip(), '"ped"', 'nullptr', '0.0f'))
rows.sort(key=lambda r: body.find('(%d,' % r[0]))  # the window's order
assert len(rows) > 100, len(rows)

# ---- the packs: AddPack(file, TR(title), author, {rows}) and Numbered(first, prefix, count, TR(name), {moving}, flags)
packs_body = text[text.index('void AddPacks() {'):]
packs_body = packs_body[:packs_body.index('\n}\n')]
pack_call = re.compile(r'AddPack\("(\w+)",\s*' + TRX + r',\s*"([^"]*)",\s*', re.S)
pack_row = re.compile(r'\{(\d+),\s*"(\w+)",\s*' + TRX + r',\s*([A-Z_ |0]+)(?:,\s*"(\w+)",\s*"(\w+)")?\}')
numbered = re.compile(r'Numbered\((\d+),\s*"(\w+)",\s*(\d+),\s*' + TRX + r',\s*\{([\d,\s]*)\},\s*([A-Z_ |0]+)\)')
packs = []
calls = list(pack_call.finditer(packs_body))
for k, m in enumerate(calls):
    file, title_ru, title_en, author = m.groups()
    part = packs_body[m.end():calls[k + 1].start() if k + 1 < len(calls) else len(packs_body)]
    packs.append((file, title_ru, title_en, author))
    block = '"P_%s"' % file.upper()[:13]  # the PC's BlockName: "P_" and the name in capitals, 15 at most
    n = numbered.search(part)
    if n:
        first, prefix, count, ru, en, moving, flags = n.groups()
        moving = {int(x) for x in moving.replace(' ', '').split(',') if x}
        for i in range(1, int(count) + 1):
            f = flags.strip() + (' | MOVES' if i in moving else '')
            rows.append((int(first) + i - 1, 'PACKS', '%s %d' % (ru, i), '%s %d' % (en, i), block, 'nullptr',
                         '"%s%02d"' % (prefix, i), 'nullptr', f, 'nullptr', 'nullptr', '0.0f', file))
        continue
    for r in pack_row.finditer(part):
        eid, anim, ru, en, flags, out_block, out_anim = r.groups()
        rows.append((int(eid), 'PACKS', ru, en, block, 'nullptr', '"%s"' % anim, '"%s"' % out_anim if out_anim else 'nullptr',
                     flags.strip(), '"%s"' % out_block if out_block else 'nullptr', 'nullptr', '0.0f', file))
assert len(packs) >= 11 and sum(1 for r in rows if r[1] == 'PACKS') >= 70, (len(packs), len(rows))
ids = [r[0] for r in rows]
assert len(ids) == len(set(ids)), 'an id twice'

with open(out, 'w', encoding='utf-8', newline='\n') as f:
    f.write('#pragma once\n')
    f.write("// The PC's U window (features/anims/Emotes.cpp there, its numbers and order) by tools/gen_emotes.py: what the\n")
    f.write("// player's CJ plays from the IFP blocks of the game, the pairs too, and the mod's packs (PACKS: block P_<FILE>).\n")
    f.write('#include <cstdint>\n\nnamespace coop::anims {\n\n')
    f.write('enum Kind : uint8_t { EMOTION, POSE, ACTION, DANCE, PAIR, PACKS, KINDS };\n')
    f.write('enum Flags : uint8_t {\n    LOOP = 1,   // plays until the player ends it\n    HOLD = 2,   // its last frame stays until the player ends it\n')
    f.write('    PART = 4,   // the upper body only: CJ walks on meanwhile\n    MOVES = 8,  // CJ goes where it takes him\n};\n')
    f.write('struct Emote {\n    uint16_t id;\n    Kind kind;\n    const char* ru;\n    const char* en;\n    const char* block;\n')
    f.write('    const char* in;    // played once first\n    const char* main;\n    const char* out;   // played once as it is stopped\n')
    f.write("    uint8_t flags;\n    const char* outBlock;  // out's block when not block (getting up with the game's own)\n")
    f.write("    const char* other;  // a pair: what the other player plays (null: main too)\n")
    f.write("    float apart;        // a pair: metres between the two, face to face\n")
    f.write("    const char* pack;   // PACKS: its file (kPacks)\n};\n\n")
    f.write('constexpr Emote kEmotes[] = {\n')
    for r in rows:
        eid, kind, ru, en, block, a_in, main, a_out, flags, out_block, other, apart = r[:12]
        pack = '"%s"' % r[12] if len(r) > 12 else 'nullptr'
        f.write('    {%d, %s, "%s", "%s", %s, %s, %s, %s, %s, %s, %s, %s, %s},\n' % (eid, kind, ru, en, block, a_in, main, a_out,
                                                                              flags, out_block, other, apart, pack))
    f.write('};\n\n')
    f.write('// the packs: file (assets/coop/packs/<file>.ifp), title, author (the list shows "title \u00b7 author" over its rows)\n')
    f.write('struct Pack {\n    const char* file;\n    const char* ru;\n    const char* en;\n    const char* author;\n};\n')
    f.write('constexpr Pack kPacks[] = {\n')
    for file, ru, en, author in packs:
        f.write('    {"%s", "%s", "%s", "%s"},\n' % (file, ru, en, author))
    f.write('};\n\n}  // namespace coop::anims\n')
print(len(rows), 'emotes')
