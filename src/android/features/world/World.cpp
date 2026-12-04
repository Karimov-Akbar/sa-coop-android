#include "features/world/World.h"

#include <algorithm>
#include <cstdlib>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/net/Session.h"

namespace coop::world {

namespace {

constexpr int kNumWeatherTypes = 23;

struct Vars {
    uint8_t *hours, *minutes, *weekday;
    uint32_t *lastTick, *msPerMinute, *timeMs;
    int16_t *oldWeather, *newWeather, *forcedWeather;
    float* interpolation;
    int32_t* missionFlag;  // CTheScripts::OnAMissionFlag: the offset of $ONMISSION in ScriptSpace
    uint8_t* scriptSpace;
    void* (*findPlayerPed)(int);
};
Vars g_v{};
uint64_t g_lastSend = 0;

// The game moves the clock on after a death or an arrest (12 h: CGameLogic::Update, ResetStuffUponResurrection), a save
// (6 h: CGameLogic::PassTime) and a trip's skip (CGameLogic::UpdateSkip), each by CClock::SetGameClock. The world's clock
// is the host's: on a partner the host's clock took it back a second later and the light jumped twice (a moment of night
// after a respawn by day). The host's death or arrest made night fall for everybody in the middle of the day: while
// partners are in the game that 12 h jump is left out on the host too; a save still passes 6 h, that is how players wait
// for a mission's hour (the PC's HookPassTimeClock). The callers told by the call's place: their places and sizes in this
// build's symbols. A script's SET_TIME_OF_DAY and the time cheat set the clock as ever.
struct Range {
    uintptr_t at = 0;
    size_t size = 0;
    bool Has(uintptr_t a) const { return at && a >= at && a < at + size; }
};
Range g_update, g_resurrect, g_passTime, g_skip;
void (*o_setClock)(uint8_t, uint8_t, uint8_t) = nullptr;
void H_setClock(uint8_t hours, uint8_t minutes, uint8_t day) {
    auto from = (uintptr_t)__builtin_return_address(0);
    bool respawn = g_update.Has(from) || g_resurrect.Has(from);
    auto& s = net::Net();
    if (s.Online() && !s.IsHost() && (respawn || g_passTime.Has(from) || g_skip.Has(from))) return;
    if (respawn && s.Online() && s.IsHost() && s.Peers().size() > 1) {
        LOGI("Respawn: the clock stays at %02d:%02d (partners in the game)", *g_v.hours, *g_v.minutes);
        return;
    }
    o_setClock(hours, minutes, day);
}

// A club's dance (dance.scm, a streamed script, no mission) keeps a night of its own behind its fades: STORE_CLOCK,
// SET_TIME_OF_DAY 0 0, RESTORE_CLOCK at its end. The partners took the host's clock every second, and their time ran to
// midnight and back in plain sight as the host began and ended a dance (the PC's 15.11). While a script of no mission
// has the clock stored, the host sends the stored one: the partners' time waits where the host's comes back to.
void* g_clockHeldBy = nullptr;  // that script, till its RESTORE_CLOCK or its end
const uint8_t* g_storedHours = nullptr;    // CClock::ms_Stored_nGameClockHours
const uint8_t* g_storedMinutes = nullptr;  // CClock::ms_Stored_nGameClockMinutes
void (*o_storeClock)() = nullptr;
void H_storeClock() {
    o_storeClock();
    void* s = game::CurrentScript();
    g_clockHeldBy = s && !game::Field<uint8_t>(s, 0x12C) ? s : nullptr;  // CRunningScript::m_bIsMission
}
void (*o_restoreClock)() = nullptr;
void H_restoreClock() {
    o_restoreClock();
    g_clockHeldBy = nullptr;
}
bool ScriptRuns(void* script) {
    static auto* active = (void* const*)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    for (void* s = active ? *active : nullptr; s; s = game::Field<void*>(s, 0x00))
        if (s == script) return true;
    return false;
}

bool Ready() { return g_v.hours && g_v.findPlayerPed && g_v.findPlayerPed(-1); }

bool OnMission() {
    int32_t at = *g_v.missionFlag;
    return at > 0 && at + 4 <= 339000 && *(int32_t*)(g_v.scriptSpace + at) != 0;
}

void Handle(uint8_t from, Reader& r) {
    uint8_t h = r.U8(), m = r.U8(), weekday = r.U8();
    uint32_t into = r.U32();
    int16_t oldW = r.I16(), newW = r.I16(), forced = r.I16();
    r.F32();  // the host's InterpolationValue: ours comes from our clock (below)
    auto& session = net::Net();
    if (!r.Ok() || session.IsHost() || from != session.HostId() || !Ready()) return;
    uint32_t per = *g_v.msPerMinute;
    if (h > 23 || m > 59 || per == 0) return;
    into = std::min(into, per - 1);  // the host's clock may be frozen (a cutscene)
    int64_t dayLen = 24LL * 60 * per;
    int64_t host = ((int64_t)h * 60 + m) * per + into;
    int64_t mine = ((int64_t)*g_v.hours * 60 + *g_v.minutes) * per + (*g_v.timeMs - *g_v.lastTick);
    int64_t diff = ((host - mine) % dayLen + dayLen + dayLen / 2) % dayLen - dayLen / 2;  // the shortest way round
    if (std::llabs(diff) > per / 2) {
        if (std::llabs(diff) > per * 2) LOGI("Clock set to the host's %02d:%02d (was %02d:%02d)", h, m, *g_v.hours, *g_v.minutes);
        *g_v.hours = h;
        *g_v.minutes = m;
        if (weekday >= 1 && weekday <= 7) *g_v.weekday = weekday;
        *g_v.lastTick = *g_v.timeMs - into;
        // CWeather::Update moves the weather on when InterpolationValue goes down (a new hour): ours from our clock, as
        // the PC's (the host's value a bit ahead each second flipped the weather back and forth there)
        uint32_t seconds = into * 60 / per;
        *g_v.interpolation = std::max(0.0f, (seconds / 60.0f + m) / 60.0f - 1e-5f);
    }
    // our own side activity forcing its weather keeps it (the PC's rule); weather ids index fixed tables
    if (OnMission() && *g_v.forcedWeather != -1) return;
    if (h == *g_v.hours && oldW >= 0 && oldW < kNumWeatherTypes && newW >= 0 && newW < kNumWeatherTypes) {
        *g_v.oldWeather = oldW;
        *g_v.newWeather = newW;
    }
    if (forced >= -1 && forced < kNumWeatherTypes) *g_v.forcedWeather = forced;
}

}  // namespace

void Install() {
    using game::Addr;
    g_v.hours = (uint8_t*)Addr("_ZN6CClock18ms_nGameClockHoursE");
    g_v.minutes = (uint8_t*)Addr("_ZN6CClock20ms_nGameClockMinutesE");
    g_v.weekday = (uint8_t*)Addr("_ZN6CClock10CurrentDayE");
    g_v.lastTick = (uint32_t*)Addr("_ZN6CClock17ms_nLastClockTickE");
    g_v.msPerMinute = (uint32_t*)Addr("_ZN6CClock29ms_nMillisecondsPerGameMinuteE");
    g_v.timeMs = (uint32_t*)Addr("_ZN6CTimer22m_snTimeInMillisecondsE");
    g_v.oldWeather = (int16_t*)Addr("_ZN8CWeather14OldWeatherTypeE");
    g_v.newWeather = (int16_t*)Addr("_ZN8CWeather14NewWeatherTypeE");
    g_v.forcedWeather = (int16_t*)Addr("_ZN8CWeather17ForcedWeatherTypeE");
    g_v.interpolation = (float*)Addr("_ZN8CWeather18InterpolationValueE");
    g_v.missionFlag = (int32_t*)Addr("_ZN11CTheScripts14OnAMissionFlagE");
    g_v.scriptSpace = (uint8_t*)Addr("_ZN11CTheScripts11ScriptSpaceE");
    g_v.findPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    bool all = g_v.hours && g_v.minutes && g_v.weekday && g_v.lastTick && g_v.msPerMinute && g_v.timeMs && g_v.oldWeather &&
               g_v.newWeather && g_v.forcedWeather && g_v.interpolation && g_v.missionFlag && g_v.scriptSpace;
    if (!all) {
        LOGE("the game's clock or weather was not found: time and weather stay each game's own");
        g_v.hours = nullptr;
        return;
    }
    net::Net().SetHandler(proto::G_WORLD_STATE, Handle);
    g_update = {Addr("_ZN10CGameLogic6UpdateEv"), 4668};
    g_resurrect = {Addr("_ZN10CGameLogic26ResetStuffUponResurrectionEv"), 556};
    g_passTime = {Addr("_ZN10CGameLogic8PassTimeEj"), 216};
    g_skip = {Addr("_ZN10CGameLogic10UpdateSkipEv"), 1216};
    game::Hook("_ZN6CClock12SetGameClockEhhh", (void*)H_setClock, (void**)&o_setClock);
    g_storedHours = (const uint8_t*)Addr("_ZN6CClock25ms_Stored_nGameClockHoursE");
    g_storedMinutes = (const uint8_t*)Addr("_ZN6CClock27ms_Stored_nGameClockMinutesE");
    if (g_storedHours && g_storedMinutes) {
        game::Hook("_ZN6CClock10StoreClockEv", (void*)H_storeClock, (void**)&o_storeClock);
        game::Hook("_ZN6CClock12RestoreClockEv", (void*)H_restoreClock, (void**)&o_restoreClock);
    }
}

void Update() {
    auto& session = net::Net();
    if (!session.IsHost() || !Ready() || NowMs() - g_lastSend < 1000) return;
    g_lastSend = NowMs();
    if (g_clockHeldBy && !ScriptRuns(g_clockHeldBy)) g_clockHeldBy = nullptr;  // over with no RESTORE_CLOCK
    bool held = g_clockHeldBy && g_storedHours && g_storedMinutes;
    Writer w(proto::G_WORLD_STATE);
    w.U8(held ? *g_storedHours : *g_v.hours);
    w.U8(held ? *g_storedMinutes : *g_v.minutes);
    w.U8(*g_v.weekday);
    w.U32(held ? 0 : *g_v.timeMs - *g_v.lastTick);  // how far into the current game minute
    w.I16(*g_v.oldWeather);
    w.I16(*g_v.newWeather);
    w.I16(*g_v.forcedWeather);
    w.F32(*g_v.interpolation);
    session.Send(proto::CH_STATE, w);
}

}  // namespace coop::world
