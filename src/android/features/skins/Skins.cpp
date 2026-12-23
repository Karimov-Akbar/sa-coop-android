#include "features/skins/Skins.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/CopyPed.h"
#include "entities/skin/OwnSkins.h"
#include "features/skins/SkinList.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/game/Streaming.h"
#include "shared/lang/Lang.h"

namespace coop::skins {

namespace {

using game::Field;

void* (*FindPlayerPed)(int) = nullptr;
void (*RebuildPlayer)(void*, bool) = nullptr;  // CClothes::RebuildPlayer
void* (*GetPad)(int) = nullptr;
bool* g_cutscene = nullptr;  // CCutsceneMgr::ms_running
int g_pending = -1;          // the model to put on once it is in memory, -1 none
uint64_t g_retryMs = 0;
std::string g_shown;  // the skin the window shows (pages/skins-menu): kept in memory with the worn one

bool Known(int model) {
    for (const StandardSkin& s : kStandard)
        if (s.model == model) return game::ModelExists(model);
    return false;
}

void Keep(int model, const std::string& key) {
    Cfg().skin = key.empty() ? model : 0;
    Cfg().skinFile = key;
    Cfg().Save();
}

// The mod's packs in the window's order under their titles (the PC's kPacks, PackTitle); a folder not named here comes
// after them under its own name. The authors allowed the packs in the mod (10.11; Criminal Peds Vary's gangs 12.11).
const char* const kPacks[] = {"families", "ballas", "vagos", "aztecas", "rifa", "danang", "triads",
                              "italians", "russians", "angels", "beta", "unused"};

int PlaceOf(const std::string& folder) {
    for (int i = 0; i < (int)std::size(kPacks); ++i)
        if (folder == kPacks[i]) return i;
    return (int)std::size(kPacks);
}

// names with their numbers in order: FAM4 before FAM10
bool NameBefore(const std::string& a, const std::string& b) {
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        if (isdigit((unsigned char)a[i]) && isdigit((unsigned char)b[j])) {
            size_t i2 = i, j2 = j;
            while (i2 < a.size() && isdigit((unsigned char)a[i2])) ++i2;
            while (j2 < b.size() && isdigit((unsigned char)b[j2])) ++j2;
            long x = atol(a.substr(i, i2 - i).c_str()), y = atol(b.substr(j, j2 - j).c_str());
            if (x != y) return x < y;
            i = i2, j = j2;
        } else {
            if (a[i] != b[j]) return a[i] < b[j];
            ++i, ++j;
        }
    }
    return a.size() - i < b.size() - j;
}

}  // namespace

std::string WhyNot() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!me) return TR("Игра ещё не началась.", "The game has not started yet.");
    if (g_cutscene && *g_cutscene) return TR("Сейчас идёт катсцена.", "A cutscene is playing.");
    void* pad = GetPad ? GetPad(0) : nullptr;
    if (pad && Field<uint16_t>(pad, 0x110)) return TR("Сейчас игра сама управляет CJ.",
                                                      "The game is controlling CJ right now.");  // DisablePlayerControls
    if ((Field<uint8_t>(me, 0x585) & 1) && Field<void*>(me, 0x708)) return TR("Сначала выйдите из транспорта.", "Get out of the vehicle first.");
    if (Field<float>(me, 0x6AC) <= 0.0f || !(Field<uint8_t>(me, 0x584) & 1))  // m_fHealth, bIsStanding
        return TR("CJ должен стоять на земле.", "CJ has to stand on the ground.");
    return std::string();
}

void Wear(int model) {
    if (model != 0 && !Known(model)) return;
    g_pending = model;
    Keep(model, "");
}

std::string WearKey(const std::string& key) {
    std::string why = WhyNot();
    if (!why.empty()) return why;
    int model = skin::OwnModel(key, &why);
    if (model <= 0) return why;
    g_pending = model;
    Keep(0, key);
    return "";
}

int Worn() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    return me ? Field<int16_t>(me, 0x32) : 0;
}

std::string WornKey() { return skin::OwnName(Worn()); }

void Update() {
    skin::Tick();
    if (!FindPlayerPed) {
        FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
        RebuildPlayer = game::Fn<void (*)(void*, bool)>("_ZN8CClothes13RebuildPlayerEP10CPlayerPedb");
        GetPad = game::Fn<void* (*)(int)>("_ZN4CPad6GetPadEi");
        g_cutscene = (bool*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
        if (!FindPlayerPed) return;
    }
    void* me = FindPlayerPed(-1);
    if (!me) return;
    // the chosen skin on again: a loaded game made the player CJ (only over CJ: another mod's body is left alone)
    if (g_pending < 0 && (Cfg().skin || !Cfg().skinFile.empty()) && Worn() == 0 && NowMs() > g_retryMs && WhyNot().empty()) {
        g_retryMs = NowMs() + 2000;
        if (!Cfg().skinFile.empty()) {
            int own = skin::OwnModel(Cfg().skinFile);  // gone from the packs: put on again once it is back
            if (own > 0) g_pending = own;
        } else if (Known(Cfg().skin)) {
            g_pending = Cfg().skin;
        }
    }
    if (g_pending < 0 || !WhyNot().empty()) return;
    bool own = skin::IsOwn(g_pending);
    // asked for, on a later frame; an own skin is in memory or nowhere (never asked of the streaming)
    if (g_pending != 0 && !own && !game::ModelReady(g_pending)) return;
    int model = g_pending;
    g_pending = -1;
    if (own && skin::OwnName(model).empty()) return;  // let go meanwhile
    if (Worn() == model) return;
    if (!copyped::SetModel(me, model)) {
        LOGW("Skin %d could not be put on", model);
        return;
    }
    if (model == 0 && RebuildPlayer) RebuildPlayer(me, false);  // his own clothes, fat and muscle from the stats
    skin::LetUnusedGo(Cfg().skinFile, g_shown);  // the one worn before, when no copy wears it
    if (own) LOGI("Skin %s worn (model %d)", skin::OwnName(model).c_str(), model);
    else LOGI(model ? "Skin %d worn" : "Skin: CJ again", model);
}

std::vector<std::string> Packs() {
    std::vector<std::string> out;
    for (const std::string& key : skin::PackSkins()) {
        std::string folder = key.substr(0, key.find('/'));
        if (std::find(out.begin(), out.end(), folder) == out.end()) out.push_back(folder);
    }
    std::stable_sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) {
        int pa = PlaceOf(a), pb = PlaceOf(b);
        return pa != pb ? pa < pb : a < b;
    });
    return out;
}

std::string PackTitle(const std::string& folder) {
    std::string cpv = TR(" · wizvich и другие", " · wizvich and others");
    switch (PlaceOf(folder)) {
        case 0: return "Families · CemeteryBlunts";
        case 1: return "Ballas · CemeteryBlunts";
        case 2: return "Vagos · CemeteryBlunts";
        case 3: return "Aztecas · CemeteryBlunts";
        case 4: return "San Fierro Rifa" + cpv;
        case 5: return "Da Nang Boys" + cpv;
        case 6: return TR("Триады", "Triads") + cpv;
        case 7: return TR("Итальянская мафия", "Italian Mafia") + cpv;
        case 8: return TR("Русская мафия", "Russian Mafia") + cpv;
        case 9: return "Angels of Death MC" + cpv;
        case 10: return TR("Бета-версии прохожих · Camel, Shiro_Mori и другие", "Beta pedestrians · Camel, Shiro_Mori and others");
        case 11: return std::string(TR("Вырезанные из игры", "Cut from the game")) + " · Jéssica Natália, Junior_Djjr, falsenail";
        default: return folder;
    }
}

std::vector<std::string> SkinsOf(const std::string& folder) {
    std::vector<std::string> out;
    if (folder.empty()) out = skin::OwnNames();
    else
        for (const std::string& key : skin::PackSkins())
            if (key.compare(0, folder.size() + 1, folder + "/") == 0) out.push_back(key);
    std::stable_sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) { return NameBefore(ShownName(a), ShownName(b)); });
    return out;
}

std::string ShownName(const std::string& key) {
    std::string name = key.substr(key.find('/') + 1);  // npos + 1: all of it
    for (char& c : name) c = (char)toupper((unsigned char)c);
    return name;
}

void Rescan() { skin::OwnNames(true); }

void LetUnusedGo(const std::string& shown) {
    g_shown = shown;
    skin::LetUnusedGo(Cfg().skinFile, shown);
}

}  // namespace coop::skins
