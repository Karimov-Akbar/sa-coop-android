// The mod's animation packs as the PC loads them (Emotes.cpp LoadOne):
//  * the files lie in the APK uncompressed (assets/coop/packs/<file>.ifp, tools/android_patch.py --animpacks), read in
//    place (shared/platform/apk) and read through before the game gets them (Ifp.h: LoadAnimFile trusts every size);
//  * each is a block of ours named "P_<FILE>" (the PC's BlockName): the other players' games find the animation of our
//    activity by that name (G_PLAYER_ANIM OP_ACTIVITY), and ours theirs. Its name is written into the file's header;
//  * its animations take places at the end of the game's table (2150 on, the PC's kTailStart), given to the block
//    before the load: CAnimManager::LoadAnimFile keeps a known block's places and only moves the table's count on, which
//    is set back after it (checked in libGame.so 2.11.311: a known block with animations keeps its FirstAnimIdx, the
//    count rises to the last place). The game's own blocks keep their numbers then;
//  * before any cutscene loads its own block: CCutsceneMgr::DeleteCutsceneData removes the last one
//    (CAnimManager::RemoveLastAnimFile), which must be the cutscene's;
//  * a block of ours is never asked of CStreaming (game::anim::MarkOwn): it has no file in the game's IMG.
#include "features/anims/Packs.h"

#include <cstring>
#include <iterator>
#include <string>
#include <vector>

#include "common/lib/log/Log.h"
#include "features/anims/EmoteList.h"
#include "features/anims/Ifp.h"
#include "shared/game/Anim.h"
#include "shared/game/Game.h"
#include "shared/platform/apk/Apk.h"

namespace coop::anims::packs {

namespace {

constexpr int kTailStart = 2150, kTailEnd = 2500, kMaxBlocks = 180;  // the PC's places; the game's 2500 and 180
constexpr int kBlockSize = 0x20, kBlockLoaded = 0x10, kBlockFirst = 0x14, kBlockCount = 0x18;  // CAnimBlock
bool g_done = false, g_broken = false;
int g_tailUsed = 0;
std::string g_first;  // our first block's name: gone with a world loaded anew, the packs load again

struct RwMemory {
    uint8_t* start;
    uint32_t length;
};

// "P_" and the file's name in capitals, digits and _, 15 letters at most: the same in every game (the PC's BlockName)
std::string BlockName(const char* file) {
    std::string s = "P_";
    for (const char* c = file; *c && s.size() < 15; ++c) {
        if (*c >= 'a' && *c <= 'z') s += (char)(*c - 32);
        else if ((*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '_') s += *c;
    }
    return s;
}

int (*BlockIndex)(const char*) = nullptr;

void LoadAll() {
    using game::Fn;
    static auto registerBlock = Fn<int (*)(const char*)>("_ZN12CAnimManager17RegisterAnimBlockEPKc");
    static auto streamOpen = Fn<void* (*)(int, int, const void*)>("_Z12RwStreamOpen12RwStreamType18RwStreamAccessTypePKv");
    static auto streamClose = Fn<int (*)(void*, void*)>("_Z13RwStreamCloseP8RwStreamPv");
    static auto loadAnimFile = Fn<void (*)(void*, bool, const char (*)[32])>("_ZN12CAnimManager12LoadAnimFileEP8RwStreambPA32_Kc");
    static auto* blocks = (uint8_t*)game::Addr("_ZN12CAnimManager14ms_aAnimBlocksE");
    static auto* numBlocks = (int32_t*)game::Addr("_ZN12CAnimManager16ms_numAnimBlocksE");
    static auto* numAnims = (int32_t*)game::Addr("_ZN12CAnimManager16ms_numAnimationsE");
    if (!registerBlock || !streamOpen || !streamClose || !loadAnimFile || !blocks || !numBlocks || !numAnims || !BlockIndex) {
        LOGW("Packs: a function of the game is missing");
        return;
    }
    const auto& files = apk::Stored("assets/coop/packs/");
    if (files.empty()) {
        LOGW("Packs: none in the APK (assets/coop/packs)");
        return;
    }
    const int gameCount = *numAnims;
    if (gameCount + g_tailUsed > kTailStart) {  // a game with more animations of mods than the PC's room leaves
        g_broken = true;
        LOGW("Packs: the game's animation table reached %d, our places start at %d: no packs", gameCount, kTailStart);
        return;
    }
    int loaded = 0;
    for (const Pack& p : kPacks) {
        std::string block = BlockName(p.file);
        if (BlockIndex(block.c_str()) >= 0) continue;  // there from before
        auto it = files.find(std::string(p.file) + ".ifp");
        std::vector<uint8_t> bytes;
        IfpInfo info;
        if (it == files.end() || !apk::Read(it->second, bytes) || !CheckIfp(bytes.data(), bytes.size(), info)) {
            LOGW("Packs: %s.ifp is %s", p.file, it == files.end() ? "not in the APK" : "not an animation file of San Andreas");
            continue;
        }
        int n = (int)info.anims.size();
        if (kTailStart + g_tailUsed + n > kTailEnd || *numBlocks + 3 >= kMaxBlocks) {
            LOGW("Packs: no room left for %s (%d animations)", p.file, n);
            continue;
        }
        int index = registerBlock(block.c_str());
        if (index < 0 || index >= kMaxBlocks) continue;
        game::anim::MarkOwn(index);  // from now on, loaded or not: never asked of CStreaming
        uint8_t* b = blocks + index * kBlockSize;
        *(int32_t*)(b + kBlockFirst) = kTailStart + g_tailUsed;
        *(int32_t*)(b + kBlockCount) = n;
        memset(bytes.data() + 8, 0, 24);  // ANP3/ANP2: the file's block name after its tag and size
        memcpy(bytes.data() + 8, block.c_str(), block.size());
        int count = *numAnims;
        RwMemory mem{bytes.data(), (uint32_t)bytes.size()};
        static const char kNoneUncompressed[1][32] = {""};
        if (void* stream = streamOpen(3, 1, &mem)) {  // rwSTREAMMEMORY, rwSTREAMREAD
            loadAnimFile(stream, false, kNoneUncompressed);
            streamClose(stream, &mem);
        }
        *numAnims = count;
        if (!b[kBlockLoaded]) {
            LOGW("Packs: the game did not take %s", p.file);
            continue;
        }
        g_tailUsed += n;
        if (g_first.empty()) g_first = block;
        ++loaded;
    }
    LOGI("Packs: %d of %zu loaded, %d animations from %d (the game's own %d)", loaded, std::size(kPacks), g_tailUsed, kTailStart,
         gameCount);
}

}  // namespace

void Update() {
    if (!BlockIndex) BlockIndex = game::Fn<int (*)(const char*)>("_ZN12CAnimManager22GetAnimationBlockIndexEPKc");
    static auto findPlayer = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    static auto* loadStatus = (const int32_t*)game::Addr("_ZN12CCutsceneMgr21ms_cutsceneLoadStatusE");
    static auto* animLoaded = (const uint8_t*)game::Addr("_ZN12CCutsceneMgr13ms_animLoadedE");
    static auto* running = (const uint8_t*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    if (g_broken || !BlockIndex || !findPlayer) return;
    if (g_done && (g_first.empty() || BlockIndex(g_first.c_str()) >= 0)) return;
    if (!findPlayer(-1) || (loadStatus && *loadStatus) || (animLoaded && *animLoaded) || (running && *running)) return;
    if (g_done) LOGI("Packs: our blocks are gone (a world loaded anew), loaded again");
    g_done = true, g_tailUsed = 0, g_first.clear();
    LoadAll();
}

bool Ready(const char* block) {
    if (!block || !BlockIndex) return false;
    int b = BlockIndex(block);
    return b >= 0 && game::anim::Own(b) && game::anim::Loaded(b);
}

}  // namespace coop::anims::packs
