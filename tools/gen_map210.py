"""2.10's libGTASA.so (arm64) against 2.11.311's libGame.so -> src/android/features/aml-compat/Map210.cpp: the places of
2.10 that AML mods name by number, in this build. Only what a name carries over (docs/ARCHITECTURE.md, "Моды AML для
2.10"): a function's start, a variable (and a place in it), a slot of the GOT, a call (the k-th call of a function to
the same name, when both builds make as many). Code inside a function is not matched: 2.11.311 is built by another
compiler, its registers and order are other.

    python -I tools/gen_map210.py <libGTASA.so 2.10 arm64> <libGame.so 2.11.311> src/android/features/aml-compat/Map210.cpp
"""
import struct
import sys
from collections import defaultdict

SHT_SYMTAB, SHT_DYNSYM, SHT_RELA = 2, 11, 4
STT_OBJECT, STT_FUNC = 1, 2
R_ABS64, R_GLOB_DAT, R_JUMP_SLOT, R_RELATIVE = 257, 1025, 1026, 1027


class Elf:
    def __init__(self, path):
        self.d = open(path, "rb").read()
        d = self.d
        assert d[:4] == b"\x7fELF" and d[4] == 2, path
        shoff, = struct.unpack_from("<Q", d, 0x28)
        shentsize, shnum, shstrndx = struct.unpack_from("<HHH", d, 0x3A)
        phoff, = struct.unpack_from("<Q", d, 0x20)
        phentsize, phnum = struct.unpack_from("<HH", d, 0x36)
        self.loads = []
        for i in range(phnum):
            p_type, _, p_offset, p_vaddr, _, p_filesz, p_memsz, _ = struct.unpack_from("<IIQQQQQQ", d, phoff + i * phentsize)
            if p_type == 1:
                self.loads.append((p_vaddr, p_offset, p_filesz, p_memsz))
        secs = []
        for i in range(shnum):
            secs.append(struct.unpack_from("<IIQQQQIIQQ", d, shoff + i * shentsize))
        names = secs[shstrndx]
        self.sec = {}
        self.secs = []
        for s in secs:
            n = d[names[4] + s[0]:d.index(b"\0", names[4] + s[0])].decode()
            self.sec[n] = s
            self.secs.append((n, s))
        self.span = max(v + m for v, _, _, m in self.loads)

    def word(self, vaddr):
        for v, o, f, _ in self.loads:
            if v <= vaddr < v + f:
                return struct.unpack_from("<I", self.d, o + vaddr - v)[0]
        return 0

    def range_of(self, name):
        s = self.sec.get(name)
        return (s[3], s[3] + s[5]) if s else (0, 0)

    def symbols(self, kind):
        """[(name, value, size, type, bind)] of .symtab or .dynsym, defined ones."""
        out = []
        for n, s in self.secs:
            if s[1] != kind:
                continue
            strtab = self.secs[s[6]][1]
            for i in range(1, s[5] // 24):
                st_name, st_info, _, st_shndx, st_value, st_size = struct.unpack_from("<IBBHQQ", self.d, s[4] + i * 24)
                if st_shndx == 0 or st_value == 0:
                    continue
                nm = self.d[strtab[4] + st_name:self.d.index(b"\0", strtab[4] + st_name)].decode("latin1")
                out.append((nm, st_value, st_size, st_info & 15, st_info >> 4))
        return out

    def relocs(self):
        """{offset: (type, symbol name or None, addend)} of every RELA section (symbols from .dynsym)."""
        dyn = self.sec[".dynsym"]
        strtab = self.secs[dyn[6]][1]

        def symname(i):
            st_name, = struct.unpack_from("<I", self.d, dyn[4] + i * 24)
            return self.d[strtab[4] + st_name:self.d.index(b"\0", strtab[4] + st_name)].decode("latin1").split("@")[0]
        out = {}
        for n, s in self.secs:
            if s[1] != SHT_RELA:
                continue
            for i in range(s[5] // 24):
                r_offset, r_info, r_addend = struct.unpack_from("<QQq", self.d, s[4] + i * 24)
                t, si = r_info & 0xFFFFFFFF, r_info >> 32
                out[r_offset] = (t, canon(symname(si)) if si else None, r_addend)
        return out


def canon(name):
    """2.11.311 has GxtChar as short where 2.10 had unsigned short: CFont::PrintString(float, float, unsigned short*) is
    ...EffPt in 2.10 and ...EffPs here (55 functions). Names are matched in this form on both sides."""
    if not name or not name.startswith("_Z"):
        return name
    return name.replace("PKt", "PKs").replace("Pt", "Ps")


def sx(v, bits):
    return v - (1 << bits) if (v >> (bits - 1)) & 1 else v


class Lib:
    def __init__(self, path, local_names):
        self.e = Elf(path)
        syms = self.e.symbols(SHT_SYMTAB if local_names and ".symtab" in self.e.sec else SHT_DYNSYM)
        dyn = self.e.symbols(SHT_DYNSYM)
        # one canonical name per symbol; two symbols of one build that meet in it are left out
        seen = {}
        for n, v, *_ in syms:
            seen.setdefault(canon(n), set()).add(v)
        clash = {c for c, vs in seen.items() if len(vs) > 1}
        syms = [(canon(n),) + tuple(r) for n, *r in syms if canon(n) not in clash]
        dyn = [(canon(n),) + tuple(r) for n, *r in dyn if canon(n) not in clash]
        self.exported = {n for n, *_ in dyn}
        self.funcs = sorted({(v, sz, n) for n, v, sz, t, b in syms if t == STT_FUNC and sz > 0})
        self.objects = sorted({(v, sz, n) for n, v, sz, t, b in syms if t == STT_OBJECT and sz > 0})
        self.func_by_name, self.obj_by_name = {}, {}
        for v, sz, n in self.funcs:
            self.func_by_name.setdefault(n, (v, sz))
        for v, sz, n in self.objects:
            self.obj_by_name.setdefault(n, (v, sz))
        self.start_name = {v: n for v, sz, n in self.funcs}
        self.rel = self.e.relocs()
        self.plt = self.e.range_of(".plt")
        self.got = [self.e.range_of(".got"), self.e.range_of(".got.plt")]

    def in_got(self, off):
        return any(a <= off < b for a, b in self.got)

    def plt_name(self, t):
        lo, hi = self.plt
        if not (lo <= t < hi):
            return None
        w0, w1 = self.e.word(t), self.e.word(t + 4)
        if (w0 & 0x9F000000) != 0x90000000 or (w1 & 0xFFC00000) != 0xF9400000:
            return None
        imm = sx((((w0 >> 5) & 0x7FFFF) << 2) | ((w0 >> 29) & 3), 21)
        slot = (t & ~0xFFF) + (imm << 12) + ((w1 >> 10) & 0xFFF) * 8
        r = self.rel.get(slot)
        return r[1] if r else None

    def target_name(self, t):
        return self.plt_name(t) or self.start_name.get(t)

    def calls(self, fa, fs):
        out = []
        for a in range(fa, fa + fs, 4):
            w = self.e.word(a)
            if (w & 0x7C000000) != 0x14000000:
                continue
            t = a + sx(w & 0x3FFFFFF, 26) * 4
            if fa <= t < fa + fs:
                continue
            n = self.target_name(t)
            if n:
                out.append((a, w >> 31, n))
        return out


def unique(pairs):
    """2.10's place -> this build's, sorted; a place two names give two different places here is left out (C1/C2
    constructors share their code in one build and not in the other)"""
    seen = {}
    for a, b in pairs:
        seen.setdefault(a, set()).add(b)
    return sorted((a, next(iter(bs))) for a, bs in seen.items() if len(bs) == 1)


def build(p210, p211):
    old, new = Lib(p210, True), Lib(p211, False)
    funcs = unique((v, new.func_by_name[n][0]) for v, sz, n in old.funcs if n in new.func_by_name and n in new.exported)
    objects = []
    for v, sz, n in old.objects:
        if n in new.obj_by_name and n in new.exported:
            nv, nsz = new.obj_by_name[n]
            objects.append((v, min(sz, nsz), nv))
    # one variable per place: two names at one start with two places here, or one inside another, are left out
    by_start = {}
    for o in objects:
        by_start.setdefault(o[0], set()).add(o)
    kept = []
    for start in sorted(by_start):
        if len(by_start[start]) != 1:
            continue
        o = next(iter(by_start[start]))
        if kept and kept[-1][0] + kept[-1][1] > o[0]:
            continue
        kept.append(o)
    objects = kept
    # GOT slots: by the symbol (same kind of relocation), or by where a RELATIVE one points
    new_slots = defaultdict(list)
    for off, (t, n, a) in new.rel.items():
        if n and new.in_got(off):
            new_slots[(t, n)].append(off)
    func_of = dict(funcs)
    slots, named = [], []
    for off, (t, n, a) in sorted(old.rel.items()):
        if not old.in_got(off):
            continue
        if n:
            there = new_slots.get((t, n)) or new_slots.get((R_GLOB_DAT if t == R_JUMP_SLOT else R_JUMP_SLOT, n))
            if there:
                slots.append((off, there[0], 0))
            elif n in new.exported and (n in new.func_by_name or n in new.obj_by_name):
                slots.append((off, (new.func_by_name.get(n) or new.obj_by_name.get(n))[0], 1))
            else:
                named.append((off, n))  # another library's: by its name at the start
        elif t == R_RELATIVE:
            to = func_of.get(a)
            if to is None:
                for v, sz, nv in objects:
                    if v <= a < v + sz:
                        to = nv + (a - v)
                        break
            if to is not None:
                slots.append((off, to, 1))
    # slots of tables (vtables and the like): the same place in the same-named object, when it holds a pointer to the same
    # name in both builds (a class with a virtual inserted in 2.11.311 has its later slots elsewhere: those fail the name)
    def target(lib, t, n, a):
        if n:
            return n
        if t == R_RELATIVE:
            return lib.start_name.get(a)
        return None
    new_rel_name = {off: target(new, t, n, a) for off, (t, n, a) in new.rel.items() if not new.in_got(off)}
    by_obj = {v: (sz, n) for v, sz, n in old.objects}
    ostarts = sorted(by_obj)
    import bisect
    for off, (t, n, a) in sorted(old.rel.items()):
        if old.in_got(off) or t not in (R_ABS64, R_RELATIVE):
            continue
        i = bisect.bisect_right(ostarts, off) - 1
        if i < 0:
            continue
        ov = ostarts[i]
        osz, on = by_obj[ov]
        if not (ov <= off < ov + osz) or on not in new.obj_by_name or on not in new.exported:
            continue
        nv, nsz = new.obj_by_name[on]
        if off - ov >= nsz:  # past the end of this build's (a virtual added at the end is checked by its name below)
            continue
        name = target(old, t, n, a)
        there = nv + (off - ov)
        if name and new_rel_name.get(there) == name:
            slots.append((off, there, 0))
    slots.sort()
    # calls: the k-th to a name in a function, when both builds have as many
    calls = []
    for v, sz, n in old.funcs:
        g = new.func_by_name.get(n)
        if not g or n not in new.exported:
            continue
        c10 = old.calls(v, sz)
        if not c10:
            continue
        c11 = new.calls(*g)
        by10, by11 = defaultdict(list), defaultdict(list)
        for a, k, nm in c10:
            by10[(k, nm)].append(a)
        for a, k, nm in c11:
            by11[(k, nm)].append(a)
        for key, sites in by10.items():
            there = by11.get(key, [])
            if len(there) == len(sites):
                calls.extend(zip(sites, there))
    calls = unique(calls)
    return old, new, funcs, objects, slots, named, calls


def emit(out, old, new, funcs, objects, slots, named, calls):
    got = sorted(old.got)
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        f.write("// Generated by tools/gen_map210.py from libGTASA.so 2.10 (arm64) and libGame.so 2.11.311: do not edit.\n")
        f.write("// %d functions, %d variables, %d slots of the GOT (%d more by name), %d calls.\n"
                % (len(funcs), len(objects), len(slots), len(named), len(calls)))
        f.write('#include "features/aml-compat/Map210.h"\n\nnamespace coop::amlcompat::map210 {\n\n')
        f.write("const uint32_t kSpan = 0x%X;\n" % ((old.e.range_of(".bss")[1] + 0xFFF) & ~0xFFF))
        f.write("const uint32_t kGot[2][2] = {{0x%X, 0x%X}, {0x%X, 0x%X}};\n" % (got[0] + got[1]))

        def table(decl, rows, fmt, per):
            f.write(decl + " = {\n")
            for i in range(0, len(rows), per):
                f.write("    " + " ".join(fmt % r for r in rows[i:i + per]) + "\n")
            f.write("};\n")
        table("const uint32_t kFuncs[][2]", funcs, "{0x%X, 0x%X},", 6)
        f.write("const size_t kFuncCount = sizeof kFuncs / sizeof kFuncs[0];\n")
        table("const uint32_t kObjects[][3]", objects, "{0x%X, 0x%X, 0x%X},", 4)
        f.write("const size_t kObjectCount = sizeof kObjects / sizeof kObjects[0];\n")
        table("const uint32_t kSlots[][3]", slots, "{0x%X, 0x%X, %d},", 5)
        f.write("const size_t kSlotCount = sizeof kSlots / sizeof kSlots[0];\n")
        f.write("const Named kNamedSlots[] = {\n")
        for off, n in named:
            f.write('    {0x%X, "%s"},\n' % (off, n))
        f.write("};\nconst size_t kNamedSlotCount = sizeof kNamedSlots / sizeof kNamedSlots[0];\n")
        table("const uint32_t kCalls[][2]", calls, "{0x%X, 0x%X},", 6)
        f.write("const size_t kCallCount = sizeof kCalls / sizeof kCalls[0];\n")
        f.write("\n}  // namespace coop::amlcompat::map210\n")


if __name__ == "__main__":
    p210, p211, out = sys.argv[1:4]
    r = build(p210, p211)
    emit(out, *r)
    _, _, funcs, objects, slots, named, calls = r
    print("functions %d, variables %d, slots %d (+%d by name), calls %d" % (len(funcs), len(objects), len(slots), len(named), len(calls)))
