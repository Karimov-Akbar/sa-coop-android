// The launcher's C++ part (libsacooplauncher.so): the request to join an open game and the host's sealed answer, made
// by common/api/lobby as on the PC launcher. The launcher's Java reads the list itself (Lobby.java); the Curve25519 key
// and the sealing of the answer are here, and what the network check asks (NetCheck.java; the PC's features/netcheck).
// Nothing of the game: this library loads before the game's own.
#include <arpa/inet.h>
#include <jni.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "common/api/lobby/Lobby.h"
#include "common/api/nat-traversal/NatTraversal.h"
#include "common/api/nat-traversal/ZtLink.h"
#include "common/lib/crypto/Crypto.h"
#include "common/lib/save/SaveTitle.h"
#include "common/lib/util/Util.h"

using namespace coop;

namespace {

std::string Hex(const uint8_t* p, size_t n) {
    static const char d[] = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) s += d[p[i] >> 4], s += d[p[i] & 15];
    return s;
}

bool Unhex(const std::string& s, uint8_t* out, size_t n) {
    if (s.size() != n * 2) return false;
    for (size_t i = 0; i < n; ++i) {
        int v = 0;
        for (int k = 0; k < 2; ++k) {
            char c = s[2 * i + k];
            int x = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (x < 0) return false;
            v = v * 16 + x;
        }
        out[i] = (uint8_t)v;
    }
    return true;
}

std::string Str(JNIEnv* env, jstring s) {
    if (!s) return {};
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string out = c ? c : "";
    if (c) env->ReleaseStringUTFChars(s, c);
    return out;
}

jobjectArray Strings(JNIEnv* env, const std::vector<std::string>& v) {
    jobjectArray a = env->NewObjectArray((jsize)v.size(), env->FindClass("java/lang/String"), nullptr);
    for (size_t i = 0; i < v.size(); ++i) {
        jstring s = env->NewStringUTF(v[i].c_str());
        env->SetObjectArrayElement(a, (jsize)i, s);
        env->DeleteLocalRef(s);
    }
    return a;
}

constexpr uint16_t kTestPort = 27788;  // not the game's, as the PC's check: a running server keeps its own mapping

// where three STUN servers see one socket of ours
std::vector<nat::Endpoint> AskStun() {
    std::vector<nat::Endpoint> seen;
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP);
    if (s < 0) return seen;
    const auto& servers = nat::StunServers();
    struct Id {
        uint8_t b[12];
    };
    std::vector<Id> ids;
    for (size_t i = 0; i < servers.size() && i < 3; ++i) {
        uint8_t req[20];
        ids.push_back({});
        nat::BuildStunRequest(req, ids.back().b);
        size_t colon = servers[i].rfind(':');
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (colon == std::string::npos ||
            getaddrinfo(servers[i].substr(0, colon).c_str(), servers[i].substr(colon + 1).c_str(), &hints, &res) != 0 || !res)
            continue;
        sendto(s, req, sizeof req, 0, res->ai_addr, res->ai_addrlen);
        freeaddrinfo(res);
    }
    seen.assign(ids.size(), nat::Endpoint{});
    auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
    while (std::chrono::steady_clock::now() < until &&
           !std::all_of(seen.begin(), seen.end(), [](const nat::Endpoint& e) { return e.Valid(); })) {
        pollfd p{s, POLLIN, 0};
        if (poll(&p, 1, 200) <= 0) continue;
        uint8_t buf[512];
        ssize_t n = recv(s, buf, sizeof buf, 0);
        for (size_t i = 0; n > 0 && i < ids.size(); ++i) {
            nat::Endpoint ep;
            if (nat::ParseStunResponse(buf, (size_t)n, ids[i].b, ep)) seen[i] = ep;
        }
    }
    close(s);
    return seen;
}

}  // namespace

extern "C" JNIEXPORT jobjectArray JNICALL Java_com_sacoop_launcher_Native_newPair(JNIEnv* env, jclass) {
    crypto::KexPair p = crypto::NewKexPair();
    std::vector<std::string> out = {Hex(p.priv, sizeof p.priv), Hex(p.pub, sizeof p.pub)};
    memset(&p, 0, sizeof p);
    return Strings(env, out);
}

extern "C" JNIEXPORT jobjectArray JNICALL Java_com_sacoop_launcher_Native_openAnswer(JNIEnv* env, jclass, jstring privHex,
                                                                                    jstring pubHex, jstring reply,
                                                                                    jstring hostPubHex, jstring id, jstring text) {
    crypto::KexPair mine;
    lobby::Ask ask;
    uint8_t hostPub[crypto::kPubLen];
    std::string code, password;
    int result = -1;
    if (Unhex(Str(env, privHex), mine.priv, sizeof mine.priv) && Unhex(Str(env, pubHex), mine.pub, sizeof mine.pub) &&
        Unhex(Str(env, hostPubHex), hostPub, sizeof hostPub)) {
        memcpy(ask.pub, mine.pub, sizeof ask.pub);
        ask.reply = Str(env, reply);
        result = lobby::OpenAnswer(mine, ask, hostPub, Str(env, id), Str(env, text), code, password);
    }
    memset(&mine, 0, sizeof mine);
    if (result != 1) code.clear(), password.clear();
    return Strings(env, {std::to_string(result), code, password});
}

extern "C" JNIEXPORT jint JNICALL Java_com_sacoop_launcher_Native_codeKind(JNIEnv* env, jclass, jstring text) {
    std::string s = Trim(Str(env, text));
    nat::Endpoint ep;
    uint64_t secret = 0;
    if (nat::ParseInviteCode(s, ep, secret)) return 1;
    if (nat::Endpoint::Parse(s.find(':') == std::string::npos ? s + ":7788" : s, ep)) return 2;
    return nat::IsOldInviteCode(s) ? 3 : 0;
}

extern "C" JNIEXPORT jstring JNICALL Java_com_sacoop_launcher_Native_missionTitle(JNIEnv* env, jclass, jstring key) {
    const char* title = save::MissionTitle(Str(env, key));
    return env->NewStringUTF(title ? title : "");
}

// ---- «Проверить связь» (NetCheck.java): each waits for its answer on a thread of Java's
extern "C" JNIEXPORT jobjectArray JNICALL Java_com_sacoop_launcher_Native_checkUpnp(JNIEnv* env, jclass) {
    nat::UpnpResult r = nat::UpnpMapPort(kTestPort, "SA-COOP check");
    if (r.ok) nat::UpnpUnmapPort(r, kTestPort);
    return Strings(env, {r.ok ? "1" : "0", r.externalIp});
}

// the outside address: 0 nobody answered, 1 the phone's own, 2 shared by the provider (the router's own outside is a
// private one), 3 the router gives each server another port, 4 the router's
extern "C" JNIEXPORT jint JNICALL Java_com_sacoop_launcher_Native_checkOuter(JNIEnv* env, jclass, jstring routerIp) {
    std::vector<nat::Endpoint> seen = AskStun();
    uint32_t ip = 0;
    for (const nat::Endpoint& e : seen)
        if (e.Valid()) ip = e.ip;
    if (!ip) return 0;
    bool onePort = true, stepping = false;
    nat::OuterAddresses(seen.data(), (int)seen.size(), onePort, stepping);
    std::vector<uint32_t> own = nat::LocalAddresses();
    if (std::find(own.begin(), own.end(), ip) != own.end()) return 1;
    in_addr router{};
    if (inet_pton(AF_INET, Str(env, routerIp).c_str(), &router) == 1 && nat::IsPrivateIp(router.s_addr)) return 2;
    // without UPnP the router does not say: mobile data's own address (100.64/10) is a shared one as well
    for (uint32_t a : own)
        if ((ntohl(a) >> 22) == (100u << 2 | 1u)) return 2;
    return onePort ? 4 : 3;
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_sacoop_launcher_Native_checkZeroTier(JNIEnv* env, jclass, jstring dir) {
    auto link = std::make_unique<nat::ZtLink>();
    bool online = link->Start(Utf8ToWide(Str(env, dir)), [](uint64_t, uint64_t, const uint8_t*, size_t) {});
    for (int i = 0; online && i < 200 && !link->Online() && !link->Failure(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    online = online && link->Online();
    link->Stop();
    return online ? JNI_TRUE : JNI_FALSE;
}
