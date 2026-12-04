"""Print one function of libGame.so (2.11.311) from the llvm-objdump listing, with names for calls, globals and GOT slots.

python -I tools/fnasm.py <symbol | substring | 0xADDR> [--max N]

REA on Windows opens no ELF (its Ghidra takes PE only), so the mobile game is read off the NDK's llvm-objdump. The
inputs lie in E:/GTA COOP Tests/android: libGame-2.11.311.asm (llvm-objdump -d of the APK's libGame.so),
libGame-2.11.311-relocs.txt (llvm-readelf -r --wide: the GOT slots' symbols) and the export list (address, size, kind,
name). A GOT slot of a relative relocation is named by the address it holds in the file.
"""
import bisect
import re
import sys
from pathlib import Path

DATA = Path('E:/GTA COOP Tests/android')
SO = DATA / 'apk-2.11.311-mod/lib/arm64-v8a/libGame.so'
EXPORTS = DATA / 'libGame-2.11.311-exports.txt'
ASM = DATA / 'libGame-2.11.311.asm'
RELOCS = DATA / 'libGame-2.11.311-relocs.txt'
# section file deltas (vaddr - file offset) from llvm-readelf -S
DELTAS = [(0x000000, 0x81a470, 0), (0x81a470, 0x853c78, 0x4000), (0x853c78, 0x88ec00, 0x8000)]


def load_exports():
    funcs, objs, by_name = [], [], {}
    for line in EXPORTS.read_text(encoding='utf-8', errors='replace').splitlines():
        parts = line.split(None, 3)
        if len(parts) < 4 or not parts[0].startswith('0x'):
            continue
        addr, size, kind, name = int(parts[0], 16), int(parts[1]), parts[2], parts[3].strip()
        by_name.setdefault(name, (addr, size, kind))
        (funcs if kind == 'F' else objs).append((addr, size, name))
    funcs.sort()
    objs.sort()
    return funcs, objs, by_name


def load_relocs():
    got = {}
    for line in RELOCS.read_text(encoding='utf-8', errors='replace').splitlines():
        m = re.match(r'^([0-9a-f]{16})\s+[0-9a-f]{16}\s+(R_AARCH64_\w+)\s*(?:([0-9a-f]{16})\s+(\S+))?', line)
        if m:
            got[int(m.group(1), 16)] = (m.group(2), m.group(4), int(m.group(3), 16) if m.group(3) else None)
    return got


def containing(table, addr):
    i = bisect.bisect_right(table, (addr, 1 << 62, '')) - 1
    if i >= 0:
        a, size, name = table[i]
        if a <= addr < a + max(size, 1):
            return name, addr - a
    return None, None


def name_of(addr, funcs, objs):
    for table in (funcs, objs):
        n, off = containing(table, addr)
        if n:
            return n if off == 0 else f'{n}+{off:#x}'
    return None


def read_u64(blob, vaddr):
    for lo, hi, delta in DELTAS:
        if lo <= vaddr < hi:
            off = vaddr - delta
            return int.from_bytes(blob[off:off + 8], 'little')
    return None


def main():
    args = sys.argv[1:]
    mx = 0
    if '--max' in args:
        i = args.index('--max')
        mx = int(args[i + 1], 0)
        del args[i:i + 2]
    query = args[0]
    funcs, objs, by_name = load_exports()
    got = load_relocs()
    blob = SO.read_bytes()
    if query.startswith('0x'):
        start = int(query, 16)
        n, off = containing(funcs, start)
        size = mx or 0x200
        title = f'{query} in {n}+{off:#x}' if n else query
    elif query in by_name:
        start, size, _ = by_name[query]
        title = query
    else:
        cands = [n for n in by_name if query in n and by_name[n][2] == 'F']
        if len(cands) != 1:
            print('candidates:' if cands else 'no match', *cands[:60], sep='\n  ')
            return
        title = cands[0]
        start, size, _ = by_name[title]
    if mx:
        size = mx
    print(f'== {title} @ {start:#x} size {size}')
    lines = ASM.read_text(encoding='utf-8', errors='replace').splitlines()
    addrs = []
    idx = []
    for i, l in enumerate(lines):
        m = re.match(r'^\s*([0-9a-f]+):', l)
        if m:
            addrs.append(int(m.group(1), 16))
            idx.append(i)
    k = bisect.bisect_left(addrs, start)
    regs = {}
    while k < len(addrs) and addrs[k] < start + size:
        l = lines[idx[k]]
        text = l.split(':', 1)[1].strip()
        note = ''
        m = re.match(r'(bl|b|b\.\w+|cbz|cbnz|tbz|tbnz)\s+.*?0x([0-9a-f]+)', text)
        if m and m.group(1) in ('bl', 'b'):
            t = int(m.group(2), 16)
            nm = name_of(t, funcs, objs)
            if '@plt' not in text and nm:
                note = nm
        m = re.match(r'adrp\s+(x\d+),\s*0x([0-9a-f]+)', text)
        if m:
            regs[m.group(1)] = int(m.group(2), 16)
        else:
            m = re.match(r'add\s+(x\d+),\s*(x\d+),\s*#0x([0-9a-f]+)$', text) or re.match(r'add\s+(x\d+),\s*(x\d+),\s*#(\d+)$', text)
            if m and m.group(2) in regs:
                v = int(m.group(3), 16) if text.endswith(m.group(3)) and '0x' in text else int(m.group(3))
                a = regs[m.group(2)] + v
                nm = name_of(a, funcs, objs)
                note = f'&{a:#x}' + (f' {nm}' if nm else '')
                regs[m.group(1)] = a
            else:
                m = re.match(r'ldr\s+(\w+),\s*\[(x\d+)(?:,\s*#(0x[0-9a-f]+|\d+))?\]', text)
                if m and m.group(2) in regs:
                    off = int(m.group(3), 0) if m.group(3) else 0
                    a = regs[m.group(2)] + off
                    if a in got:
                        typ, sym, val = got[a]
                        if typ == 'R_AARCH64_RELATIVE':
                            v = read_u64(blob, a)
                            nm = name_of(v, funcs, objs) if v else None
                            note = f'GOT[{a:#x}] -> {v:#x}' + (f' {nm}' if nm else '')
                        else:
                            note = f'GOT[{a:#x}] -> {sym}' + (f' ({val:#x})' if val else '')
                    else:
                        nm = name_of(a, funcs, objs)
                        note = f'[{a:#x}]' + (f' {nm}' if nm else '')
                # a write to a tracked register ends its tracking
                d = re.match(r'\w+(?:\.\w+)?\s+(x\d+|w\d+)', text)
                if d and not text.startswith(('str', 'stp', 'cmp', 'cbz', 'cbnz', 'tbz', 'tbnz', 'b')):
                    r = 'x' + d.group(1)[1:]
                    if not text.startswith('add') or r not in regs or not note:
                        regs.pop(r, None)
        print(f'{addrs[k]:8x}: {text}' + (f'    ; {note}' if note else ''))
        k += 1


if __name__ == '__main__':
    main()
