"""tools/scm_map.py's pairs -> src/android/shared/game/VarMap.cpp: the PC's story variables the phone takes from a PC
host's world, and gives a PC partner as the host. Only values (a handle names a thing of the host's world, nothing here), each phone variable claimed by
one PC variable alone, and pairs most of their votes agree on (three of four).

    python -I tools/gen_varmap.py <varmap.txt> src/android/shared/game/VarMap.cpp
"""
import sys
from collections import Counter

src, out = sys.argv[1], sys.argv[2]
rows = [l.split() for l in open(src, encoding='utf-8') if l.strip()]
rows = [(int(a), int(b), int(n), int(t), k) for a, b, n, t, k in rows]
claimed = Counter(r[1] for r in rows)
PC_END, PHONE_END = 0xAB20, 0xC03C  # the variables' space of main.scm (PC) and mainv1.scm (2.11.311)
keep = [r for r in rows if r[4] == 'v' and claimed[r[1]] == 1 and r[2] * 4 >= r[3] * 3 and 8 <= r[0] < PC_END and 8 <= r[1] < PHONE_END]
with open(out, 'w', encoding='utf-8', newline='\n') as f:
    f.write("// The PC's main.scm story variables against the phone's mainv1.scm (tools/scm_map.py, tools/gen_varmap.py): byte\n")
    f.write("// offsets in the scripts' space, values only. %d of %d pairs.\n" % (len(keep), len(rows)))
    f.write('#include "shared/game/VarMap.h"\n\nnamespace coop::game {\n')
    f.write('const uint32_t kPcGlobalsEnd = 0x%X, kPhoneGlobalsEnd = 0x%X;\n' % (PC_END, PHONE_END))
    f.write('const uint16_t kVarMap[][2] = {\n')
    for i in range(0, len(keep), 8):
        f.write('    ' + ' '.join('{%d, %d},' % (r[0], r[1]) for r in keep[i:i + 8]) + '\n')
    f.write('};\nconst size_t kVarMapCount = sizeof kVarMap / sizeof kVarMap[0];\n\n}  // namespace coop::game\n')
print(len(keep), 'of', len(rows))
