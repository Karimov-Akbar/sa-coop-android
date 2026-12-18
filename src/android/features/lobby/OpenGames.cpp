// The joining phone's side of the list of open games: the PC's features/lobby/OpenGames.cpp.
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>

#include "common/api/nat-traversal/NatTraversal.h"
#include "common/lib/crypto/Crypto.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "features/lobby/Lobby.h"

namespace coop::opengames {

namespace {

constexpr uint64_t kPollMs = 8000;   // the servers' answers to the list
constexpr uint64_t kWaitMs = 75000;  // the host answers in its game; its mod drops a request after a minute

State g_state = State::Idle;
std::vector<lobby::Listed> g_list;
std::shared_ptr<nat::SignalReplies> g_poll;
uint64_t g_pollSince = 0;
std::mutex g_mutex;  // the request: a signalling thread opens its answer, the game's thread reads it
Answer g_answer = Answer::None;
std::string g_code, g_password, g_host;
crypto::KexPair g_pair;
lobby::Ask g_ask;
lobby::Listed g_asked;
uint64_t g_askedAt = 0;
int g_askSerial = 0;  // answers to a request left behind are dropped
std::unique_ptr<nat::SignalHub> g_hub;
std::shared_ptr<nat::SignalReplies> g_sent;  // the request on the signalling servers

std::string RandomHex(size_t bytes) {
    std::string out;
    uint8_t b[32];
    crypto::Random(b, bytes);
    for (size_t i = 0; i < bytes; ++i) out += Format("%02x", b[i]);
    return out;
}

void StopHub() {
    if (!g_hub) return;
    // Stop waits for the subscriptions' threads (up to seconds): off the game's
    std::thread([hub = std::shared_ptr<nat::SignalHub>(g_hub.release())] { hub->Stop(); }).detach();
}

}  // namespace

void Refresh() {
    if (g_state == State::Loading) return;
    g_state = State::Loading;
    g_poll = nat::SignalPollAsync(lobby::kTopic, std::to_string(lobby::kKeptSec) + "s");
    g_pollSince = NowMs();
}

State Status() {
    if (g_state == State::Loading && g_poll && (g_poll->Finished() || NowMs() - g_pollSince > kPollMs)) {
        g_list = lobby::Collect(g_poll->ByTime());
        g_state = g_poll->ok > 0 ? State::Ready : State::Failed;
        g_poll.reset();
    }
    return g_state;
}

std::vector<lobby::Listed> List() { return g_list; }

void Ask(const lobby::Listed& game, const std::string& nickname) {
    Forget();
    std::lock_guard<std::mutex> lock(g_mutex);
    g_pair = crypto::NewKexPair();
    g_ask = lobby::Ask{};
    g_ask.nickname = nickname.empty() ? "Phone" : nickname;
    g_ask.reply = RandomHex(12);
    memcpy(g_ask.pub, g_pair.pub, crypto::kPubLen);
    g_asked = game;
    g_host = game.host;
    g_answer = Answer::Waiting;
    g_askedAt = NowMs();
    int serial = ++g_askSerial;
    // listening before the request goes: a quick host must not answer into nothing
    g_hub = std::make_unique<nat::SignalHub>();
    g_hub->Start(lobby::ReplyTopic(g_ask.reply), [serial](const std::string& text) {
        std::lock_guard<std::mutex> lock(g_mutex);
        // an answer after Silent counts too while a request lives: a slow line may lose the servers' word that they took it
        if (serial != g_askSerial || g_answer == Answer::Yes || g_answer == Answer::No || NowMs() - g_askedAt > kWaitMs) return;
        std::string code, password;
        int r = lobby::OpenAnswer(g_pair, g_ask, g_asked.pub, g_asked.id, text, code, password);
        if (r < 0) return;  // somebody else's message on the topic, or one with no invite code
        g_answer = r ? Answer::Yes : Answer::No;
        g_code = code, g_password = password;
        LOGI("Open games: the host %s", r ? "let us in" : "said no");
    });
    g_sent = nat::SignalPublishAsync(lobby::AskTopic(game.id), lobby::FormatAsk(g_ask));
    LOGI("Open games: asked to join a game of %s", game.modVersion.c_str());
}

Answer Asked() {
    std::lock_guard<std::mutex> lock(g_mutex);
    // no server took the request (blocked in this network): the host never gets it, so no minute of waiting (15.12)
    bool lost = g_sent && g_sent->Finished() && !g_sent->ok;
    if (g_answer == Answer::Waiting && (lost || NowMs() - g_askedAt > kWaitMs)) {
        LOGW("Open games: %s", lost ? "no signalling server took the request" : "the host did not answer");
        g_answer = Answer::Silent;
    }
    return g_answer;
}

std::string Code() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_code;
}

std::string Password() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_password;
}

std::string AskedHost() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_host;
}

void Forget() {
    std::lock_guard<std::mutex> lock(g_mutex);
    ++g_askSerial;
    StopHub();
    g_answer = Answer::None;
    g_code.clear(), g_password.clear();
}

}  // namespace coop::opengames
