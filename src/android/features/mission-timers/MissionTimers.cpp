#include "features/mission-timers/MissionTimers.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/util/Util.h"
#include "common/lib/log/Log.h"
#include "shared/game/Game.h"
#include "shared/game/Gxt.h"
#include "shared/game/Script.h"
#include "shared/net/Session.h"
#include "shared/ui/Ui.h"

namespace coop::missiontimers {

std::function<int()> burglaryNoise;
std::function<bool()> ownDance;

namespace {

// COnscreenTimer of the PC (gta-reversed OnscreenTimer.h, 0x154 bytes): the clock (COnscreenTimerEntry, 0x40: variable
// 0, label key 4, enabled 0x38), then 4 counters (COnscreenCounterEntry, 0x44 each from 0x40: variable 0, the maximum's
// variable 4, label key 8, type 0x12, enabled 0x3E, HUD colour 0x40)
constexpr size_t kBlock = 0x154;
enum { COUNTER_NUMBER = 0, COUNTER_BAR = 1, COUNTER_DOUBLE = 2 };

struct Line {
    std::string key;
    int type = -1;  // -1: the clock
    int32_t value = 0, max = 0;
    uint32_t colour = 0;
};
std::vector<Line> g_lines;
std::string g_table;
uint64_t g_recvMs = 0;

// "Home Invasion"'s noise meter, ours (the PC's UpdateOwnNoise, as GUNS1 heaps it for its player): the sound level
// where we stand x1.6, what is over 20 adds up, 1% fades a frame; full, the host's game makes its own full
const char* const kNoiseKey = "GUNS1_5";
float g_noise = 0.0f;
bool g_noiseShown = false;  // inside: our value in place of the host's
uint64_t g_loudSentMs = 0;

std::string Key(const uint8_t* p) { return std::string((const char*)p, strnlen((const char*)p, 10)); }

// the HUD's colours (CHudColours, eHudColours) the counters are given
uint32_t HudColour(uint32_t id) {
    static const uint32_t kColours[] = {0xFFB4191D, 0xFF36682C, 0xFF323C7F, 0xFFACCBF1, 0xFFE1E1E1, 0xFF000000, 0xFF906210,
                                        0xFFA86EFC, 0xFF969696, 0xFF680000, 0xFF263A1C, 0xFFE6DAC2, 0xFF2C3444, 0xFF325A9F,
                                        0xFFF0D200};
    return id < sizeof kColours / sizeof kColours[0] ? kColours[id] : 0xFFE1E1E1;
}

void HandleOnscreen(uint8_t from, Reader& r) {
    std::vector<uint8_t> block = r.Bytes(kBlock);
    int32_t values[9];
    for (int32_t& v : values) v = r.I32();
    std::string table = r.Str(8);
    if (!r.Ok() || block.size() != kBlock || !net::Net().FromStory(from)) return;
    std::vector<Line> lines;
    const uint8_t* b = block.data();
    if (b[0x38] && *(const uint32_t*)b) lines.push_back({Key(b + 0x04), -1, values[0], 0, 0xFFE1E1E1});
    for (int i = 0; i < 4; ++i) {
        const uint8_t* c = b + 0x40 + i * 0x44;
        if (!c[0x3E] || !*(const uint32_t*)c) continue;
        int type = *(const uint16_t*)(c + 0x12);
        lines.push_back({Key(c + 0x08), type, values[1 + i * 2], values[2 + i * 2], HudColour(*(const uint32_t*)(c + 0x40))});
    }
    g_lines = std::move(lines);
    g_table = table;
    g_recvMs = NowMs();
}

}  // namespace

void Install() { net::Net().SetHandler(proto::G_ONSCREEN, HandleOnscreen); }

void Update() {
    static auto findPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    void* me = findPlayerPed ? findPlayerPed(-1) : nullptr;
    bool meter = false;
    for (const Line& l : g_lines) meter |= l.key == kNoiseKey;
    meter = meter && me && NowMs() - g_recvMs <= 2000 && net::Net().Online() && !net::Net().IsHost();
    g_noiseShown = meter && game::Field<int8_t>(me, 0x4B) != 0;  // CEntity's area: in the house
    if (!g_noiseShown) {
        g_noise = 0.0f;
        return;
    }
    auto* m = game::Field<uint8_t*>(me, 0x18);
    game::CVector at = m ? *(game::CVector*)(m + 0x30) : game::Field<game::CVector>(me, 0x08);
    // Our own sounds only: with -1 the game sums every source's (CEventGlobalGroup::GetSoundLevel), and the other
    // player's copy is a player here, whose running steps made our meter fill while we crept by it (26.11).
    static auto getPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    int ours = getPedRef ? getPedRef(me) : -1;
    float level = 0.0f;
    game::Cmd(0x0855).I(ours).F(at.x).F(at.y).F(at.z).Out(&level).Run();  // GET_SOUND_LEVEL_AT_COORDS
    level = std::isfinite(level) ? level * 1.6f : 0.0f;
    if (level > 20.0f) g_noise += level - 20.0f;
    g_noise = std::min(g_noise * 0.99f, 1000.0f);
    if (g_noise >= 100.0f && NowMs() - g_loudSentMs > 2000) {
        g_loudSentMs = NowMs();
        Writer w(proto::G_NOISE);
        net::Net().Send(proto::CH_RELIABLE, w);
        LOGI("Our noise meter is full: the colonel hears us");
    }
}

void Draw() {
    if (g_lines.empty() || NowMs() - g_recvMs > 2000 || !net::Net().Online()) return;  // stale: the host's game gone or paused
    if (ownDance && ownDance()) return;
    // none in a scene with the bars up, as the game's own (CHud::Draw skips DrawMissionTimers with TheCamera.m_WideScreenOn,
    // 0x43): the host's timer stood over a scripted scene's picture here
    static auto* camera = (const uint8_t*)game::Addr("TheCamera");
    if (camera && camera[0x43]) return;
    // Where and how the game itself shows them (CWidgetMissionTimers::Draw): at the top middle in its timers widget's
    // place, a dark band each across it, the label left in the timer's colour, the value right in the HUD's light blue,
    // under our SA:COOP button. Without that widget: at the right as the PC's (25.11: the right column's buttons and our
    // microphone stood over them).
    float W = ui::ScreenW(), H = ui::ScreenH(), size = 0.034f, step = ui::LineHeight(size) * 1.25f;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool band = ui::GameWidget(ui::kTimersWidget, x0, y0, x1, y1) && x1 - x0 > W * 0.1f;
    float right = band ? x1 - H * 0.015f : W - H * 0.04f, y = band ? ui::BandsTop(std::max(y0, H * 0.1f)) : H * 0.26f;
    float top = y;
    for (Line l : g_lines) {
        if (l.key == kNoiseKey) {  // each player's own: ours while we are in the house, none outside
            if (!g_noiseShown) continue;
            l.value = std::clamp((int)g_noise, 0, 100);
        }
        if (l.key == "BURG25") {  // a joint burglary's noise meter: ours (joint-jobs), none while we are out of a house
            int own = burglaryNoise ? burglaryNoise() : -1;
            if (own < 0) continue;
            l.value = own;
        }
        std::string label = ui::FromGame(game::GxtByKey(l.key.c_str(), g_table), ui::RussianFont());
        char value[32];
        if (l.type < 0) {
            int s = std::max(0, l.value) / 1000;
            snprintf(value, sizeof value, "%d:%02d", s / 60, s % 60);
        } else if (l.type == COUNTER_DOUBLE) {
            snprintf(value, sizeof value, "%d/%d", l.value, l.max);
        } else {
            snprintf(value, sizeof value, "%d", l.value);
        }
        uint32_t colour = l.type < 0 ? 0xFFE1E1E1 : l.colour;
        if (band) ui::Rect(x0, y - step * 0.1f, x1, y + step * 0.9f, 0xB0000000);
        if (l.type == COUNTER_BAR) {  // the game's bar: the value out of 100
            float bw = band ? (x1 - x0) * 0.45f : H * 0.16f, bh = ui::LineHeight(size) * 0.55f, by = y + (ui::LineHeight(size) - bh) * 0.5f;
            float fill = std::clamp(l.value / 100.0f, 0.0f, 1.0f);
            ui::Rect(right - bw - 2, by - 2, right + 2, by + bh + 2, 0xC0000000);
            ui::Rect(right - bw, by, right - bw + bw * fill, by + bh, colour);
            if (band) ui::Text(x0 + H * 0.015f, y, label, size, colour);
            else ui::Text(right - bw - H * 0.02f, y, label, size, colour, ui::RIGHT);
        } else if (band) {
            ui::Text(x0 + H * 0.015f, y, label, size, colour);
            ui::Text(right, y, value, size, 0xFF5D8EBE, ui::RIGHT);
        } else {
            ui::Text(right, y, label.empty() ? std::string(value) : label + "  " + value, size, colour, ui::RIGHT);
        }
        y += step;
    }
    if (band) ui::Reserve(x0, top - step * 0.1f, x1, y);  // the chat wraps its lines before them
    if (band) ui::BandsUsed(y);
}

void Clear() {
    g_lines.clear();
    g_noise = 0.0f;
    g_noiseShown = false;
}

}  // namespace coop::missiontimers
