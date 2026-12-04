#include "shared/game/Saves.h"

#include <sys/stat.h>

#include <ctime>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"
#include "shared/lang/Lang.h"

namespace coop::game::saves {

namespace {

// 2.11.311: ForceResumeLoadLastSave is the byte after ForceNewGame and lastSaveForResume the int after ForceLoadGameSlot
// (their GOT slots in MobileMenu::OnResumeLoadLastSave and FlowScreen::Update), neither exported
uint8_t* NewGameFlag() { return (uint8_t*)Addr("ForceNewGame"); }
uint8_t* ResumeFlag() { return NewGameFlag() ? NewGameFlag() + 1 : nullptr; }
int32_t* LoadSlotFlag() { return (int32_t*)Addr("ForceLoadGameSlot"); }
int32_t* LastSaveForResume() { return LoadSlotFlag() ? LoadSlotFlag() + 1 : nullptr; }

// CGenericGameStorage::CheckSlotDataValid with false: true deletes every RW object of the streaming (it readies a load)
bool Valid(int slot) {
    static auto check = Fn<bool (*)(int, bool)>("_ZN19CGenericGameStorage18CheckSlotDataValidEib");
    return check && slot >= 0 && slot < 10 && check(slot, false);
}

}  // namespace

std::vector<Slot> List(const std::string& filesDir) {
    std::vector<Slot> out;
    static auto populate = Fn<void (*)(void*)>("_ZN8C_PcSave16PopulateSlotInfoEv");
    static auto fileName = Fn<void (*)(void*, int, char*)>("_ZN8C_PcSave20GenerateGameFilenameEiPc");
    auto* helper = (void*)Addr("PcSaveHelper");
    auto* states = (const int32_t*)Addr("_ZN19CGenericGameStorage8ms_SlotsE");  // 0 a good save, else empty or broken
    if (!populate || !fileName || !helper || !states) return out;
    populate(helper);
    for (int i = 0; i < 8; ++i) {
        Slot s;
        s.slot = i;
        s.exists = states[i] == 0;
        s.title = Format(TR("Слот %d", "Slot %d"), i + 1);
        char name[256] = {};
        fileName(helper, i, name);
        struct stat st {};
        std::string path = filesDir + "/" + name;
        if (s.exists && name[0] && stat(path.c_str(), &st) == 0) {
            time_t t = st.st_mtime;
            struct tm lt {};
            localtime_r(&t, &lt);
            s.title += Format(" · %02d.%02d.%04d, %02d:%02d", lt.tm_mday, lt.tm_mon + 1, lt.tm_year + 1900, lt.tm_hour, lt.tm_min);
        } else if (!s.exists) {
            s.title += TR(" · пусто", " · empty");
        }
        out.push_back(s);
    }
    return out;
}

int NewestOwn(const std::string& filesDir) {
    static auto fileName = Fn<void (*)(void*, int, char*)>("_ZN8C_PcSave20GenerateGameFilenameEiPc");
    auto* helper = (void*)Addr("PcSaveHelper");
    int best = -1;
    time_t bestTime = 0;
    for (const Slot& s : List(filesDir)) {
        char name[256] = {};
        struct stat st {};
        if (!s.exists || !fileName || !helper) continue;
        fileName(helper, s.slot, name);
        if (name[0] && stat((filesDir + "/" + name).c_str(), &st) == 0 && st.st_mtime > bestTime && Valid(s.slot))
            best = s.slot, bestTime = st.st_mtime;
    }
    return best;
}

bool StartNew() {
    uint8_t* flag = NewGameFlag();
    if (!flag) return false;
    *flag = 1;
    LOGI("Saves: a new game asked of the menu");
    return true;
}

bool Load(int slot) {
    int32_t* flag = LoadSlotFlag();
    if (!flag || !Valid(slot)) return false;
    *flag = slot;
    LOGI("Saves: slot %d asked of the menu", slot + 1);
    return true;
}

bool Resume() {
    uint8_t* flag = ResumeFlag();
    int32_t* last = LastSaveForResume();
    if (!flag || !last || !Valid(*last)) return false;
    *flag = 1;
    LOGI("Saves: the menu's resume (slot %d)", *last + 1);
    return true;
}

}  // namespace coop::game::saves
