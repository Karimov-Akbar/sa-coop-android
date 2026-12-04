#pragma once
// A library the dynamic linker has loaded, read from memory: symbols and relocation slots of libGame.so.
#include <elf.h>
#include <link.h>

#include <cstddef>
#include <cstdint>

namespace coop::elf {

struct Library {
    uintptr_t bias = 0;  // load address minus link address: a symbol's address is bias + st_value
    const ElfW(Sym)* symtab = nullptr;
    const char* strtab = nullptr;
    const uint32_t* gnuHash = nullptr;
    const ElfW(Rela)* jmprel = nullptr;  // .rela.plt
    size_t jmprelCount = 0;
    const ElfW(Rela)* rela = nullptr;  // .rela.dyn
    size_t relaCount = 0;
    uintptr_t relroStart = 0, relroEnd = 0;  // read-only after relocation: GOT, vtables
    uint8_t buildId[32] = {};
    size_t buildIdSize = 0;
};

// Finds a loaded library by its file name ("libGame.so"). Works while the library is still being loaded (its
// constructors have not run): it does not dlopen.
bool Find(const char* fileName, Library& out);
// Address of a symbol the library defines, 0 when it has none.
uintptr_t Symbol(const Library& lib, const char* name);
// Points every relocation slot of the library naming `name` (its PLT calls, function pointers, vtable slots) at `hook`,
// as preloading a library with that symbol would. *original gets what the slots held before (the game's function, or
// an earlier hook). Returns the number of slots changed, 0 when the symbol is not there.
int Interpose(const Library& lib, const char* name, void* hook, void** original);

}  // namespace coop::elf
