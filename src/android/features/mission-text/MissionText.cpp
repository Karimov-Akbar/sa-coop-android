#include "features/mission-text/MissionText.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <deque>
#include <string>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"
#include "shared/game/Gxt.h"
#include "shared/game/Script.h"
#include "shared/net/Session.h"

namespace coop::missiontext {

const int16_t* (*shownText)(const int16_t*, bool) = nullptr;
bool (*sceneHere)() = nullptr;

namespace {

using game::Field;

// G_TEXT's kinds (the PC's Missions.cpp)
enum : uint8_t { TXT_MSG = 1, TXT_MSG_Q, TXT_BIG, TXT_BIG_Q, TXT_HELP, TXT_CLEAR, TXT_CLEAR_SMALL, TXT_CS_LINE, TXT_TUNE };

using Text = int16_t*;  // the mobile build's texts: UTF-16 (CText::Get returns short*)
void (*AddMessage)(const char*, Text, uint32_t, uint16_t, bool);
void (*AddMessageJumpQ)(const char*, Text, uint32_t, uint16_t, bool);
void (*AddMessageWithNumber)(const char*, Text, uint32_t, uint16_t, int, int, int, int, int, int, bool);
void (*AddMessageJumpQWithNumber)(Text, uint32_t, uint16_t, int, int, int, int, int, int, bool);
void (*AddBigMessage)(Text, uint32_t, uint16_t);
void (*AddBigMessageQ)(Text, uint32_t, uint16_t);
void (*AddBigMessageWithNumber)(Text, uint32_t, uint16_t, int, int, int, int, int, int);
void (*AddBigMessageWithNumberQ)(Text, uint32_t, uint16_t, int, int, int, int, int, int);
void (*SetHelpMessage)(const char*, Text, bool, bool, bool, uint32_t);
void (*ClearMessages)(uint8_t);
void (*ClearSmallMessagesOnly)();
// no key of ours: AddMessage copies the key it is given, CHud::SetHelpMessage passes its own on to the brief list
const char kNoKey[8] = "";

// The game keeps a message's text by its pointer: the host's own text (a key the phone has not) lives here a while
std::deque<std::u16string> g_pool;
Text Pooled(const std::string& pc) {
    std::u16string t;
    for (unsigned char c : pc) t.push_back(c < 128 ? c : u'?');  // the PC's own letters past ASCII are its font's
    g_pool.push_back(std::move(t));
    if (g_pool.size() > 64) g_pool.pop_front();
    return (Text)g_pool.back().c_str();
}

// A cutscene's subtitle of the host (TXT_CS_LINE, the PC's ShowHostLines, #55). Our own copy of the host's cutscene
// prints its lines itself; the host's is shown only when ours printed none like it (a key this game has not): at once
// with no copy here (it was not loaded: our player in the air or on the water), else once our copy is past that moment
// (it may run seconds behind).
struct HostLine {
    Text text;
    uint32_t time;
    uint16_t flag;
    int at;  // ms into the host's cutscene
};
std::deque<HostLine> g_hostLines;
std::deque<std::pair<std::u16string, uint64_t>> g_ownLines;  // the lines our copy printed lately
uint32_t (*CutsceneTimeMs)() = nullptr;
const bool* g_csRunning = nullptr;
const uint8_t* g_settings = nullptr;  // MobileSettings::settings: the subtitles at +0x3D0 (as the script's ~z~ lines)
std::u16string Str(const int16_t* t) {
    std::u16string s;
    for (int i = 0; t && t[i] && i < 399; ++i) s.push_back((char16_t)t[i]);
    return s;
}
bool SubtitlesOn() { return !g_settings || Field<int32_t>(g_settings, 0x3D0) != 0; }
bool PrintedLately(const std::u16string& t) {
    uint64_t now = NowMs();
    while (!g_ownLines.empty() && now - g_ownLines.front().second > 15000) g_ownLines.pop_front();
    for (const auto& line : g_ownLines)
        if (line.first == t) return true;
    return false;
}

// A host's own text (a key this game has not) as the game will show it. Each ~1~ becomes a number of up to 9 letters
// (the numbers are kept so, below), and the shown message goes through buffers of 400 letters on the stack
// (CMessages::Display, InsertStringInString: REA 0x69DDB8, 0x69E0FC) with no bound: a text made to grow past them wrote
// over the stack (the PC's security check of 09.12). ~k~ (a key's name) and ~a~ (a string) grow by what the game puts
// there: a PC's key tip means nothing on a phone, so such a text is not shown.
bool FitsShown(const std::string& text) {
    size_t numbers = 0;
    for (size_t i = 0; i + 2 < text.size(); ++i) {
        if (text[i] != '~' || text[i + 2] != '~') continue;
        char c = (char)tolower((unsigned char)text[i + 1]);
        if (c == 'k' || c == 'a') return false;
        numbers += c == '1';
    }
    return numbers <= 6 && text.size() + 6 * numbers <= 399;
}

void HandleText(uint8_t from, Reader& r) {
    uint8_t kind = r.U8();
    std::string text = r.Str(399);
    uint32_t time = r.U32();
    uint16_t flag = r.U16();
    int n[6] = {};
    bool hasNums = r.U8() != 0;
    if (hasNums)
        for (int& v : n) v = r.I32();
    uint8_t bools = r.U8();
    uint32_t hash = r.U32();
    std::string table = r.Str(8);
    auto& session = net::Net();
    if (!r.Ok() || !session.FromStory(from)) return;
    if ((kind == TXT_BIG || kind == TXT_BIG_Q) && flag > 6) return;  // CMessages::BIGMessages has 7 styles
    // CMessages::InsertNumberInString writes each number with "%d" into a buffer of 10 (REA 0x69DEA8, 0x69EAB0): a
    // number of more letters overran it, with our own texts too
    for (int& v : n) v = std::clamp(v, -99999999, 999999999);
    Text t = game::GxtByHash(hash, table);
    if (!t && !text.empty()) {
        // a key this phone has not (a PC's tip about its keys, a mod's text): readable here only in plain ASCII, the host's
        // other letters are its font's and came out as question marks
        if (std::any_of(text.begin(), text.end(), [](unsigned char c) { return c >= 128; })) return;
        if (!FitsShown(text)) {
            static int told = 0;
            if (told++ < 5) LOGW("The host's text (%zu letters) would not fit the game's buffers as shown: left out", text.size());
            return;
        }
        t = Pooled(text);
    }
    // the host's lines without CJ's name where its skin's voice says them (features/skins)
    if ((kind == TXT_MSG || kind == TXT_MSG_Q) && t && shownText && !(t = (Text)shownText(t, true))) return;
    switch (kind) {
    case TXT_MSG:
        if (!t || !AddMessage) return;
        if (hasNums && AddMessageWithNumber) AddMessageWithNumber(kNoKey, t, time, flag, n[0], n[1], n[2], n[3], n[4], n[5], bools & 1);
        else AddMessage(kNoKey, t, time, flag, bools & 1);
        break;
    case TXT_MSG_Q:
        if (!t || !AddMessageJumpQ) return;
        if (hasNums && AddMessageJumpQWithNumber) AddMessageJumpQWithNumber(t, time, flag, n[0], n[1], n[2], n[3], n[4], n[5], bools & 1);
        else AddMessageJumpQ(kNoKey, t, time, flag, bools & 1);
        break;
    case TXT_BIG:
        if (!t || !AddBigMessage) return;
        if (hasNums && AddBigMessageWithNumber) AddBigMessageWithNumber(t, time, flag, n[0], n[1], n[2], n[3], n[4], n[5]);
        else AddBigMessage(t, time, flag);
        break;
    case TXT_BIG_Q:
        if (!t || !AddBigMessageQ) return;
        if (hasNums && AddBigMessageWithNumberQ) AddBigMessageWithNumberQ(t, time, flag, n[0], n[1], n[2], n[3], n[4], n[5]);
        else AddBigMessageQ(t, time, flag);
        break;
    case TXT_HELP:
        // none: the help goes (CHud::SetHelpMessage clears its queue), as the PC's
        if (SetHelpMessage) SetHelpMessage(kNoKey, t, bools & 1, (bools & 2) != 0, (bools & 4) != 0, 0);
        break;
    case TXT_CLEAR:
        if (ClearMessages) ClearMessages(flag != 0);
        break;
    case TXT_CLEAR_SMALL:
        if (ClearSmallMessagesOnly) ClearSmallMessagesOnly();
        break;
    case TXT_TUNE: game::Cmd(0x0394).I(flag).Run(); break;  // PLAY_MISSION_PASSED_TUNE
    case TXT_CS_LINE:
        if (!t || !hasNums || !AddMessageJumpQ) return;
        if (!sceneHere || !sceneHere()) {  // no copy here: the host's line now
            if (shownText) t = (Text)shownText(t, true);
            if (t && SubtitlesOn()) AddMessageJumpQ(kNoKey, t, time, flag, false);
            return;
        }
        if (g_hostLines.size() < 64) g_hostLines.push_back({t, time, flag, n[0]});
        break;
    default: break;
    }
}

}  // namespace

void NoteOwnSceneLine(const int16_t* text) {
    g_ownLines.emplace_back(Str(text), NowMs());
    if (g_ownLines.size() > 32) g_ownLines.pop_front();
}

void Update() {
    if (g_hostLines.empty()) return;
    if (!g_csRunning || !*g_csRunning) {
        if (!sceneHere || !sceneHere()) g_hostLines.clear();  // our copy is over, or never came
        return;
    }
    int now = CutsceneTimeMs ? (int)CutsceneTimeMs() : 0;
    while (!g_hostLines.empty() && now > g_hostLines.front().at + 300) {
        HostLine l = g_hostLines.front();
        g_hostLines.pop_front();
        Text shown = shownText ? (Text)shownText(l.text, true) : l.text;  // as our own lines are shown
        if (PrintedLately(Str(l.text)) || !shown || PrintedLately(Str(shown))) continue;
        uint32_t gone = (uint32_t)(now - l.at), left = l.time > gone ? l.time - gone : 0;
        if (left > 500 && SubtitlesOn() && AddMessageJumpQ) AddMessageJumpQ(kNoKey, shown, left, l.flag, false);
        LOGD("Cutscene subtitle from the host shown (this game printed none at %d ms)", l.at);
    }
}

void Install() {
    using game::Fn;
    AddMessage = Fn<decltype(AddMessage)>("_ZN9CMessages10AddMessageEPKcPsjtb");
    AddMessageJumpQ = Fn<decltype(AddMessageJumpQ)>("_ZN9CMessages15AddMessageJumpQEPKcPsjtb");
    AddMessageWithNumber = Fn<decltype(AddMessageWithNumber)>("_ZN9CMessages20AddMessageWithNumberEPKcPsjtiiiiiib");
    AddMessageJumpQWithNumber = Fn<decltype(AddMessageJumpQWithNumber)>("_ZN9CMessages25AddMessageJumpQWithNumberEPsjtiiiiiib");
    AddBigMessage = Fn<decltype(AddBigMessage)>("_ZN9CMessages13AddBigMessageEPsjt");
    AddBigMessageQ = Fn<decltype(AddBigMessageQ)>("_ZN9CMessages14AddBigMessageQEPsjt");
    AddBigMessageWithNumber = Fn<decltype(AddBigMessageWithNumber)>("_ZN9CMessages23AddBigMessageWithNumberEPsjtiiiiii");
    AddBigMessageWithNumberQ = Fn<decltype(AddBigMessageWithNumberQ)>("_ZN9CMessages24AddBigMessageWithNumberQEPsjtiiiiii");
    SetHelpMessage = Fn<decltype(SetHelpMessage)>("_ZN4CHud14SetHelpMessageEPKcPsbbbj");
    ClearMessages = Fn<decltype(ClearMessages)>("_ZN9CMessages13ClearMessagesEh");
    ClearSmallMessagesOnly = Fn<decltype(ClearSmallMessagesOnly)>("_ZN9CMessages22ClearSmallMessagesOnlyEv");
    CutsceneTimeMs = Fn<decltype(CutsceneTimeMs)>("_ZN12CCutsceneMgr29GetCutsceneTimeInMillesecondsEv");
    g_csRunning = (const bool*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    g_settings = (const uint8_t*)game::Addr("_ZN14MobileSettings8settingsE");
    net::Net().SetHandler(proto::G_TEXT, HandleText);
}

}  // namespace coop::missiontext
