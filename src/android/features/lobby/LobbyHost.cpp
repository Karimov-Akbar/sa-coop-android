// The hosting phone's game in the list of open games: the PC's features/lobby/Lobby.cpp, its requests asked with the
// phone's yes/no box instead of Y and N. The invite link (15.12) takes requests on the same topic: «Поделиться» starts
// the session without putting the game in the list, and its requests come into the same box.
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#include "common/api/nat-traversal/NatTraversal.h"
#include "common/config/version/Version.h"
#include "common/lib/log/Log.h"
#include "common/lib/save/SaveTitle.h"
#include "common/lib/util/Util.h"
#include "features/lobby/Lobby.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/Dialogs.h"
#include "shared/ui/chat/Chat.h"

namespace coop::lobbyhost {

namespace {

constexpr uint64_t kAskKeptMs = 60000;  // a request not answered in a minute is dropped (the asking side waits 75 s)
constexpr size_t kMaxAsks = 8;          // a flood of requests asks no more than this
// a yes in the first second of the box is not taken (the PC's 09.12 guard: a tap meant for something else under a box
// that just came up would hand a stranger the code and the password); the box asks again
constexpr uint64_t kAnswerAfterMs = 1000;

struct Pending {
    lobby::Ask ask;
    uint64_t until = 0;
};

std::mutex g_mutex;
std::deque<Pending> g_asks;  // filled by the signalling threads, answered on the game's
lobby::Session g_session;
std::unique_ptr<nat::SignalHub> g_hub;
uint64_t g_nextAnnounce = 0, g_lastAnnounce = 0;
bool g_changed = false;
size_t g_players = 0;
std::string g_mission;   // how far the host's story is, for the list
std::string g_onScreen;  // the reply topic of the request in the box, empty when none is shown
uint64_t g_shownAt = 0;
bool g_started = false;  // an earlier run's game ended in the list, if it fell there
bool g_byLink = false;   // «Поделиться» took requests: by the link, until this server ends
bool g_listed = false;   // announced in the list: its end goes there when it leaves

std::wstring EndFile() { return Utf8ToWide(Cfg().dir + "/") + lobby::kEndFile; }

int Players() { return (int)net::Net().Peers().size() + 1; }

// The title of the last story mission passed (CStats::LastMissionPassedName, its GXT key), empty in a new game: what
// the PC's host has from the name of the save it loaded
std::string StoryNow() {
    static auto* key = (const char*)game::Addr("_ZN6CStats21LastMissionPassedNameE");
    const char* title = key ? save::MissionTitle(std::string(key, strnlen(key, 8))) : nullptr;
    return title ? title : "";
}

void Announce() {
    lobby::Game g = g_session.game;
    g.players = Players();
    g.max = Cfg().maxPlayers;
    g.language = lobby::KnownLanguage(Cfg().lobbyLanguage) ? Cfg().lobbyLanguage : i18n::Code(i18n::Current());
    g.version = Format("%s/%u", COOP_VERSION_STR, (unsigned)kProtocolVersion);
    g.host = Cfg().nick;
    g.mission = g_mission;
    nat::SignalPublishAsync(lobby::kTopic, lobby::Announce(g));
}

void Start() {
    lobby::SendEnd(EndFile());
    g_session = lobby::NewSession();
    g_listed = false;
    g_nextAnnounce = 0, g_lastAnnounce = 0, g_changed = false;
    g_hub = std::make_unique<nat::SignalHub>();
    g_hub->Start(lobby::AskTopic(g_session.game.id), [](const std::string& text) {
        lobby::Ask ask;
        if (!lobby::ParseAsk(text, ask)) return;
        ask.nickname = SanitizeNickname(ask.nickname);
        if (ask.nickname.empty()) return;
        std::lock_guard<std::mutex> lock(g_mutex);
        int same = 0;
        for (const Pending& p : g_asks) {
            if (p.ask.reply == ask.reply) return;
            same += p.ask.nickname == ask.nickname;
        }
        // The same player again: its first request may be one nobody listens to any more (the link opened once more), so a
        // second is asked about too. It does not take the first one's place: the name may be another player's (the PC's).
        if (same < 2 && g_asks.size() < kMaxAsks) g_asks.push_back({ask, NowMs() + kAskKeptMs});
    });
    LOGI("Lobby: requests to join taken (%s)", Cfg().lobbyPublic ? "the list of open games" : "the invite link");
}

// The box of the list is out of reach while a server runs (the window's form is of no session), so a game leaves the
// list only with its session: an end sent for an id that goes on would hide it there for kKeptSec.
void Stop(int waitMs = 0) {
    if (!g_hub) return;
    if (std::exchange(g_listed, false) && !lobby::SendEnd(EndFile(), waitMs))
        nat::SignalPublishAsync(lobby::kTopic, lobby::Gone(g_session));  // no file could be kept
    std::thread([hub = std::shared_ptr<nat::SignalHub>(g_hub.release())] { hub->Stop(); }).detach();
    std::lock_guard<std::mutex> lock(g_mutex);
    g_asks.clear();
    g_onScreen.clear();
    LOGI("Lobby: no requests taken now");
}

void SendAnswer(const lobby::Ask& ask, bool yes) {
    nat::SignalPublishAsync(lobby::ReplyTopic(ask.reply), lobby::Answer(g_session.pair, ask, g_session.game.id, yes,
                                                                        net::Net().Invite(), Cfg().password));
    LOGI("Lobby: a request %s", yes ? "accepted" : "refused");
}

// the front request in the box (called without g_mutex: the dialog may ask `still` at once); its answer comes on the
// game's thread (the dialogs' answers run there)
void AskFront(const lobby::Ask& ask) {
    ui::AskYesNo("SA:COOP", Format(TR("%s хочет войти в вашу игру", "%s wants to join your game"), ask.nickname.c_str()),
                 TR("Принять", "Let in"), TR("Отказать", "Decline"),
                 [ask](bool yes) {
                     std::lock_guard<std::mutex> lock(g_mutex);
                     if (g_onScreen != ask.reply) return;
                     g_onScreen.clear();
                     if (yes && NowMs() - g_shownAt < kAnswerAfterMs) return;  // too soon: the box comes again
                     if (!g_hub) return;
                     SendAnswer(ask, yes);
                     if (yes) chat::Add(Format(TR("Игрок %s получил код и сейчас войдёт.",
                                                  "%s has the code and is joining now."), ask.nickname.c_str()),
                                        0xFFC8C8C8);
                     if (!g_asks.empty() && g_asks.front().ask.reply == ask.reply) g_asks.pop_front();
                 },
                 [reply = ask.reply] {
                     std::lock_guard<std::mutex> lock(g_mutex);
                     return g_hub && !g_asks.empty() && g_asks.front().ask.reply == reply;
                 });
}

void DropStale() {
    uint64_t now = NowMs();
    while (!g_asks.empty() && now >= g_asks.front().until) {
        if (g_asks.front().ask.reply == g_onScreen) g_onScreen.clear();
        g_asks.pop_front();
    }
    // a full game drops the requests unanswered: no place to ask about, and each answer is four messages of the host's
    // daily quota on the signalling servers, which its invite code needs too (the PC's, 09.12)
    if (!g_asks.empty() && Players() >= Cfg().maxPlayers) {
        LOGI("Lobby: the game is full, %u request(s) dropped", (unsigned)g_asks.size());
        g_asks.clear();
        g_onScreen.clear();
    }
}

}  // namespace

void Leave() { Stop(1500); }

std::string ShareLink() {
    auto& net = net::Net();
    if (!net.Online() || !net.IsHost() || net.Invite().empty()) return {};
    g_byLink = true;
    if (!g_hub) Start();  // the list's session if the game is in it already: one id for both
    return lobby::Link(g_session.game);
}

void Update() {
    auto& net = net::Net();
    if (!std::exchange(g_started, true)) lobby::SendEnd(EndFile());
    bool serving = net.Online() && net.IsHost();
    if (!serving) g_byLink = false;  // the link's requests end with the server: the next one has a new key
    bool want = serving && !net.Invite().empty() && (Cfg().lobbyPublic || g_byLink);
    if (want && !g_hub) Start();
    else if (!want && g_hub) Stop();
    if (!g_hub) return;
    if (net.Peers().size() != g_players) g_players = net.Peers().size(), g_changed = true;  // the places left change
    if (std::string story = StoryNow(); story != g_mission) g_mission = story, g_changed = true;  // a save loaded, a mission passed
    uint64_t now = NowMs();
    if (Cfg().lobbyPublic && (now >= g_nextAnnounce || (g_changed && now - g_lastAnnounce >= lobby::kChangeGapSec * 1000ull))) {
        g_nextAnnounce = now + lobby::kAnnounceEverySec * 1000ull;
        g_lastAnnounce = now, g_changed = false;
        if (!std::exchange(g_listed, true)) lobby::KeepEnd(EndFile(), g_session);  // only a listed game has an end to send
        Announce();
    }
    lobby::Ask front;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        DropStale();
        if (g_asks.empty() || !g_onScreen.empty()) return;
        front = g_asks.front().ask;
        g_onScreen = front.reply;
        g_shownAt = NowMs();
    }
    AskFront(front);
}

}  // namespace coop::lobbyhost
