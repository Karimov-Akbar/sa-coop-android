#include "shared/platform/elf/Elf.h"

#include <sys/mman.h>
#include <unistd.h>

#include <cstring>

namespace coop::elf {

namespace {

struct Search {
    const char* fileName;
    Library* out;
    bool found;
};

const char* BaseName(const char* path) {
    const char* slash = path ? strrchr(path, '/') : nullptr;
    return slash ? slash + 1 : path;
}

void ReadBuildId(const ElfW(Phdr)& ph, uintptr_t bias, Library& lib) {
    const uint8_t* p = (const uint8_t*)(bias + ph.p_vaddr);
    const uint8_t* end = p + ph.p_memsz;
    while (p + 12 <= end) {
        const uint32_t* h = (const uint32_t*)p;
        uint32_t nameSize = h[0], descSize = h[1], type = h[2];
        const uint8_t* name = p + 12;
        const uint8_t* desc = name + ((nameSize + 3) & ~3u);
        if (desc + descSize > end) return;
        if (type == NT_GNU_BUILD_ID && nameSize == 4 && memcmp(name, "GNU", 4) == 0 && descSize <= sizeof lib.buildId) {
            memcpy(lib.buildId, desc, descSize);
            lib.buildIdSize = descSize;
            return;
        }
        p = desc + ((descSize + 3) & ~3u);
    }
}

int OnLibrary(dl_phdr_info* info, size_t, void* data) {
    Search& s = *(Search*)data;
    const char* base = BaseName(info->dlpi_name);
    if (!base || strcmp(base, s.fileName) != 0) return 0;
    Library& lib = *s.out;
    lib = Library{};
    lib.bias = info->dlpi_addr;
    const ElfW(Dyn)* dyn = nullptr;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr)& ph = info->dlpi_phdr[i];
        if (ph.p_type == PT_DYNAMIC) dyn = (const ElfW(Dyn)*)(lib.bias + ph.p_vaddr);
        if (ph.p_type == PT_GNU_RELRO) lib.relroStart = lib.bias + ph.p_vaddr, lib.relroEnd = lib.relroStart + ph.p_memsz;
        if (ph.p_type == PT_NOTE) ReadBuildId(ph, lib.bias, lib);
    }
    if (!dyn) return 0;
    size_t pltSize = 0, relaSize = 0;
    // bionic does not relocate .dynamic: its pointers are link addresses
    for (; dyn->d_tag != DT_NULL; ++dyn) {
        uintptr_t p = lib.bias + dyn->d_un.d_ptr;
        switch (dyn->d_tag) {
            case DT_SYMTAB: lib.symtab = (const ElfW(Sym)*)p; break;
            case DT_STRTAB: lib.strtab = (const char*)p; break;
            case DT_GNU_HASH: lib.gnuHash = (const uint32_t*)p; break;
            case DT_JMPREL: lib.jmprel = (const ElfW(Rela)*)p; break;
            case DT_PLTRELSZ: pltSize = dyn->d_un.d_val; break;
            case DT_RELA: lib.rela = (const ElfW(Rela)*)p; break;
            case DT_RELASZ: relaSize = dyn->d_un.d_val; break;
        }
    }
    lib.jmprelCount = pltSize / sizeof(ElfW(Rela));
    lib.relaCount = relaSize / sizeof(ElfW(Rela));
    s.found = lib.symtab && lib.strtab && lib.gnuHash;
    return 1;
}

uint32_t GnuHash(const char* name) {
    uint32_t h = 5381;
    for (const uint8_t* p = (const uint8_t*)name; *p; ++p) h = h * 33 + *p;
    return h;
}

// Index of a defined symbol in .dynsym, 0 when absent (index 0 is the null symbol).
uint32_t SymbolIndex(const Library& lib, const char* name) {
    const uint32_t* h = lib.gnuHash;
    uint32_t buckets = h[0], first = h[1], bloomSize = h[2];
    const uint32_t* bucket = h + 4 + bloomSize * (sizeof(ElfW(Addr)) / 4);
    const uint32_t* chain = bucket + buckets;
    uint32_t hash = GnuHash(name);
    uint32_t i = bucket[hash % buckets];
    if (i < first) return 0;
    for (;; ++i) {
        uint32_t c = chain[i - first];
        const ElfW(Sym)& sym = lib.symtab[i];
        if ((c | 1) == (hash | 1) && sym.st_shndx != SHN_UNDEF && strcmp(lib.strtab + sym.st_name, name) == 0) return i;
        if (c & 1) return 0;
    }
}

bool WriteSlot(const Library& lib, uintptr_t slot, uintptr_t value) {
    bool relro = slot >= lib.relroStart && slot < lib.relroEnd;
    uintptr_t page = slot & ~(uintptr_t)(getpagesize() - 1);
    if (relro && mprotect((void*)page, getpagesize(), PROT_READ | PROT_WRITE) != 0) return false;
    __atomic_store_n((uintptr_t*)slot, value, __ATOMIC_RELEASE);
    if (relro) mprotect((void*)page, getpagesize(), PROT_READ);
    return true;
}

}  // namespace

bool Find(const char* fileName, Library& out) {
    Search s{fileName, &out, false};
    dl_iterate_phdr(OnLibrary, &s);
    return s.found;
}

uintptr_t Symbol(const Library& lib, const char* name) {
    uint32_t i = SymbolIndex(lib, name);
    return i ? lib.bias + lib.symtab[i].st_value : 0;
}

int Interpose(const Library& lib, const char* name, void* hook, void** original) {
    uint32_t index = SymbolIndex(lib, name);
    if (!index) return 0;
    uintptr_t before = lib.bias + lib.symtab[index].st_value;
    int changed = 0;
    auto patch = [&](const ElfW(Rela)* r, size_t n) {
        for (size_t k = 0; k < n; ++k) {
            uint32_t type = ELF64_R_TYPE(r[k].r_info);
            if (ELF64_R_SYM(r[k].r_info) != index) continue;
            // a pointer to the function itself: a pointer with an addend points inside something else
            bool plain = type == R_AARCH64_JUMP_SLOT || type == R_AARCH64_GLOB_DAT ||
                         (type == R_AARCH64_ABS64 && r[k].r_addend == 0);
            if (!plain) continue;
            uintptr_t slot = lib.bias + r[k].r_offset;
            uintptr_t now = *(const uintptr_t*)slot;
            if (!changed) before = now;  // an earlier hook stays in the chain
            if (WriteSlot(lib, slot, (uintptr_t)hook)) ++changed;
        }
    };
    patch(lib.jmprel, lib.jmprelCount);
    patch(lib.rela, lib.relaCount);
    if (changed && original) *original = (void*)before;
    return changed;
}

}  // namespace coop::elf
