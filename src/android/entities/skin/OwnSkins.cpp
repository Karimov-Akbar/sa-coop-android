// The skin packs and own skins on the phone (OwnSkins.h), as the PC's entities/skin loads them, in this build's layout:
//  * Its model number: one this game has no model info and no streaming entry for, from 19999 down, kept for its key
//    while the game runs (CModelInfo::ms_modelInfoPtrs, 20000 of 8 bytes).
//  * Its model info: a copy of a ped's of the game (CPedModelInfo, 0x78 bytes: CModelInfo::AddPedModel; the one the file
//    is named after, else male01) with a key (+0x08), a txd slot (+0x24), a clump (+0x40) and a hit model (+0x60) of its
//    own, its reference count (+0x22) ours while it is loaded, no 2d effects (+0x27, +0x28), no animation file (+0x48, 64
//    bits: CClumpModelInfo::GetAnimFileIndex). Its line of its folder's peds.ide sets its type (+0x54), walk set (+0x50)
//    and voice (+0x6C-0x72) as CFileLoader::LoadPedObject sets them.
//  * Its textures: CTxdStore::LoadTxd does nothing in this build (the game's textures come from its texture databases),
//    so the txd is read by RwTexDictionaryStreamRead into a slot of CTxdStore::AddTxdSlot (its name and its database's
//    name are copied with __strcpy_chk into 20 bytes: a longer one ends the game). The PC's txd is read as it is: this
//    build's RenderWare reads D3D9 textures (_rwOpenGLNativeTextureReadD3D9: DXT1, DXT3, DXT5, 8888 and 888, all the packs
//    have; a phone without DXT gets them converted by its RQTexture).
//  * Its clump: read with that dictionary current. RwTextureRead looks in the game's texture databases first
//    (TextureDatabaseRuntime::GetTexture, and CTxdStore::TxdStoreFindCB in gta3 and gta_int before the current
//    dictionary): a texture of a name the game has (a beta ped's) came from the game. Each material takes the
//    dictionary's texture of its name afterwards (OwnTextures).
//  * Its streaming entry says loaded, in no list, and the model info holds a reference of ours: the streaming removes
//    neither. The mod's own requests skip it (players' Dress, skins).
//  * Checked before the game gets it (ChunkTrouble, WhatIsWrong): a skinned person's clump with each bone the game looks
//    up by number.
//  * Let go when no ped wears it (LetUnusedGo): out of the table, its txd emptied, the number and the slot kept for it.
#include "entities/skin/OwnSkins.h"

#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/skin/SkinWeights.h"
#include "shared/game/TxdMips.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/game/Streaming.h"
#include "shared/lang/Lang.h"
#include "shared/platform/apk/Apk.h"

namespace coop::skin {

namespace {

using game::Field;

constexpr size_t kMaxSkins = 64, kMaxPacked = 512;  // the PC's: its packs hold 266 since 12.11
constexpr size_t kMaxFileBytes = 64u << 20;
constexpr int kTemplate = 7;  // male01
constexpr int kModels = 20000;
constexpr size_t kInfoSize = 0x78;
constexpr int kStreamingSize = 0x14;  // CStreamingInfo: next 0, prev 2, flags 6, size 0x0C, load state 0x10
// pelvis, spine, spine1, neck, head, jaw, both arms from the clavicle to the hand, both legs from the thigh to the foot
constexpr int kBones[] = {1, 2, 3, 4, 5, 8, 21, 22, 23, 24, 31, 32, 33, 34, 41, 42, 43, 51, 52, 53};
const std::string kApkFolder = "assets/coop/skinpacks/";

struct Own {
    int model = -1;           // its number here, kept once given
    int txd = -1;             // its CTxdStore slot, kept once made
    uint8_t* info = nullptr;  // its CPedModelInfo
    bool loaded = false;
    std::string failed;       // why it did not load: not tried again until the folders are read anew
};
std::map<std::string, Own> g_own;  // by key
std::vector<std::string> g_names, g_packed;
bool g_scanned = false;

// where a key's files are: in the APK, else in a folder
struct Source {
    bool inApk = false;
    apk::Entry dff, txd;
    std::string dffPath, txdPath;
};
std::map<std::string, Source> g_sources;

// a skin's own line of its folder's peds.ide
struct Def {
    std::string type, walk, voiceType, voiceMin, voiceMax;
};
std::map<std::string, Def> g_defs;  // by key

struct RwMemory {
    uint8_t* start;
    uint32_t length;
};

struct Api {
    bool ok = false;
    void** infos = nullptr;          // CModelInfo::ms_modelInfoPtrs
    uint8_t* streaming = nullptr;    // CStreaming::ms_aInfoForModel
    uint8_t** txdPool = nullptr;     // CTxdStore::ms_pTxdPool: objects 0, flags 8, size 0x10; a slot 0x40 bytes, its dictionary at 0
    uint8_t** groups = nullptr;      // CAnimManager::ms_aAnimAssocGroups: 0x20 each, the block 0, the associations 8
    const int32_t* groupCount = nullptr;
    uintptr_t pedVtable = 0;         // _ZTV13CPedModelInfo + 0x10
    void* (*streamOpen)(int, int, const void*) = nullptr;
    int (*streamClose)(void*, void*) = nullptr;
    int (*findChunk)(void*, uint32_t, uint32_t*, uint32_t*) = nullptr;
    void* (*clumpRead)(void*) = nullptr;
    void (*clumpDestroy)(void*) = nullptr;
    void* (*dictRead)(void*) = nullptr;
    void (*dictDestroy)(void*) = nullptr;
    void* (*dictCurrent)() = nullptr;
    void* (*dictSetCurrent)(void*) = nullptr;
    void* (*findNamed)(void*, const char*) = nullptr;
    void* (*forAllAtomics)(void*, void* (*)(void*, void*), void*) = nullptr;
    void* (*forAllMaterials)(void*, void* (*)(void*, void*), void*) = nullptr;
    void* (*setTexture)(void*, void*) = nullptr;
    void* (*firstAtomic)(void*) = nullptr;
    void* (*skinOf)(void*) = nullptr;
    void* (*hierOf)(void*) = nullptr;
    int (*boneIndex)(void*, int) = nullptr;
    void (*setClump)(void*, void*) = nullptr;
    void (*deleteRw)(void*) = nullptr;
    int (*addTxdSlot)(const char*, const char*, bool) = nullptr;
    void (*removeTxd)(int) = nullptr;
    void (*removeFromList)(void*) = nullptr;
    uint32_t (*key)(const char*) = nullptr;
    void* (*modelByName)(const char*, int*) = nullptr;
    int16_t (*audioType)(char*) = nullptr;
    int16_t (*voice)(char*, int16_t) = nullptr;
    const char* (*groupName)(int) = nullptr;
};

const Api& G() {
    static Api a;
    static bool tried = false;
    if (tried) return a;
    tried = true;
    using game::Fn;
    a.infos = (void**)game::Addr("_ZN10CModelInfo16ms_modelInfoPtrsE");
    a.streaming = (uint8_t*)game::Addr("_ZN10CStreaming16ms_aInfoForModelE");
    a.txdPool = (uint8_t**)game::Addr("_ZN9CTxdStore11ms_pTxdPoolE");
    a.groups = (uint8_t**)game::Addr("_ZN12CAnimManager19ms_aAnimAssocGroupsE");
    a.groupCount = (const int32_t*)game::Addr("_ZN12CAnimManager26ms_numAnimAssocDefinitionsE");
    uintptr_t vt = (uintptr_t)game::Addr("_ZTV13CPedModelInfo");
    a.pedVtable = vt ? vt + 0x10 : 0;
    a.streamOpen = Fn<void* (*)(int, int, const void*)>("_Z12RwStreamOpen12RwStreamType18RwStreamAccessTypePKv");
    a.streamClose = Fn<int (*)(void*, void*)>("_Z13RwStreamCloseP8RwStreamPv");
    a.findChunk = Fn<int (*)(void*, uint32_t, uint32_t*, uint32_t*)>("_Z17RwStreamFindChunkP8RwStreamjPjS1_");
    a.clumpRead = Fn<void* (*)(void*)>("_Z17RpClumpStreamReadP8RwStream");
    a.clumpDestroy = Fn<void (*)(void*)>("_Z14RpClumpDestroyP7RpClump");
    a.dictRead = Fn<void* (*)(void*)>("_Z25RwTexDictionaryStreamReadP8RwStream");
    a.dictDestroy = Fn<void (*)(void*)>("_Z22RwTexDictionaryDestroyP15RwTexDictionary");
    a.dictCurrent = Fn<void* (*)()>("_Z25RwTexDictionaryGetCurrentv");
    a.dictSetCurrent = Fn<void* (*)(void*)>("_Z25RwTexDictionarySetCurrentP15RwTexDictionary");
    a.findNamed = Fn<void* (*)(void*, const char*)>("_Z31RwTexDictionaryFindNamedTextureP15RwTexDictionaryPKc");
    a.forAllAtomics = Fn<void* (*)(void*, void* (*)(void*, void*), void*)>("_Z20RpClumpForAllAtomicsP7RpClumpPFP8RpAtomicS2_PvES3_");
    a.forAllMaterials = Fn<void* (*)(void*, void* (*)(void*, void*), void*)>(
        "_Z25RpGeometryForAllMaterialsP10RpGeometryPFP10RpMaterialS2_PvES3_");
    a.setTexture = Fn<void* (*)(void*, void*)>("_Z20RpMaterialSetTextureP10RpMaterialP9RwTexture");
    a.firstAtomic = Fn<void* (*)(void*)>("_Z14GetFirstAtomicP7RpClump");
    a.skinOf = Fn<void* (*)(void*)>("RpSkinGeometryGetSkin");
    a.hierOf = Fn<void* (*)(void*)>("_Z25GetAnimHierarchyFromClumpP7RpClump");
    a.boneIndex = Fn<int (*)(void*, int)>("_Z17RpHAnimIDGetIndexP16RpHAnimHierarchyi");
    a.setClump = Fn<void (*)(void*, void*)>("_ZN13CPedModelInfo8SetClumpEP7RpClump");
    a.deleteRw = Fn<void (*)(void*)>("_ZN13CPedModelInfo14DeleteRwObjectEv");
    a.addTxdSlot = Fn<int (*)(const char*, const char*, bool)>("_ZN9CTxdStore10AddTxdSlotEPKcS1_b");
    a.removeTxd = Fn<void (*)(int)>("_ZN9CTxdStore9RemoveTxdEi");
    a.removeFromList = Fn<void (*)(void*)>("_ZN14CStreamingInfo14RemoveFromListEv");
    a.key = Fn<uint32_t (*)(const char*)>("_ZN7CKeyGen15GetUppercaseKeyEPKc");
    a.modelByName = Fn<void* (*)(const char*, int*)>("_ZN10CModelInfo12GetModelInfoEPKcPi");
    a.audioType = Fn<int16_t (*)(char*)>("_ZN23CAEPedSpeechAudioEntity15GetAudioPedTypeEPc");
    a.voice = Fn<int16_t (*)(char*, int16_t)>("_ZN23CAEPedSpeechAudioEntity8GetVoiceEPcs");
    a.groupName = Fn<const char* (*)(int)>("_ZN12CAnimManager16GetAnimGroupNameE12AssocGroupId");
    a.ok = a.infos && a.streaming && a.txdPool && a.groups && a.groupCount && a.pedVtable && a.streamOpen && a.streamClose &&
           a.findChunk && a.clumpRead && a.clumpDestroy && a.dictRead && a.dictDestroy && a.dictCurrent && a.dictSetCurrent &&
           a.findNamed && a.forAllAtomics && a.forAllMaterials && a.setTexture && a.firstAtomic && a.skinOf && a.hierOf &&
           a.boneIndex && a.setClump && a.deleteRw && a.addTxdSlot && a.removeTxd && a.removeFromList && a.key &&
           a.modelByName && a.audioType && a.voice && a.groupName;
    if (!a.ok) LOGW("Own skins: a function or table of the game is missing, skins of the packs stay off");
    return a;
}

void*& InfoSlot(int model) { return G().infos[model]; }
uint8_t* StreamingOf(int model) { return G().streaming + (size_t)model * kStreamingSize; }
int LoadState(int model) { return StreamingOf(model)[0x10]; }

std::string Folder() { return Cfg().dir + "/skins/"; }
std::string PacksFolder() { return Cfg().dir + "/skinpacks/"; }

// A peds.ide: the packs' authors give their skins' lines as the game's file has them ("6812, VLA15, VLA15, CIVFEMALE,
// STAT_STREET_GIRL, woman, 1983, 1, null, 0, 3, PED_TYPE_GEN, VOICE_GEN_HFYST, VOICE_GEN_HFYST"). Its words are only
// compared with the game's names, nothing else is made of them.
void ReadDefs(const std::vector<uint8_t>& bytes, const std::string& prefix) {
    if (bytes.size() > (1u << 20)) return;
    for (std::string line : Split(std::string(bytes.begin(), bytes.end()), '\n')) {
        line = line.substr(0, line.find('#'));
        for (char& c : line)
            if (c == ',' || c == '\t' || c == '\r') c = ' ';
        std::vector<std::string> w;
        for (const std::string& word : Split(line, ' '))
            if (!word.empty()) w.push_back(word);
        bool plain = w.size() >= 14;
        for (const std::string& word : w)
            plain = plain && word.size() < 32 &&
                    std::all_of(word.begin(), word.end(), [](char c) { return isalnum((unsigned char)c) || c == '_'; });
        if (plain) g_defs[prefix + ToLower(w[1])] = {w[3], w[5], w[11], w[12], w[13]};
    }
}

// a folder's pairs (a .dff with a .txd of its name in any case), by name in lower case, each with prefix before it
void ScanFolder(const std::string& dir, const std::string& prefix, std::vector<std::string>& into) {
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    std::map<std::string, std::string> files;  // lower case: its name
    while (dirent* e = readdir(d))
        if (e->d_type != DT_DIR) files[ToLower(e->d_name)] = e->d_name;
    closedir(d);
    for (auto& [low, name] : files) {
        if (low.size() <= 4 || low.compare(low.size() - 4, 4, ".dff") != 0) continue;
        std::string base = low.substr(0, low.size() - 4), key = prefix + base;
        auto txd = files.find(base + ".txd");
        if (txd == files.end() || base.find('/') != std::string::npos || key.size() > 64) continue;
        g_sources[key] = {false, {}, {}, dir + name, dir + txd->second};
        into.push_back(key);
    }
    auto ide = files.find("peds.ide");
    std::vector<uint8_t> bytes;
    if (ide != files.end() && ReadFileBytes(Utf8ToWide(dir + ide->second), bytes)) ReadDefs(bytes, prefix);
}

// the APK's packs: "pack/name.dff" with "pack/name.txd", and "pack/peds.ide"
void ScanApk() {
    const auto& stored = apk::Stored(kApkFolder);
    for (auto& [name, entry] : stored) {
        size_t slash = name.find('/');
        if (slash == std::string::npos || slash == 0 || name.find('/', slash + 1) != std::string::npos) continue;
        std::string pack = name.substr(0, slash + 1), file = name.substr(slash + 1);
        if (file == "peds.ide") {
            std::vector<uint8_t> bytes;
            if (entry.size <= (1u << 20) && apk::Read(entry, bytes)) ReadDefs(bytes, pack);
            continue;
        }
        if (file.size() <= 4 || file.compare(file.size() - 4, 4, ".dff") != 0) continue;
        std::string key = name.substr(0, name.size() - 4);
        auto txd = stored.find(key + ".txd");
        if (txd == stored.end() || key.size() > 64) continue;
        g_sources[key] = {true, entry, txd->second, "", ""};
        g_packed.push_back(key);
    }
}

void Scan() {
    g_scanned = true;
    g_names.clear(), g_packed.clear(), g_defs.clear(), g_sources.clear();
    for (auto& [name, o] : g_own) o.failed.clear();  // the files may be fixed
    ScanApk();
    mkdir(Folder().c_str(), 0770);  // a place to put own skins into
    ScanFolder(Folder(), "", g_names);
    if (DIR* d = opendir(PacksFolder().c_str())) {  // a pack in the folder over the APK's of its name
        std::vector<std::string> packs;
        while (dirent* e = readdir(d)) {
            struct stat st{};  // a file system that does not give the type in the entry
            bool dir = e->d_type == DT_DIR ||
                       (e->d_type == DT_UNKNOWN && stat((PacksFolder() + e->d_name).c_str(), &st) == 0 && S_ISDIR(st.st_mode));
            if (e->d_name[0] != '.' && dir) packs.push_back(e->d_name);
        }
        closedir(d);
        for (const std::string& p : packs) ScanFolder(PacksFolder() + p + "/", ToLower(p) + "/", g_packed);
    }
    for (auto* v : {&g_names, &g_packed}) {
        std::sort(v->begin(), v->end());
        v->erase(std::unique(v->begin(), v->end()), v->end());
    }
    if (g_names.size() > kMaxSkins) {
        LOGW("Own skins: %zu in the folder, the first %zu are listed", g_names.size(), kMaxSkins);
        g_names.resize(kMaxSkins);
    }
    if (g_packed.size() > kMaxPacked) {
        LOGW("Skin packs: %zu skins, the first %zu are listed", g_packed.size(), kMaxPacked);
        g_packed.resize(kMaxPacked);
    }
    LOGI("Skins: %zu of the packs, %zu own", g_packed.size(), g_names.size());
}

bool Listed(const std::string& key) {
    if (!g_scanned) Scan();
    const auto& v = key.find('/') == std::string::npos ? g_names : g_packed;
    return std::binary_search(v.begin(), v.end(), key);
}

bool ReadFiles(const std::string& key, std::vector<uint8_t>& dff, std::vector<uint8_t>& txd) {
    auto it = g_sources.find(key);
    if (it == g_sources.end()) return false;
    const Source& s = it->second;
    if (s.inApk)
        return s.dff.size <= kMaxFileBytes && s.txd.size <= kMaxFileBytes && apk::Read(s.dff, dff) && apk::Read(s.txd, txd);
    return ReadFileBytes(Utf8ToWide(s.dffPath), dff) && ReadFileBytes(Utf8ToWide(s.txdPath), txd);
}

bool FreeNumber(int m) {
    const uint8_t* si = StreamingOf(m);
    if (InfoSlot(m) || Field<int16_t>(si, 0) != -1 || Field<int16_t>(si, 2) != -1 || si[6] || Field<uint32_t>(si, 0x0C) || si[0x10])
        return false;
    for (auto& [name, o] : g_own)
        if (o.model == m) return false;
    return true;
}

int FreeModel() {
    for (int m = kModels - 1; m >= 1000; --m)
        if (FreeNumber(m)) return m;
    return -1;
}

bool TxdRoom() {
    uint8_t* pool = *G().txdPool;  // AddTxdSlot of a full pool writes through a null slot
    auto* flags = pool ? Field<uint8_t*>(pool, 0x08) : nullptr;
    int n = pool ? Field<int32_t>(pool, 0x10) : 0;
    for (int i = 0; flags && i < n; ++i)
        if (flags[i] & 0x80) return true;
    return false;
}
void*& Dictionary(int slot) { return *(void**)(Field<uint8_t*>(*G().txdPool, 0) + (size_t)slot * 0x40); }

// The file's chunks walked before RenderWare reads them (the PC's 10.11): a vehicle's file has its collision in the
// clump's extension, and the game's collision plugin gives it to the model being loaded, none here. A person's has none.
// Empty: the first clump is fine to read.
std::string ChunkTrouble(const std::vector<uint8_t>& b) {
    auto at32 = [&](size_t at) {
        uint32_t v;
        memcpy(&v, b.data() + at, 4);
        return v;
    };
    auto walk = [&](size_t from, size_t to, auto&& each) {  // false: a chunk runs past the end
        while (from + 12 <= to) {
            uint32_t type = at32(from), size = at32(from + 4);
            if (size > to - from - 12) return false;
            if (!each(type, from + 12, from + 12 + size)) return true;
            from += 12 + size;
        }
        return true;
    };
    std::string trouble = "no clump";
    bool whole = walk(0, b.size(), [&](uint32_t type, size_t from, size_t to) {
        if (type != 0x10) return true;  // rwID_CLUMP: the first is read
        trouble.clear();
        // its own struct is read as its 12 bytes whatever its size says (RpClumpStreamRead 0x748944, as the PC's): a skin
        // of 14.12 with 0x0100000C there, which the game reads well, was "broken" here
        if (to - from >= 24 && at32(from) == 1) from += 24;  // rwID_STRUCT
        bool inside = walk(from, to, [&](uint32_t t, size_t f, size_t e) {
            bool ok = t != 3 || walk(f, e, [&](uint32_t et, size_t, size_t) {  // rwID_EXTENSION
                if (et == 0x253F2FA) trouble = "collision";              // rwID_COLLISIONPLUGIN
                return trouble.empty();
            });
            if (!ok) trouble = "broken";
            return trouble.empty();
        });
        if (!inside) trouble = "broken";
        return false;
    });
    return whole ? trouble : "broken";
}

void* Open(std::vector<uint8_t>& bytes, RwMemory& mem) {
    mem = {bytes.data(), (uint32_t)bytes.size()};
    return G().streamOpen(3, 1, &mem);  // rwSTREAMMEMORY, rwSTREAMREAD
}

void* ReadDictionary(std::vector<uint8_t>& bytes) {
    RwMemory mem;
    void* s = Open(bytes, mem);
    void* dict = s && G().findChunk(s, 0x16, nullptr, nullptr) ? G().dictRead(s) : nullptr;  // rwID_TEXDICTIONARY
    if (s) G().streamClose(s, &mem);
    return dict;
}

void* OwnTexture(void* material, void* dict) {
    void* tex = material ? Field<void*>(material, 0) : nullptr;  // RpMaterial::texture
    void* ours = tex ? G().findNamed(dict, (const char*)tex + 0x20) : nullptr;  // RwTexture::name
    if (ours && ours != tex) G().setTexture(material, ours);
    return material;
}
void* OwnTextures(void* atomic, void* dict) {
    if (void* geometry = Field<void*>(atomic, 0x30)) G().forAllMaterials(geometry, OwnTexture, dict);  // RpAtomic::geometry
    return atomic;
}

void* ReadClump(std::vector<uint8_t>& bytes, void* dict) {
    void* before = G().dictCurrent();
    G().dictSetCurrent(dict);  // its materials find their textures there (after the game's databases)
    RwMemory mem;
    void* s = Open(bytes, mem);
    void* clump = s && G().findChunk(s, 0x10, nullptr, nullptr) ? G().clumpRead(s) : nullptr;  // rwID_CLUMP
    if (s) G().streamClose(s, &mem);
    G().dictSetCurrent(before);
    if (clump) G().forAllAtomics(clump, OwnTextures, dict);
    return clump;
}

std::string WhatIsWrong(void* clump) {
    void* atomic = G().firstAtomic(clump);  // IsClumpSkinned
    void* geometry = atomic ? Field<void*>(atomic, 0x30) : nullptr;
    if (!geometry || !G().skinOf(geometry)) return "no skin";
    void* hier = G().hierOf(clump);
    if (!hier) return "no bones";
    for (int b : kBones)
        if (G().boneIndex(hier, b) < 0) return Format("no bone %d", b);
    return "";
}

// a CPedModelInfo of the game's own class: copied whole, a mod's bigger class would be read past its end
bool PedInfoToCopy(int model) {
    return model > 0 && model < kModels && game::ModelType(model) == 7 && *(uintptr_t*)InfoSlot(model) == G().pedVtable;
}

int PedTypeOf(const std::string& name) {  // CPedType::FindPedType's names but the players'
    static const char* const kTypes[] = {"CIVMALE", "CIVFEMALE", "COP",     "GANG1",    "GANG2", "GANG3",      "GANG4",
                                         "GANG5",   "GANG6",     "GANG7",   "GANG8",    "GANG9", "GANG10",     "DEALER",
                                         "MEDIC",   "FIREMAN",   "CRIMINAL", "BUM",     "PROSTITUTE", "SPECIAL"};
    for (int i = 0; i < (int)std::size(kTypes); ++i)
        if (!strcasecmp(name.c_str(), kTypes[i])) return 4 + i;  // ePedType: PED_TYPE_CIVMALE is 4
    return -1;
}

// a walk set of ped.ifp by its name (CFileLoader::LoadPedObject compares CAnimManager::GetAnimGroupName), -1: none
int WalkGroupByName(const std::string& name) {
    const Api& g = G();
    int n = std::min(*g.groupCount, 200);
    uint8_t* groups = *g.groups;
    for (int i = 0; groups && i < n; ++i) {
        const char* gn = g.groupName(i);
        uint8_t* grp = groups + (size_t)i * 0x20;
        // the default group's block (ped.ifp, always in memory) with its associations made
        if (gn && !strcasecmp(gn, name.c_str())) return Field<void*>(grp, 0) == Field<void*>(groups, 0) && Field<void*>(grp, 8) ? i : -1;
    }
    return -1;
}

// The skin's own line over the copied ped's (the PC's 11.11): its sex and voice, and its walk set, each made a number as
// CFileLoader::LoadPedObject makes it. A word this game does not know keeps the copied ped's.
void Define(uint8_t* info, const std::string& key) {
    auto it = g_defs.find(key);
    if (it == g_defs.end()) return;
    Def d = it->second;  // the game's functions take char*
    if (int type = PedTypeOf(d.type); type >= 0) Field<int32_t>(info, 0x54) = type;  // m_nPedType
    int walk = WalkGroupByName(d.walk);
    if (walk >= 0) Field<int32_t>(info, 0x50) = walk;  // m_nAnimType
    int16_t audio = G().audioType(d.voiceType.data());  // -1 for none
    // GEN, EMG, GANG, GFD: not the player's, nor a special one's (found by the model's key)
    bool typed = audio == 0 || audio == 1 || audio == 3 || audio == 4;
    int16_t lo = typed ? G().voice(d.voiceMin.data(), audio) : (int16_t)-1;
    int16_t hi = lo >= 0 ? G().voice(d.voiceMax.data(), audio) : (int16_t)-1;
    if (hi >= 0) {
        Field<int16_t>(info, 0x6C) = audio;  // m_nPedAudioType
        Field<int16_t>(info, 0x6E) = lo;     // m_nVoiceMin
        Field<int16_t>(info, 0x70) = hi;     // m_nVoiceMax
        Field<int16_t>(info, 0x72) = lo;     // m_nVoiceId
    }
    LOGI("Own skin %s as its line says: %s, walk %s%s, voice %s%s", key.c_str(), d.type.c_str(), d.walk.c_str(),
         walk >= 0 ? "" : " (not one of ped.ifp's: the copied ped's)", d.voiceMin.c_str(), hi >= 0 ? "" : " (unknown: the copied ped's)");
}

bool Load(const std::string& key, Own& o, std::string& why) {
    if (!G().ok) return why = TR("Эта версия игры не подходит.", "This version of the game is not supported."), false;
    int from = StandardModel(key);
    if (!PedInfoToCopy(from)) from = kTemplate;
    if (!PedInfoToCopy(from)) return why = TR("Другой мод изменил модели людей в игре.",
                                              "Another mod has changed the game's character models."), false;
    std::vector<uint8_t> dff, txd;
    if (!ReadFiles(key, dff, txd) || dff.empty() || txd.empty()) return why = TR("Не удалось прочитать файлы скина.",
                                                                                 "Could not read the skin's files."), false;
    if (dff.size() > kMaxFileBytes || txd.size() > kMaxFileBytes) return why = TR("Файлы скина слишком большие.", "The skin's files are too big."), false;
    // DXT mip levels the game would unpack past their buffers (shared/game/TxdMips.h, 25.11): the first level alone
    int cut = game::txd::CutOddMips(txd);
    if (cut == game::txd::kUnsafe) {
        LOGW("Own skin %s: a DXT texture's side does not divide by 4, the game would unpack it past its buffer", key.c_str());
        return why = TR("Текстуры этого скина не подходят телефону.", "The textures of this skin do not work on a phone."), false;
    }
    if (cut > 0) LOGD("Own skin %s: the mip levels of %d DXT textures cut", key.c_str(), cut);
    // X8R8G8B8 the game would take the fourth byte of for alpha (shared/game/TxdMips.h, 06.12)
    if (int x = game::txd::OpaqueX8(txd)) LOGD("Own skin %s: %d X8R8G8B8 textures made opaque", key.c_str(), x);
    if (std::string trouble = ChunkTrouble(dff); !trouble.empty()) {
        LOGW("Own skin %s: not a person's (%s)", key.c_str(), trouble.c_str());
        return why = TR("Это не скин персонажа.", "This is not a character skin."), false;
    }
    if (int mended = MendWeights(dff))  // a spike out of an arm otherwise (11.12 on the PC: the packs are the same files)
        LOGI("Own skin %s: %d vertices whose weights did not add up to 1 mended", key.c_str(), mended);
    if (o.model < 0 && (o.model = FreeModel()) < 0) return why = TR("В игре не осталось свободных номеров моделей.",
                                                                    "The game has no free model numbers left."), false;
    if (o.txd < 0) {
        if (!TxdRoom()) return why = TR("В игре не осталось места для текстур.", "The game has no room left for textures."), false;
        o.txd = G().addTxdSlot(Format("coop_%d", o.model).c_str(), "", false);  // under 20 bytes
    }
    void* dict = ReadDictionary(txd);
    if (!dict) {
        LOGW("Own skin %s: its txd is not one", key.c_str());
        return why = TR("Файл .txd повреждён.", "The .txd file is damaged."), false;
    }
    Dictionary(o.txd) = dict;  // as CTxdStore::LoadTxd puts it (CTxdStore::RemoveTxd destroys it)
    void* clump = ReadClump(dff, dict);
    std::string wrong = clump ? WhatIsWrong(clump) : "no model";
    if (!wrong.empty()) {
        if (clump) G().clumpDestroy(clump);
        G().removeTxd(o.txd);
        LOGW("Own skin %s: not a person's (%s)", key.c_str(), wrong.c_str());
        return why = TR("Это не скин персонажа.", "This is not a character skin."), false;
    }
    if (!o.info) o.info = new uint8_t[kInfoSize];
    memcpy(o.info, InfoSlot(from), kInfoSize);
    Field<uint32_t>(o.info, 0x08) = G().key(Format("coop_%s", key.c_str()).c_str());  // m_nKey: not found by the game's names
    Field<uint16_t>(o.info, 0x22) = 1;        // m_nRefCount: ours, while it is loaded
    Field<int16_t>(o.info, 0x24) = (int16_t)o.txd;
    Field<uint8_t>(o.info, 0x27) = 0;         // m_n2dfxCount
    Field<int16_t>(o.info, 0x28) = -1;        // m_n2dEffectIndex
    Field<void*>(o.info, 0x40) = nullptr;     // m_pRwObject: SetClump looks at the one before for its 2d effects
    Field<int64_t>(o.info, 0x48) = -1;        // m_nAnimFileIndex
    Field<void*>(o.info, 0x60) = nullptr;     // m_pHitColModel: the copied one is the other model's, SetClump makes ours
    Define(o.info, key);
    G().setClump(o.info, clump);
    InfoSlot(o.model) = o.info;
    StreamingOf(o.model)[0x10] = 1;  // LOADSTATE_LOADED
    o.loaded = true;
    LOGI("Own skin %s loaded as model %d (txd %d, like model %d)", key.c_str(), o.model, o.txd, from);
    return true;
}

void Unload(const std::string& key, Own& o) {
    uint8_t* si = StreamingOf(o.model);
    if (Field<int16_t>(si, 0) != -1) G().removeFromList(si);  // a SetModelIsDeletable of its number put it into the loaded list
    G().deleteRw(o.info);  // the clump, its txd reference, its hit model
    si[6] = 0, si[0x10] = 0;
    InfoSlot(o.model) = nullptr;
    G().removeTxd(o.txd);  // a texture something still holds stays
    o.loaded = false;
    LOGI("Own skin %s let go (model %d)", key.c_str(), o.model);
}

}  // namespace

const std::vector<std::string>& OwnNames(bool fresh) {
    if (fresh || !g_scanned) Scan();
    return g_names;
}

const std::vector<std::string>& PackSkins() {
    if (!g_scanned) Scan();
    return g_packed;
}

int OwnModel(const std::string& key, std::string* why) {
    std::string reason;
    auto it = g_own.find(key);
    if (it != g_own.end() && it->second.loaded) {
        Own& o = it->second;
        if (LoadState(o.model) == 1 && InfoSlot(o.model) == o.info) return o.model;
        // not seen to happen: the game removed it or gave its number away. Loaded anew.
        LOGW("Own skin %s: the game took model %d away (load state %d)", key.c_str(), o.model, LoadState(o.model));
        if (InfoSlot(o.model) == o.info && LoadState(o.model) == 0) InfoSlot(o.model) = nullptr;
        else o.model = -1, o.info = nullptr;  // the game holds that number and that info now: both left to it
        G().removeTxd(o.txd);
        o.loaded = false;
    }
    if (!Listed(key)) reason = TR("Такого скина нет ни в паках, ни в папке coop/skins.",
                                  "There is no such skin in the packs or in coop/skins.");
    else if (it != g_own.end() && !it->second.failed.empty()) reason = it->second.failed;
    else {
        Own& o = g_own[key];
        if (Load(key, o, reason)) return o.model;
        o.failed = reason;
    }
    if (why) *why = reason;
    return -1;
}

std::string OwnName(int model) {
    for (auto& [key, o] : g_own)
        if (o.loaded && o.model == model) return key;
    return "";
}

bool IsOwn(int model) {
    for (auto& [key, o] : g_own)
        if (o.model == model) return model >= 0;
    return false;
}

int StandardModel(const std::string& key) {
    std::string name = key.substr(key.find('/') + 1);  // npos + 1: all of it
    int index = -1;
    void* info = name.empty() || !G().modelByName ? nullptr : G().modelByName(name.c_str(), &index);
    return info && index >= 7 && index <= 288 && game::ModelType(index) == 7 ? index : -1;
}

// The window lets the skin shown before go in the HUD's draw, after the preview had drawn it in that frame, and the
// game's render queue applies its commands later: the skin's textures go four frames on, if nothing wears or shows it
// then (25.11: a heap header corrupted after quick changes of skins, a guess, not seen happen)
std::string g_keep, g_keep2;
bool g_dropAsked = false;
uint64_t g_frame = 0, g_dropAt = 0;

void LetUnusedGo(const std::string& keep, const std::string& keep2) {
    g_keep = keep, g_keep2 = keep2;
    // a tick after the preview's copy goes (its graves: three ticks, dug after this Tick), the model's reference with it
    g_dropAsked = true, g_dropAt = g_frame + 4;
}

void Tick() {
    ++g_frame;
    if (!g_dropAsked || g_frame < g_dropAt) return;
    g_dropAsked = false;
    for (auto& [key, o] : g_own)
        if (o.loaded && key != g_keep && key != g_keep2 && Field<uint16_t>(o.info, 0x22) == 1 && LoadState(o.model) == 1)
            Unload(key, o);
}

}  // namespace coop::skin
