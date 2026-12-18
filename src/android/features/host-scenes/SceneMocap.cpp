// The clips (SceneMocap.h), as the PC's SceneMocap.cpp makes them, in this build:
//  * anim/cuts.img lies uncompressed in the APK (assets/anim/cuts.img): read a piece at a time in place
//    (shared/platform/apk), its directory first (VER2: per entry its offset and size in 2048-byte sectors and its name),
//    then the IFPs of the clips' cutscenes. The same 28 clips and 8 walks of the same cutscenes, named coopcsNN and
//    coopwkNN in the same order: a clip one game could not make shifts the names after it (a copy plays another clip).
//  * Loaded by CAnimManager::LoadAnimFile(RwStream*, compressed, the uncompressed list) from memory, compressed as the
//    cutscenes'; before a cutscene loads its own block (CCutsceneMgr::DeleteCutsceneData removes the last one,
//    CAnimManager::RemoveLastAnimFile), with room in the game's arrays (180 blocks, 2500 animations).
//  * The file's sizes are checked as the PC's are: a chunk's end never past its parent's, a bone's frames inside it.
#include "features/host-scenes/SceneMocap.h"

#include <strings.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"
#include "shared/platform/apk/Apk.h"

namespace coop::hostscenes::mocap {

namespace {

struct ClipDef {
    const char* cutscene;
    const char* actor;  // the person's animation in the cutscene's IFP
    float from, to;     // seconds of the cutscene
};
// CJ standing silent in them (the PC's list: picked over all cutscenes and looked at in the game)
const ClipDef kClips[] = {
    {"BCRAS2", "csplay", 17.5f, 22.5f},   {"BCRAS2", "csplay", 25.5f, 30.5f},  {"BHILL1", "csplay", 111.5f, 116.5f},
    {"CAS6B_1", "csplay", 8.5f, 13.5f},   {"CAS_11A", "csplay", 28.5f, 33.5f}, {"CAS_4C", "csplay", 47.5f, 52.5f},
    {"CRASH3A", "csplay", 19.5f, 24.5f},  {"CRASH3A", "csplay", 52.5f, 57.5f}, {"CRASV2A", "CsPlay", 48.5f, 53.5f},
    {"DESERT4", "Csplay", 5.5f, 10.5f},   {"FARL_2A", "CsPlay", 34.5f, 39.5f}, {"FARL_3A", "CsPlay", 42.5f, 47.5f},
    {"GARAG1B", "csplay", 93.5f, 98.5f},  {"GROVE1A", "csplay", 38.5f, 43.5f}, {"GROVE1C", "csplay", 7.5f, 12.5f},
    {"GROVE1C", "csplay", 44.5f, 49.5f},  {"GROVE2", "csplay", 57.5f, 62.5f},  {"RIOT_2", "csplay", 35.5f, 40.5f},
    {"RIOT_2", "csplay", 56.5f, 61.5f},   {"RYDER3A", "csplay", 47.5f, 52.5f}, {"SCRASH2", "csplay", 65.5f, 70.5f},
    {"STRAP2A", "CSplay", 52.5f, 57.5f},  {"STRAP3A", "csplay", 68.5f, 73.5f}, {"STRAP3A", "csplay", 73.5f, 78.5f},
    {"SYND_7", "CsPlay", 26.5f, 31.5f},   {"TRUTH_1", "Csplay", 31.5f, 36.5f}, {"TRUTH_2", "csplay", 8.5f, 13.5f},
    {"ZERO_4", "CsPlay", 9.5f, 14.5f},
};
constexpr size_t kNumClips = std::size(kClips);
constexpr float kRootHeight = 0.023f;  // the root's height in the game's idles (PED/IDLE_stance)
// CJ walking in them: two steps from one pose back to the same, the root going straight at an even speed
const ClipDef kWalks[] = {
    {"D10_ALT", "CsPlay", 54.6f, 55.95f}, {"RIOT4E2", "csplay", 79.1f, 80.47f}, {"CAS_4B", "csplay", 84.0f, 85.31f},
    {"FARL_2A", "CsPlay", 78.7f, 80.09f}, {"DESERT4", "Csplay", 1.0f, 2.29f},   {"CAS_2", "csplay", 17.1f, 18.39f},
    {"DESERT6", "Csplay", 69.5f, 70.83f}, {"HEIST5A", "csplay", 34.3f, 35.49f},
};
constexpr size_t kNumWalks = std::size(kWalks);
constexpr float kWalkHeight = -0.01f;  // ... and in the game's walk (PED/WALK_player), on average
constexpr size_t kMaxIfp = 64u << 20;

enum State { IDLE, MAKING, MADE, FAILED, LOADED };
std::atomic<int> g_state{IDLE};
apk::Entry g_img;             // assets/anim/cuts.img
std::vector<uint8_t> g_anpk;  // the thread's work, until the game loads it
uint32_t g_made = 0, g_madeWalks = 0;
char g_names[kNumClips][12], g_walkNames[kNumWalks][12];
float g_walkSpeed[kNumWalks];
size_t g_loaded = 0, g_walks = 0;

// the bones of a ped's skeleton but the jaw and brows: the cutscene faces' rig (5001+) and the thumbs are not on it. Nor
// the breasts (301, 302): CJ's are helpers at the upper arms, turned 80-130 degrees from a ped's standing in these
// clips, and a partner in any skin had a crumpled chest (#191 of the PC mod); without a track they keep the standing's
bool BodyBone(int tag) {
    return (tag >= 0 && tag <= 5) || (tag >= 21 && tag <= 26) || (tag >= 31 && tag <= 36) || (tag >= 41 && tag <= 44) ||
           (tag >= 51 && tag <= 54) || tag == 201;
}

struct Key {
    float q[4];  // as the file has them: the loader conjugates an ANPK's rotations
    float t[3];
    float time;  // seconds
};
struct Bone {
    char name[28];
    int32_t tag = -1;
    bool trans = false;
    std::vector<Key> keys;
};

uint32_t U32(const std::vector<uint8_t>& b, size_t at) {
    uint32_t v;
    memcpy(&v, b.data() + at, 4);
    return v;
}
size_t Pad(size_t n) { return (n + 3) & ~size_t(3); }
// the end of a chunk at pos, no farther than end (the sizes are the file's own: one near 4 GB wrapped the 32-bit sums)
size_t ChunkEnd(const std::vector<uint8_t>& b, size_t pos, size_t end) {
    uint64_t next = (uint64_t)pos + 8 + (((uint64_t)U32(b, pos + 4) + 3) & ~uint64_t(3));
    return next > end ? end : (size_t)next;
}

bool ParseBones(const std::vector<uint8_t>& b, size_t pos, size_t end, std::vector<Bone>& out) {
    if (pos + 8 > end || memcmp(&b[pos], "INFO", 4)) return false;  // the bone count
    pos = ChunkEnd(b, pos, end);
    while (pos + 8 <= end) {
        size_t next = ChunkEnd(b, pos, end), a = pos + 8;
        if (memcmp(&b[pos], "CPAN", 4) || a + 8 + 44 > end || memcmp(&b[a], "ANIM", 4)) {
            pos = next;
            continue;
        }
        uint32_t animSize = U32(b, a + 4), frames = U32(b, a + 8 + 28);
        Bone bone;
        memcpy(bone.name, &b[a + 8], 28);
        bone.name[27] = 0;
        bone.tag = animSize == 44 ? (int32_t)U32(b, a + 8 + 40) : -1;  // as the loader reads it
        uint64_t keys = (uint64_t)a + 8 + (((uint64_t)animSize + 3) & ~uint64_t(3));
        if (size_t k = (size_t)keys; frames && keys + 8 <= end) {
            bool t = b[k + 2] == 'T', s = b[k + 3] == 'S';  // KR00, KRT0, KRTS
            size_t stride = 4 * (5 + (t ? 3 : 0) + (s ? 3 : 0));
            if (keys + 8 + (uint64_t)frames * stride > end) return false;
            bone.trans = t;
            bone.keys.resize(frames);
            for (uint32_t i = 0; i < frames; ++i) {
                float f[11];
                memcpy(f, &b[k + 8 + i * stride], stride);  // the file's floats need not be aligned here
                Key& key = bone.keys[i];
                memcpy(key.q, f, 16);
                if (t) memcpy(key.t, f + 4, 12);
                else key.t[0] = key.t[1] = key.t[2] = 0;
                key.time = f[4 + (t ? 3 : 0) + (s ? 3 : 0)];
            }
        }
        if (BodyBone(bone.tag) && !bone.keys.empty()) out.push_back(std::move(bone));
        pos = next;
    }
    return !out.empty();
}

// the animation of one person of a cutscene IFP
bool ParseActor(const std::vector<uint8_t>& b, const char* actor, std::vector<Bone>& out) {
    if (b.size() < 16 || memcmp(b.data(), "ANPK", 4)) return false;
    size_t end = (size_t)std::min<uint64_t>(b.size(), (uint64_t)U32(b, 4) + 8), pos = 8;
    pos = ChunkEnd(b, pos, end);  // INFO: the block
    bool want = false;
    while (pos + 8 <= end) {
        uint32_t size = U32(b, pos + 4);
        size_t data = pos + 8;
        if ((uint64_t)data + size > end) return false;
        if (!memcmp(&b[pos], "NAME", 4)) want = !strcasecmp(std::string((const char*)&b[data], strnlen((const char*)&b[data], size)).c_str(), actor);
        else if (!memcmp(&b[pos], "DGAN", 4) && want) return ParseBones(b, data, data + size, out);
        pos = data + Pad(size);
    }
    return false;
}

float Dot(const float a[4], const float b[4]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]; }

// the bone at time t (a key time out of order loops the game's CAnimBlendNode::NextKeyFrame for ever in a looped one)
Key Sample(const std::vector<Key>& ks, float t) {
    Key k = t <= ks.front().time ? ks.front() : ks.back();
    for (size_t i = 1; i < ks.size() && t > ks.front().time; ++i)
        if (ks[i].time >= t) {
            const Key &a = ks[i - 1], &b = ks[i];
            float u = b.time > a.time ? (t - a.time) / (b.time - a.time) : 0.0f, s = Dot(a.q, b.q) < 0 ? -1.0f : 1.0f, n = 0;
            for (int j = 0; j < 4; ++j) k.q[j] = a.q[j] + (b.q[j] * s - a.q[j]) * u, n += k.q[j] * k.q[j];
            for (int j = 0; j < 4; ++j) k.q[j] /= std::sqrt(n);
            for (int j = 0; j < 3; ++j) k.t[j] = a.t[j] + (b.t[j] - a.t[j]) * u;
            break;
        }
    k.time = t;
    return k;
}

// the stretch [from, to] of a bone's keys, from 0
std::vector<Key> Cut(const std::vector<Key>& ks, float from, float to) {
    std::vector<Key> out{Sample(ks, from)};
    for (const Key& k : ks)  // the files have a key a few ms back in time here and there: left out
        if (k.time > from && k.time < to && k.time > out.back().time) out.push_back(k);
    out.push_back(Sample(ks, to));
    for (Key& k : out) k.time -= from;
    for (size_t i = 1; i < out.size(); ++i)  // no sign flips between neighbours: the loader leaves compressed keys as they are
        if (Dot(out[i - 1].q, out[i].q) < 0)
            for (float& c : out[i].q) c = -c;
    return out;
}

void Mul(const float a[4], const float b[4], float o[4]) {  // (x, y, z, w)
    o[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    o[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    o[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    o[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
}
float Yaw(const float g[4]) { return std::atan2(2 * (g[0] * g[1] + g[3] * g[2]), 1 - 2 * (g[1] * g[1] + g[2] * g[2])); }

// the root as the game's ped animations hold it: a quarter turn about Z, facing the way the person did on the whole, on
// the spot, as high as in the game's own
void Normalize(std::vector<Key>& root, float height) {
    float s = 0, c = 0, z = 0;
    for (const Key& k : root) {
        float g[4] = {-k.q[0], -k.q[1], -k.q[2], k.q[3]}, y = Yaw(g);
        s += std::sin(y), c += std::cos(y), z += k.t[2];
    }
    float d = 1.5707963f - std::atan2(s, c), lift = height - z / root.size();
    float turn[4] = {0, 0, std::sin(d / 2), std::cos(d / 2)};
    for (Key& k : root) {
        float g[4] = {-k.q[0], -k.q[1], -k.q[2], k.q[3]}, r[4];
        Mul(turn, g, r);
        k.q[0] = -r[0], k.q[1] = -r[1], k.q[2] = -r[2], k.q[3] = r[3];
        k.t[0] = k.t[1] = 0, k.t[2] += lift;
    }
}

struct Out {
    std::vector<uint8_t> b;
    void Raw(const void* p, size_t n) { b.insert(b.end(), (const uint8_t*)p, (const uint8_t*)p + n); }
    void U32(uint32_t v) { Raw(&v, 4); }
    size_t Open(const char* tag) {
        size_t at = b.size();
        Raw(tag, 4);
        U32(0);
        return at;
    }
    void Close(size_t at) {  // the size without the padding, as the game's files have it
        uint32_t size = (uint32_t)(b.size() - at - 8);
        memcpy(&b[at + 4], &size, 4);
        while (b.size() % 4) b.push_back(0);
    }
};

void WriteClip(Out& o, const char* name, const std::vector<Bone>& bones) {
    size_t n = o.Open("NAME");
    o.Raw(name, strlen(name) + 1);
    o.Close(n);
    size_t dgan = o.Open("DGAN"), info = o.Open("INFO");
    o.U32((uint32_t)bones.size());
    o.U32(0);
    o.Close(info);
    for (const Bone& bone : bones) {
        size_t cpan = o.Open("CPAN"), anim = o.Open("ANIM");
        o.Raw(bone.name, 28);
        o.U32((uint32_t)bone.keys.size());
        o.U32(0);
        o.U32(0);
        o.U32((uint32_t)bone.tag);
        o.Close(anim);
        size_t kf = o.Open(bone.trans ? "KRT0" : "KR00");
        for (const Key& k : bone.keys) {
            o.Raw(k.q, 16);
            if (bone.trans) o.Raw(k.t, 12);
            o.Raw(&k.time, 4);
        }
        o.Close(kf);
        o.Close(cpan);
    }
    o.Close(dgan);
}

// the thread: cuts.img to our ANPK
void Make() {
    std::map<std::string, std::pair<uint32_t, uint32_t>> dir;
    uint8_t head[8];
    if (apk::ReadAt(g_img, 0, head, 8) && !memcmp(head, "VER2", 4)) {
        uint32_t count;
        memcpy(&count, head + 4, 4);
        std::vector<uint8_t> entries((size_t)std::min(count, 100000u) * 32);
        if (apk::ReadAt(g_img, 8, entries.data(), entries.size()))
            for (size_t i = 0; i < entries.size(); i += 32) {
                uint32_t off;
                uint16_t s1, s2;
                memcpy(&off, &entries[i], 4), memcpy(&s1, &entries[i + 4], 2), memcpy(&s2, &entries[i + 6], 2);
                char name[25] = {};
                memcpy(name, &entries[i + 8], 24);
                dir[ToLower(name)] = {off, s1 ? s1 : s2};
            }
    }
    Out o;
    size_t anpk = o.Open("ANPK"), info = o.Open("INFO");
    o.U32(0);  // the clip count, written below
    o.Raw("COOPCS\0\0", 8);
    o.Close(info);
    std::string have;
    std::vector<uint8_t> ifp;
    auto cut = [&](const ClipDef& c, std::vector<Bone>& bones) {  // the person's bones over [from, to], from 0
        std::string file = ToLower(c.cutscene) + ".ifp";
        auto it = dir.find(file);
        if (it == dir.end()) return false;
        if (have != file) {
            have.clear();
            uint64_t size = (uint64_t)it->second.second * 2048;
            if (size == 0 || size > kMaxIfp) return false;
            ifp.resize((size_t)size);
            if (!apk::ReadAt(g_img, (uint64_t)it->second.first * 2048, ifp.data(), ifp.size())) return false;
            have = file;
        }
        if (!ParseActor(ifp, c.actor, bones)) return false;
        for (Bone& bone : bones) bone.keys = Cut(bone.keys, c.from, c.to);
        for (const Bone& bone : bones)  // times from 0 in order, or the game's looping never ends (see Sample)
            for (size_t i = 0; i < bone.keys.size(); ++i)
                if (bone.keys[i].time < (i ? bone.keys[i - 1].time : 0.0f)) {
                    LOGW("Cutscene clips: %s %.1f-%.1f s, %s keyed out of order: left out", c.cutscene, c.from, c.to, bone.name);
                    return false;
                }
        return true;
    };
    uint32_t made = 0, walks = 0;
    for (const ClipDef& c : kClips) {
        std::vector<Bone> bones;
        if (!cut(c, bones)) continue;
        for (Bone& bone : bones)
            if (bone.tag == 0) Normalize(bone.keys, kRootHeight), bone.trans = true;
        snprintf(g_names[made], sizeof g_names[made], "coopcs%02u", made);
        WriteClip(o, g_names[made], bones);
        ++made;
    }
    for (const ClipDef& c : kWalks) {
        std::vector<Bone> bones;
        if (!cut(c, bones)) continue;
        float speed = 0;
        for (Bone& bone : bones) {
            if (bone.tag == 0) {
                const Key &a = bone.keys.front(), &b = bone.keys.back();
                speed = std::hypot(b.t[0] - a.t[0], b.t[1] - a.t[1]) / (c.to - c.from);
                Normalize(bone.keys, kWalkHeight), bone.trans = true;
            }
            // it ends in the pose it starts with: it loops without a jump
            Key& last = bone.keys.back();
            float time = last.time;
            last = bone.keys.front();
            last.time = time;
            if (bone.keys.size() > 1 && Dot(bone.keys[bone.keys.size() - 2].q, last.q) < 0)
                for (float& q : last.q) q = -q;
        }
        if (speed < 0.5f) continue;  // the root does not carry the walk
        g_walkSpeed[walks] = speed;
        snprintf(g_walkNames[walks], sizeof g_walkNames[walks], "coopwk%02u", walks);
        WriteClip(o, g_walkNames[walks], bones);
        ++walks;
    }
    uint32_t count = made + walks;
    memcpy(&o.b[info + 8], &count, 4);
    o.Close(anpk);
    if (!made) {
        LOGW("Cutscene clips: none could be made from the APK's anim/cuts.img");
        g_state = FAILED;
        return;
    }
    g_anpk = std::move(o.b);
    g_made = made, g_madeWalks = walks;
    g_state = MADE;
}

struct RwMemory {
    uint8_t* start;
    uint32_t length;
};
void* (*StreamOpen)(int, int, const void*) = nullptr;
int (*StreamClose)(void*, void*) = nullptr;
void (*LoadAnimFile)(void*, bool, const char (*)[32]) = nullptr;
int (*BlockIndex)(const char*) = nullptr;  // CAnimManager::GetAnimationBlockIndex
const int32_t* g_loadStatus = nullptr;     // CCutsceneMgr::ms_cutsceneLoadStatus
const uint8_t* g_animLoaded = nullptr;     // CCutsceneMgr::ms_animLoaded
const uint8_t* g_running = nullptr;        // CCutsceneMgr::ms_running
const int32_t* g_numBlocks = nullptr;      // CAnimManager::ms_numAnimBlocks (180)
const int32_t* g_numAnims = nullptr;       // CAnimManager::ms_numAnimations (2500)
void* (*FindPlayerPed)(int) = nullptr;

// in the game's thread
void Load() {
    RwMemory mem{g_anpk.data(), (uint32_t)g_anpk.size()};
    static const char kNoneUncompressed[1][32] = {""};
    if (void* stream = StreamOpen(3, 1, &mem)) {  // rwSTREAMMEMORY, rwSTREAMREAD
        LoadAnimFile(stream, true, kNoneUncompressed);  // compressed like the cutscenes'
        StreamClose(stream, &mem);
    }
    if (BlockIndex(kBlock) < 0) {
        LOGW("Cutscene clips: the game did not take them");
        g_state = FAILED;
    } else {
        g_loaded = g_made, g_walks = g_madeWalks;
        g_state = LOADED;
        LOGI("Cutscene clips: %u of %zu standing, %u of %zu walking loaded (%zu KB)", g_made, kNumClips, g_madeWalks, kNumWalks,
             g_anpk.size() / 1024);
    }
    std::vector<uint8_t>().swap(g_anpk);
}

bool Ready() {
    static bool tried = false, ok = false;
    if (tried) return ok;
    tried = true;
    using game::Fn;
    StreamOpen = Fn<void* (*)(int, int, const void*)>("_Z12RwStreamOpen12RwStreamType18RwStreamAccessTypePKv");
    StreamClose = Fn<int (*)(void*, void*)>("_Z13RwStreamCloseP8RwStreamPv");
    LoadAnimFile = Fn<void (*)(void*, bool, const char (*)[32])>("_ZN12CAnimManager12LoadAnimFileEP8RwStreambPA32_Kc");
    BlockIndex = Fn<int (*)(const char*)>("_ZN12CAnimManager22GetAnimationBlockIndexEPKc");
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    g_loadStatus = (const int32_t*)game::Addr("_ZN12CCutsceneMgr21ms_cutsceneLoadStatusE");
    g_animLoaded = (const uint8_t*)game::Addr("_ZN12CCutsceneMgr13ms_animLoadedE");
    g_running = (const uint8_t*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    g_numBlocks = (const int32_t*)game::Addr("_ZN12CAnimManager16ms_numAnimBlocksE");
    g_numAnims = (const int32_t*)game::Addr("_ZN12CAnimManager16ms_numAnimationsE");
    const auto& anim = apk::Stored("assets/anim/");
    auto it = anim.find("cuts.img");
    if (it != anim.end()) g_img = it->second;
    ok = StreamOpen && StreamClose && LoadAnimFile && BlockIndex && FindPlayerPed && g_loadStatus && g_animLoaded && g_running &&
         g_numBlocks && g_numAnims && g_img.size > 8;
    if (!ok) LOGW("Cutscene clips: %s", g_img.size ? "a function of the game is missing" : "no anim/cuts.img stored in the APK");
    return ok;
}

}  // namespace

void Update() {
    int state = g_state;
    if (state == FAILED || (state == IDLE && !Ready())) return;
    if (state == IDLE) {
        g_state = MAKING;
        std::thread([] {  // no exception out of the thread (a file asking for more memory than there is): it ends the game
            try {
                Make();
            } catch (...) {
                LOGW("Cutscene clips: anim/cuts.img could not be read");
                g_state = FAILED;
            }
        }).detach();
        return;
    }
    if (state == LOADED && BlockIndex(kBlock) < 0) {  // never seen: the game removes only its own blocks
        LOGW("Cutscene clips: the block is gone, making it again");
        g_loaded = g_walks = 0;
        g_state = IDLE;
        return;
    }
    // before any cutscene loads its block: CCutsceneMgr::DeleteCutsceneData removes the last one
    if (state != MADE || !FindPlayerPed(-1) || *g_loadStatus || *g_animLoaded || *g_running) return;
    if (*g_numBlocks + 2 >= 180 || *g_numAnims + (int)(g_made + g_madeWalks) >= 2500) {
        LOGW("Cutscene clips: the game's animation arrays are full");
        g_state = FAILED;
        std::vector<uint8_t>().swap(g_anpk);
        return;
    }
    Load();
}

size_t Count() { return g_loaded; }
const char* Clip(size_t i) { return g_loaded ? g_names[i % g_loaded] : nullptr; }
size_t WalkCount() { return g_walks; }
const char* Walk(size_t i) { return g_walks ? g_walkNames[i % g_walks] : nullptr; }
float WalkSpeed(size_t i) { return g_walks ? g_walkSpeed[i % g_walks] : 0.0f; }

}  // namespace coop::hostscenes::mocap
