"""The global variables of the PC's main.scm against the phone's mainv1.scm: the same story compiled twice, the variables
numbered otherwise (10 950 against 12 301). Both scripts are cut into commands (the number of each command's parameters
from Sanny Builder's library, sannybuilder/library: sa.json, sa_mobile.json), the code of each mission and of MAIN is
lined up command by command (difflib on the commands with their kinds of parameters), and the global variables the
lined-up commands name pair up. A pair counts by its votes: the PC's variable goes to the phone's one most commands say.

    python -I tools/scm_map.py <main.scm> <mainv1.scm> <sa.json> <sa_mobile.json> <out.txt>

out.txt: "pc_offset phone_offset votes all kind" per line (offsets in bytes, as the scripts address them; kind v: a value,
h: a handle of the world, an entity's, a blip's, a pickup's... which means nothing in another game's world). A handle is
a variable the library's commands give or take as one (Char, Car, Blip, Pickup...), or one copied to or from one. The
elements of a global array pair by its first one and its size.
"""
import difflib
import json
import struct
import sys
from collections import Counter, defaultdict

# parameter types of the SCM (gta-reversed eScriptParameterType)
SIZES = {0x01: 4, 0x02: 2, 0x03: 2, 0x04: 1, 0x05: 2, 0x06: 4, 0x07: 6, 0x08: 6, 0x09: 8, 0x0A: 2, 0x0B: 2, 0x0C: 6,
         0x0D: 6, 0x0F: 16, 0x10: 2, 0x11: 2, 0x12: 6, 0x13: 6}
GLOBAL, GLOBAL_ARRAY, GLOBAL_TEXT, GLOBAL_TEXT_ARRAY, GLOBAL_LONG, GLOBAL_LONG_ARRAY = 0x02, 0x07, 0x0A, 0x0C, 0x10, 0x12


# the phone's own commands the library has not (their parameters read off mainv1.scm's bytes, 22.11.2026)
PHONE_EXTRA = {0x0A91: (0, False, set()), 0x0A92: (8, False, set()), 0x0A93: (9, False, set())}


# the library's types of handles to the world's things
HANDLE_TYPES = {'Char', 'Car', 'Object', 'Blip', 'Heli', 'Pickup', 'Group', 'Searchlight', 'Particle', 'Train', 'Menu', 'Plane',
                'Sequence', 'ScriptFire', 'Attractor', 'ScriptSound', 'DecisionMakerChar', 'DecisionMakerGroup',
                'CarGenerator', 'Boat', 'Checkpoint', 'Trailer', 'Sphere', 'User3DMarker', 'DecisionMaker', 'MenuGrid'}
TYPES = {}  # command -> the types of its parameters in order (inputs, then outputs)
COPIES = set()  # commands that copy one variable into another ($a = $b)


def library(path, extra=None, types=False):
    j = json.load(open(path, encoding='utf-8'))
    out = dict(extra or {})
    for ext in j['extensions']:
        if ext['name'] != 'default':
            continue
        for c in ext['commands']:
            ins = c.get('input') or []
            variadic = bool(ins) and ins[-1].get('type') == 'arguments'
            raw = {i for i, a in enumerate(ins) if a.get('type') == 'string128'}  # 128 bytes with no type tag
            out[int(c['id'], 16)] = (int(c['num_params']), variadic, raw)
            if types:
                code = int(c['id'], 16)
                TYPES[code] = [a.get('type') for a in ins + (c.get('output') or [])]
                name = c.get('name', '')
                if c['num_params'] == 2 and ('_TO_VAR' in name or '_TO_LVAR' in name) and name.startswith(('SET_', 'CSET_')):
                    COPIES.add(code)
    return out


class Script:
    def __init__(self, data, lib):
        self.d, self.lib = data, lib
        self.segments()

    def segments(self):
        d = self.d
        assert d[0:3] == b'\x02\x00\x01'
        seg2, = struct.unpack_from('<i', d, 3)
        self.globals_end = seg2  # the variables' space: from 8 to here
        seg3, = struct.unpack_from('<i', d, seg2 + 3)
        nmodels, = struct.unpack_from('<i', d, seg2 + 8)
        assert 0 < nmodels < 5000, nmodels
        p = seg3 + 8
        self.main_size, self.largest, self.nmissions, self.nexclusive = struct.unpack_from('<iiHH', d, p)
        p += 12
        p += 4  # the largest number of locals of a mission
        self.missions = list(struct.unpack_from('<%di' % self.nmissions, d, p))
        seg4, = struct.unpack_from('<i', d, seg3 + 3)
        self.code_start = self.find_code_start(seg4)

    def find_code_start(self, seg4):
        # segment 4: the streamed scripts (their names and sizes), segment 5 (unknown, a jump and a size), then MAIN's code
        d = self.d
        p = seg4
        nxt, = struct.unpack_from('<i', d, p + 3)
        p = nxt
        if d[p:p + 3] == b'\x02\x00\x01':  # segment 5
            p, = struct.unpack_from('<i', d, p + 3)
        if d[p:p + 3] == b'\x02\x00\x01':  # segment 6 on some builds
            p2, = struct.unpack_from('<i', d, p + 3)
            if 0 < p2 < len(d):
                p = p2
        return p

    def params(self, p, n, variadic, raw=frozenset()):
        """[(type, value)] and the end"""
        d = self.d
        out = []
        count = n - (1 if variadic else 0)
        def one(p):
            t = d[p]
            if t == 0x0E:
                ln = d[p + 1]
                return (t, d[p + 2:p + 2 + ln]), p + 2 + ln
            if t in SIZES:
                sz = SIZES[t]
                raw = d[p + 1:p + 1 + sz]
                if t in (GLOBAL, 0x03, GLOBAL_TEXT, 0x0B, GLOBAL_LONG, 0x11):
                    return (t, struct.unpack_from('<H', raw)[0]), p + 1 + sz
                if t in (GLOBAL_ARRAY, 0x08, GLOBAL_TEXT_ARRAY, 0x0D, GLOBAL_LONG_ARRAY, 0x13):
                    off, idx, size, flags = struct.unpack_from('<HHBB', raw)
                    return (t, (off, idx, size, flags)), p + 1 + sz
                return (t, raw), p + 1 + sz
            return (0x09, d[p:p + 8]), p + 8  # an untyped 8-byte string
        for i in range(count):
            if i in raw:
                out.append((0x80, d[p:p + 128]))
                p += 128
                continue
            v, p = one(p)
            out.append(v)
        if variadic:
            while d[p] != 0:
                v, p = one(p)
                out.append(v)
            p += 1
        return out, p

    @staticmethod
    def code(data, lib):
        """a streamed script: its commands from 0 to its end (the rest of the last sector is zeros)"""
        s = Script.__new__(Script)
        s.d, s.lib = data, lib
        end = len(data)
        while end > 0 and data[end - 1] == 0:
            end -= 1
        return s.commands(0, end)

    def commands(self, start, end):
        d, lib = self.d, self.lib
        p, out = start, []
        while p < end:
            op, = struct.unpack_from('<H', d, p)
            code = op & 0x7FFF
            if code not in lib:
                raise ValueError('unknown command %04X at %X' % (code, p))
            n, variadic, raw = lib[code]
            ps, q = self.params(p + 2, n, variadic, raw)
            out.append((p, op, ps))
            p = q
        return out


def img(path):
    """an IMG archive of version 2 (VER2): name -> bytes of its .scm entries"""
    d = open(path, 'rb').read()
    assert d[:4] == b'VER2'
    n, = struct.unpack_from('<I', d, 4)
    out = {}
    for i in range(n):
        off, size, _, name = struct.unpack_from('<IHH24s', d, 8 + i * 32)
        name = name.split(b'\0')[0].decode('latin-1').lower()
        if name.endswith('.scm'):
            out[name] = d[off * 2048:(off + size) * 2048]
    return out


def shape(cmd):
    """what lines two commands up: the command and its parameters' kinds and literal values (not variables, not jumps)"""
    op, ps = cmd[1], cmd[2]
    parts = [op]
    for t, v in ps:
        if t in (GLOBAL, GLOBAL_TEXT, GLOBAL_LONG):
            parts.append(('g', t))
        elif t in (GLOBAL_ARRAY, GLOBAL_TEXT_ARRAY, GLOBAL_LONG_ARRAY):
            parts.append(('ga', t, v[2]))
        elif t in (0x03, 0x0B, 0x11):
            parts.append(('l', v))
        elif t == 0x01 and op & 0x7FFF in (0x0002, 0x004C, 0x004D, 0x0050, 0x004F, 0x0871, 0x0872):
            parts.append(('jump',))  # labels differ between builds
        else:
            parts.append((t, v if not isinstance(v, bytes) else bytes(v)))
    return tuple(parts)


def globals_of(cmd):
    out = []
    for t, v in cmd[2]:
        if t in (GLOBAL, GLOBAL_TEXT, GLOBAL_LONG):
            out.append(('v', v))
        elif t in (GLOBAL_ARRAY, GLOBAL_TEXT_ARRAY, GLOBAL_LONG_ARRAY):
            out.append(('v', v[0]))
            if v[3] & 0x80:  # the index is a global too (bit 7 of the array's flags; clear: a local)
                out.append(('v', v[1]))
    return out


ELEM = {GLOBAL_ARRAY: 4, GLOBAL_TEXT_ARRAY: 8, GLOBAL_LONG_ARRAY: 16}


def arrays_of(cmd):
    return [(v[0], v[2], ELEM[t]) for t, v in cmd[2] if t in ELEM]


def classify(cmds, handles, links):
    """the PC's handles: given or taken where the library says a handle; copies link two variables"""
    for _, op, ps in cmds:
        code = op & 0x7FFF
        types = TYPES.get(code, [])
        for i, (t, v) in enumerate(ps):
            off = v if t in (GLOBAL, GLOBAL_TEXT, GLOBAL_LONG) else v[0] if t in ELEM else None
            if off is not None and i < len(types) and types[i] in HANDLE_TYPES:
                handles.add(off)
        if code in COPIES and len(ps) == 2 and all(t == GLOBAL for t, _ in ps):
            links[ps[0][1]].add(ps[1][1])
            links[ps[1][1]].add(ps[0][1])


def pair(pc_cmds, ph_cmds, votes, arrays=None):
    a = [shape(c) for c in pc_cmds]
    b = [shape(c) for c in ph_cmds]
    sm = difflib.SequenceMatcher(None, a, b, autojunk=False)
    matched = 0
    for i, j, n in sm.get_matching_blocks():
        for k in range(n):
            ga, gb = globals_of(pc_cmds[i + k]), globals_of(ph_cmds[j + k])
            if len(ga) != len(gb):
                continue
            for (_, x), (_, y) in zip(ga, gb):
                votes[x][y] += 1
            if arrays is not None:
                for (xa, xs, xe), (ya, ys, ye) in zip(arrays_of(pc_cmds[i + k]), arrays_of(ph_cmds[j + k])):
                    if xe == ye:
                        arrays[xa][(ya, min(xs, ys), xe)] += 1
            matched += 1
    return matched


def main():
    pc_path, ph_path, pc_lib, ph_lib, out = sys.argv[1:6]
    pc_img, ph_img = (sys.argv[6], sys.argv[7]) if len(sys.argv) > 7 else (None, None)
    pc = Script(open(pc_path, 'rb').read(), library(pc_lib, types=True))
    ph = Script(open(ph_path, 'rb').read(), library(ph_lib, PHONE_EXTRA))
    print('PC: globals to %X, MAIN %X..%X, missions %d' % (pc.globals_end, pc.code_start, pc.main_size, pc.nmissions))
    print('phone: globals to %X, MAIN %X..%X, missions %d' % (ph.globals_end, ph.code_start, ph.main_size, ph.nmissions))
    votes = defaultdict(Counter)
    arrays = defaultdict(Counter)
    handles, links = set(), defaultdict(set)
    # MAIN
    pc_main = pc.commands(pc.code_start, pc.main_size)
    ph_main = ph.commands(ph.code_start, ph.main_size)
    m = pair(pc_main, ph_main, votes, arrays)
    classify(pc_main, handles, links)
    print('MAIN: %d and %d commands, %d lined up' % (len(pc_main), len(ph_main), m))
    total = 0
    for i in range(min(pc.nmissions, 135)):
        a_end = pc.missions[i + 1] if i + 1 < pc.nmissions else len(pc.d)
        b_end = ph.missions[i + 1] if i + 1 < ph.nmissions else len(ph.d)
        try:
            ca = pc.commands(pc.missions[i], a_end)
            cb = ph.commands(ph.missions[i], b_end)
        except ValueError as e:
            print('mission %d: %s' % (i, e))
            continue
        total += pair(ca, cb, votes, arrays)
        classify(ca, handles, links)
    print('missions: %d commands lined up' % total)
    if pc_img and ph_img:  # the streamed scripts (script.img, scriptv1.img): their code only, by their names
        a, b = img(pc_img), img(ph_img)
        streamed = 0
        for name in sorted(set(a) & set(b)):
            try:
                ca = Script.code(a[name], pc.lib)
                cb = Script.code(b[name], ph.lib)
            except ValueError as e:
                print('streamed %s: %s' % (name, e))
                continue
            streamed += pair(ca, cb, votes, arrays)
            classify(ca, handles, links)
        print('streamed scripts: %d in both, %d commands lined up' % (len(set(a) & set(b)), streamed))
    # a handle copied stays a handle
    todo = list(handles)
    while todo:
        x = todo.pop()
        for y in links.get(x, ()):
            if y not in handles:
                handles.add(y)
                todo.append(y)
    pairs = {}
    for x, c in votes.items():
        y, n = c.most_common(1)[0]
        pairs[x] = (y, n, sum(c.values()))
    # an array's elements by its first one (indexed by a variable, only the first is named by the commands)
    for x, c in arrays.items():
        (y, size, elem), n = c.most_common(1)[0]
        for i in range(1, size):
            px, py = x + i * elem, y + i * elem
            if px not in pairs:
                pairs[px] = (py, n, n)
                if x in handles:
                    handles.add(px)
    rows, doubtful = [], 0
    for x in sorted(pairs):
        y, n, allv = pairs[x]
        if n * 10 < allv * 9:
            doubtful += 1
        rows.append((x, y, n, allv, 'h' if x in handles else 'v'))
    with open(out, 'w', encoding='utf-8', newline='\n') as f:
        for row in rows:
            f.write('%d %d %d %d %s\n' % row)
    print('%d handles, %d values' % (sum(1 for r in rows if r[4] == 'h'), sum(1 for r in rows if r[4] == 'v')))
    used = sum(1 for x in range(8, pc.globals_end, 4))
    print('%d PC variables paired of %d, %d with under 90%% of their votes' % (len(rows), used, doubtful))


if __name__ == '__main__':
    main()
