"""peds.ide of GTA SA (the PC's, the same data as the phone's) -> the phone's table of standard skins 7-288."""
import sys

src, out = sys.argv[1], sys.argv[2]
groups = {'CIVFEMALE': 'WOMEN', 'PROSTITUTE': 'WOMEN', 'COP': 'SERVICE', 'MEDIC': 'SERVICE', 'FIREMAN': 'SERVICE'}
rows = []
peds = False
for raw in open(src, encoding='latin-1'):
    line = raw.split('#')[0].strip()
    low = line.lower()
    if low == 'peds':
        peds = True
        continue
    if low == 'end':
        peds = False
        continue
    if not peds or not line:
        continue
    parts = [p.strip() for p in line.split(',')]
    if len(parts) < 4:
        continue
    model = int(parts[0])
    if not 7 <= model <= 288:
        continue
    name, ptype = parts[1], parts[3].upper()
    assert name.replace('_', '').isalnum(), name
    group = groups.get(ptype, 'GANGS' if ptype.startswith('GANG') else 'MEN')
    rows.append((model, group, name))
assert len(rows) > 200, len(rows)
with open(out, 'w', encoding='utf-8', newline='\n') as f:
    f.write('#pragma once\n')
    f.write('// The game\'s own people a player can wear (models 7-288, the PC\'s skins window): made from data\\peds.ide of the\n')
    f.write('// game (gen_skins.py of the port\'s session; the phone\'s data is the PC\'s). The group as the PC\'s GroupOf: by the\n')
    f.write('// ped type, women (CIVFEMALE, PROSTITUTE), gangs (GANG1-10), the service (COP, MEDIC, FIREMAN), men the rest.\n')
    f.write('#include <cstdint>\n\nnamespace coop::skins {\n\n')
    f.write('enum Group : uint8_t { MEN, WOMEN, GANGS, SERVICE, GROUPS };\n')
    f.write('struct StandardSkin {\n    int16_t model;\n    Group group;\n    const char* name;\n};\n\n')
    f.write('constexpr StandardSkin kStandard[] = {\n')
    for model, group, name in rows:
        f.write('    {%d, %s, "%s"},\n' % (model, group, name))
    f.write('};\n\n}  // namespace coop::skins\n')
print(len(rows), 'skins')
