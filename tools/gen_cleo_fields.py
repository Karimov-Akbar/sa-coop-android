"""Where the fields of the game's things lie in its 32-bit builds (2.00, what a CLEO script counts by) and in this one:
src/android/features/cleo/CleoFields.inc, read by CleoMemory.cpp. A script that reads a car's health at +0x504 of the
32-bit CVehicle gets the health here.

    python -I tools/gen_cleo_fields.py <aarch64.txt> <armv7a.txt>

The two texts are clang's own record layouts (-fsyntax-only -Xclang -fdump-record-layouts) of one source that takes sizeof
of the classes below, once for aarch64-linux-android28 and once for armv7a-linux-androideabi28, with the class
descriptions of AML's plugin SDK. Only numbers come out of them. A field is found in both by its name.
"""
import re
import sys
from pathlib import Path

OUT = Path(__file__).resolve().parent.parent / 'src/android/features/cleo/CleoFields.inc'
SCALARS = {'float': 4, 'int': 4, 'unsigned int': 4, 'short': 2, 'unsigned short': 2, 'char': 1, 'unsigned char': 1, 'signed char': 1,
           '_Bool': 1, 'bool': 1, 'u32': 4, 'i32': 4, 'u16': 2, 'i16': 2, 'u8': 1, 'i8': 1, 'double': 8, 'long long': 8, 'unsigned long long': 8,
           'eCamMode': 2, 'eWeaponType': 4, 'eWeaponState': 4, 'ePedState': 4, 'eMoveState': 4, 'eVehicleHandlingModelFlags': 4, 'RwRGBA': 4}
# our records: the class (the longest kind of the thing), and what a pointer to such a class leads to
RECORDS = [('PED', 'CPed'), ('VEHICLE', 'CVehicle'), ('AUTOMOBILE', 'CAutomobile'), ('BIKE', 'CBike'), ('OBJECT', 'CObject'), ('BUILDING', 'CEntity'),
           ('MATRIX', 'CMatrix'), ('PLAYER_DATA', 'CPlayerData'), ('INTELLIGENCE', 'CPedIntelligence'), ('HANDLING', 'tHandlingData'), ('CAMERA', 'CCamera'),
           ('WEAPON_INFO', 'CWeaponInfo')]
LEADS = {'CPed': 'THING', 'CCopPed': 'THING', 'CPlayerPed': 'THING', 'CVehicle': 'THING', 'CAutomobile': 'THING', 'CObject': 'THING', 'CEntity': 'THING', 'CPhysical': 'THING',
         'CMatrix': 'MATRIX', 'CPlayerData': 'PLAYER_DATA', 'CPedIntelligence': 'INTELLIGENCE', 'tHandlingData': 'HANDLING'}


def load(path):
    out, cur, name = {}, None, None
    for line in open(path, encoding='utf-8', errors='replace'):
        line = line.rstrip('\n')
        if line.startswith('*** Dumping AST'):
            cur = None
            continue
        m = re.match(r'\s*(\d+)(?::(\d+)-(\d+))? \|( +)(.*)$', line)
        if m:
            off, bits, indent, what = int(m[1]), m[2], len(m[4]), re.sub(r' \((primary )?(virtual )?base\)', '', m[5].rstrip())
            if cur is None:
                name = re.sub(r' \(empty\)$', '', re.sub(r'^(class|struct|union) ', '', what))
                cur, stack = [], []
                out[name] = cur
                continue
            while stack and stack[-1][0] >= indent:
                stack.pop()
            aggregate = re.match(r'^(class|struct|union) ', what)
            if aggregate:
                k = re.match(r'^(?:class|struct|union) (.*?(?:\)|[\w>\]]))(?: (\w+))?$', what)
                kind, field = (k[1], k[2] or '') if k else (what, '')
            else:
                k = re.match(r'^(.*?)\s*\b([A-Za-z_]\w*)$', what)
                kind, field = (k[1], k[2]) if k else (what, '')
            path_ = '.'.join([x[1] for x in stack if x[1]] + ([field] if field else []))
            cur.append((off, bits, kind, path_, bool(aggregate)))
            if aggregate:
                stack.append((indent, field))
            continue
        m = re.match(r'\s*\| \[sizeof=(\d+)', line)
        if m and cur is not None:
            out[name + '#'], cur = int(m[1]), None
    return out


def leaves(all_, name, base=0, prefix=''):
    """(offset, size, pointer's class or None, path) of every field, arrays of records taken apart; bit fields as their bytes"""
    for off, bits, kind, path, aggregate in all_[name]:
        if aggregate or 'vtable pointer' in kind or not path:
            continue
        at, full = base + off, prefix + path
        array = re.match(r'^(.*?)\s*((?:\[\d+\])+)$', kind)
        dims, one = [], kind
        if array:
            one, dims = array[1].strip(), [int(x) for x in re.findall(r'\d+', array[2])]
        count = 1
        for n in dims:
            count *= n
        if bits is not None:
            yield at, 1, None, full + f'@{bits}'
        elif one.endswith('*') or '(*' in one:
            for i in range(count):
                yield at + i * POINTER[id(all_)], POINTER[id(all_)], one.rstrip('* ').replace('const ', ''), f'{full}[{i}]'
        elif one in SCALARS or one.startswith('e'):  # an enumeration: 4 bytes unless it is told above
            size = SCALARS.get(one, 4)
            yield at, size * count, None, full
        elif one in all_:
            for i in range(count):
                yield from leaves(all_, one, at + i * all_[one + '#'], f'{full}[{i}].')


def main():
    a64, a32 = load(sys.argv[1]), load(sys.argv[2])
    POINTER[id(a64)], POINTER[id(a32)] = 8, 4
    rows = []
    for record, name in RECORDS:
        old = {}
        for off, size, leads, path in leaves(a32, name):
            old.setdefault(path, (off, size, leads))
        byte, pointers = {}, {}
        for off, size, leads, path in leaves(a64, name):
            if path not in old:
                continue
            o, n, _ = old[path]
            if leads is not None:
                pointers.setdefault(o, (off, LEADS.get(leads, 'OTHER')))
            else:
                for i in range(min(size, n)):
                    byte.setdefault(o + i, off + i)
        for o in pointers:
            for i in range(4):
                byte.pop(o + i, None)
        at = sorted(byte)
        while at:
            start = at[0]
            n = 1
            while n < len(at) and at[n] == start + n and byte[at[n]] == byte[start] + n:
                n += 1
            rows.append((record, start, n, byte[start], 'NO'))
            at = at[n:]
        rows += [(record, o, 4, off, leads if leads in ('THING', 'OTHER') else f'R({leads})') for o, (off, leads) in pointers.items()]
        print(record, name, a32[name + '#'], '->', a64[name + '#'], len(byte), 'bytes', len(pointers), 'pointers')
    order = {r: i for i, (r, _) in enumerate(RECORDS)}
    rows.sort(key=lambda r: (order[r[0]], r[1]))
    lines = ['// tools/gen_cleo_fields.py: {record, offset in the 32-bit builds, bytes, offset here, what a pointer there leads to}']
    line = ''
    for record, o, n, off, leads in rows:
        cell = f'{{{record}, {o:#x}, {n:#x}, {off:#x}, {leads}}},'
        if len(line) + len(cell) + 1 > 124:
            lines.append(line)
            line = ''
        line += (' ' if line else '') + cell
    lines.append(line)
    OUT.write_text('\n'.join(lines) + '\n', encoding='utf-8')
    print(len(rows), 'rows')


POINTER = {}
if __name__ == '__main__':
    main()
