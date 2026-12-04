#include "shared/game/Ipl.h"

#include <cstring>

#include "shared/game/Game.h"

namespace coop::game::ipl {

namespace {

uint8_t* Pool() {
    static auto** pool = (uint8_t**)Addr("_ZN9CIplStore8ms_pPoolE");
    return pool ? *pool : nullptr;
}

}  // namespace

int Count() {
    uint8_t* pool = Pool();
    int n = pool ? Field<int32_t>(pool, 0x10) : 0;
    return n > 0 && n < 4096 ? n : 0;
}

uint8_t* Def(int slot) {
    uint8_t* pool = Pool();
    if (!pool || slot <= 0 || slot >= Count() || Field<const int8_t*>(pool, 8)[slot] < 0) return nullptr;
    return Field<uint8_t*>(pool, 0) + (size_t)slot * 0x34;
}

std::string Name(int slot) {
    const uint8_t* def = Def(slot);
    return def ? std::string((const char*)def + 0x10, strnlen((const char*)def + 0x10, 18)) : std::string();
}

}  // namespace coop::game::ipl
