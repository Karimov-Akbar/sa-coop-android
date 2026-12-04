#include "shared/game/Clothes.h"

#include "common/lib/log/Log.h"
#include "shared/game/Game.h"

namespace coop::game::clothes {

namespace {

// clothesIDs of 2.11.311: {const char* name, uint32_t key} by 16 bytes to a null name, the keys made by
// ResolveClothesIDs (CKeyGen::GetUppercaseKey of the names) the first time CClothesBuilder::GetClothesTexture runs
struct ClothesId {
    const char* name;
    uint32_t key;
    uint32_t pad;
};
constexpr int kMaxIds = 6256 / 16;  // the table's 6256 bytes

// player.img's CDirectory (CClothesBuilder::LoadCdDirectory: CDirectory::Init(dir, 550, entries) of a static object 0x18
// bytes before gBoneIndices, its entries 0x520 bytes after it): {entries +0, capacity +8, count +0xC}. It is not exported:
// found by its place and checked by what Init put there, or nothing is called on it.
// Looked at on every call: the game reads the directory when it first builds clothes, and a look before that (a partner's
// new game, 25.11) took the check off for the whole run.
uint8_t* PlayerImg() {
    static bool told = false;
    auto* bones = (uint8_t*)Addr("gBoneIndices");
    uint8_t* d = bones ? bones - 0x18 : nullptr;
    if (d && Field<uint32_t>(d, 8) == 550 && Field<uint8_t*>(d, 0) == d + 0x520 && Field<uint32_t>(d, 0xC) > 0) return d;
    if (!told) told = true, LOGI("player.img's directory is not read yet: the other players' clothes go unchecked till it is");
    return nullptr;
}

}  // namespace

bool HasTexture(uint32_t key) {
    static auto resolve = Fn<void (*)()>("_Z17ResolveClothesIDsv");
    auto* ids = (ClothesId*)Addr("clothesIDs");
    if (!key) return true;
    if (!ids) return true;  // nothing to look at: the game's own way (no worse than before)
    if (!ids[0].key && resolve) resolve();
    for (int i = 0; i < kMaxIds && ids[i].name; ++i)
        if (ids[i].key == key) return true;
    return false;
}

bool HasModel(uint32_t key) {
    static auto append = Fn<uint32_t (*)(uint32_t, const char*)>("_ZN7CKeyGen17AppendStringToKeyEjPKc");
    static auto find = Fn<bool (*)(void*, uint32_t, uint32_t&, uint32_t&)>("_ZN10CDirectory8FindItemEjRjS0_");
    uint8_t* dir = PlayerImg();
    if (!key) return true;
    if (!dir || !append || !find) return true;
    uint32_t offset = 0, size = 0;
    return find(dir, append(key, ".DFF"), offset, size);
}

int TakeOffUnknown(uint32_t* keys) {
    static int told = 0;
    uint32_t* tex = keys + kModelKeys;
    // the body: models 0-4 and textures 0-3
    for (int i = 0; i < 5; ++i)
        if (!HasModel(keys[i])) {
            if (told++ < 10) LOGW("Clothes: body model %d (%08X) is no piece of this game: the look is not put on", i, keys[i]);
            return -1;
        }
    for (int t = 0; t < 4; ++t)
        if (!HasTexture(tex[t])) {
            if (told++ < 10) LOGW("Clothes: body texture %d (%08X) is no piece of this game: the look is not put on", t, tex[t]);
            return -1;
        }
    int cut = 0;
    for (int i = 5; i < kModelKeys; ++i) {  // accessories: model i with texture 8 + i
        if (HasModel(keys[i]) && HasTexture(tex[8 + i])) continue;
        if (told++ < 10) LOGW("Clothes: accessory %d (model %08X, texture %08X) is no piece of this game: taken off", i, keys[i], tex[8 + i]);
        keys[i] = tex[8 + i] = 0;
        ++cut;
    }
    for (int t = 4; t <= 12; ++t) {  // tattoos
        if (HasTexture(tex[t])) continue;
        if (told++ < 10) LOGW("Clothes: tattoo %d (texture %08X) is no piece of this game: taken off", t, tex[t]);
        tex[t] = 0;
        ++cut;
    }
    return cut;
}

}  // namespace coop::game::clothes
