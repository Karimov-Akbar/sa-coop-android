#include "features/radio/Radio.h"
#include "features/radio/TrackPoint.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <map>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/game/Game.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/chat/Chat.h"

namespace coop::radio {

namespace {

using game::Field;

// CAERadioTrackManager: this build's layout is the PC's (StartRadio, Service, CheckForStationRetune of 2.11.311)
constexpr int kMode = 0x68;          // m_nMode: 2 playing
constexpr int kListedUp = 0x6C, kListedDown = 0x70;  // retune presses not acted on yet
constexpr int kMenuRequest = 0x78, kScriptRequest = 0x7C;
constexpr int kRequested = 0x88;     // m_RequestedSettings (tRadioSettings): what Service plays next
constexpr int kActive = 0xC4;        // m_ActiveSettings: what plays now
// tRadioSettings
constexpr int kQueue = 0x00, kPlayingTrack = 0x14, kPlayTime = 0x1C, kTrackLength = 0x20, kFlags = 0x24, kStation = 0x25,
              kBass = 0x26, kBassGain = 0x28, kTypes = 0x2C, kIndices = 0x33, kQueueLength = 5;
enum : int8_t { RADIO_USER = 12, RADIO_OFF = 13 };
enum : int32_t { MODE_PLAYING = 2 };
enum : int { RETUNE_START = 0x22, CLICK_ON = 0x25, CLICK_OFF = 0x26 };  // AE_FRONTEND_RADIO_*
constexpr uint64_t kResendMs = 3000, kStaleMs = 10000, kSettleMs = 5000;
constexpr int kMaxFixes = 2;            // then left as it is: a stream that does not keep the point would restart every time
constexpr int32_t kBehindMs = 30000;    // the driver this far into its next track while ours still plays: retuned
constexpr int32_t kResyncMs = 3000;     // ours this far from the driver's point in the same song: put on it once
constexpr int32_t kFlowedMs = 3000;     // a track that followed another one is sent once it sounds this long
constexpr int32_t kSteadyMs = 1500;     // two messages' points of a track this far from the time between them: not trusted
constexpr int kPedFlags = 0x585, kPedVehicle = 0x708, kDriver = 0x5A0, kPassengers = 0x5A8;

void* (*FindPlayerPed)(int) = nullptr;
void (*StartRadio)(void*, int8_t, int8_t, float, uint8_t) = nullptr;  // CAERadioTrackManager::StartRadio(id, bass, gain, skip)
void (*Frontend)(void*, int, float, float) = nullptr;                  // CAudioEngine::ReportFrontendAudioEvent
void* g_engine = nullptr;                                              // AudioEngine

uint8_t* Radio() { return (uint8_t*)game::Address(game::Unexported::RADIO); }
template <typename T> T& Requested(int off) { return Field<T>(Radio(), kRequested + off); }
template <typename T> T& Active(int off) { return Field<T>(Radio(), kActive + off); }

// The radio of this build names the track its stream's decoder is on, and that is about 20 s ahead of the sound
// (TrackPoint.h): the stream keeps up to 7 buffers queued, 3.3 s each at the radio's 22 kHz. Its play time counts all
// that was played since PrepareStream, through every track that followed without a break. The PC's files are the same
// tracks of the same lengths, its stream a few seconds ahead of its sound. Taken for the track that sounds and its
// point (24.11), the radio's head made a passenger's song start over at "the driver's point" once the head had moved
// on, its queue stand still and the radio fall silent, the driver's next song come a minute early and be put back
// (28.11, a players' log), and a phone at the wheel sent its passengers points that were not the track's. What sounds
// is found here: the tracks the decoder went through, each with the play time its sound begins at.
// CAEStreamThread (PlayTrack's this): the mutex its loop holds through every service +0x08, its channel +0x20.
constexpr int kThreadMutex = 0x08, kThreadChannel = 0x20;
constexpr int kChanRate = 0x28, kChanPlaying = 0x39, kChanQueued = 0x3B, kChanDecoder = 0x24048;
constexpr int kDecoderMs = 0x34;  // CAEMP3Decoder: ms given since it was made
void* g_thread = nullptr;         // from the first PlayTrack
void (*MutexObtain)(void*) = nullptr;
void (*MutexRelease)(void*) = nullptr;
int64_t (*ChannelPlayTime)(void*) = nullptr;  // CAEStreamingChannel::GetPlayTime, as the radio itself asks it
int32_t (*ChannelTrack)(void*) = nullptr;     // GetActiveTrackID: the decoder's
int32_t (*ChannelPlaying)(void*) = nullptr;   // GetPlayingTrackID: that one while the channel plays (PlayTrack's own check)
bool (*IsRemovedTrack)(int) = nullptr;        // a track this build has only a stub of: its stream never starts it
StreamTracks g_heard;                         // our stream's tracks since it was prepared

// the stream's numbers, read while its thread stands (a few ms of waiting at worst: asked when a comparison is due)
struct StreamNow {
    bool ok = false;
    int64_t raw = -1;     // its play time
    int32_t track = -1;   // the decoder's
    int32_t playing = -1;
    int64_t point = 0;    // the decoder's track's TrackPoint, begun at 0
};
StreamNow ReadStream() {
    StreamNow n;
    if (!g_thread) return n;
    void* mutex = Field<void*>(g_thread, kThreadMutex);
    MutexObtain(mutex);
    auto* chan = Field<uint8_t*>(g_thread, kThreadChannel);
    if (auto* decoder = chan ? Field<uint8_t*>(chan, kChanDecoder) : nullptr) {
        n.playing = ChannelPlaying(chan);
        n.track = ChannelTrack(chan);
        n.raw = ChannelPlayTime(chan);
        if (n.raw >= 0) {
            n.point = TrackPoint(n.raw, Field<uint32_t>(chan, kChanRate), Field<uint8_t>(chan, kChanPlaying), Field<uint8_t>(chan, kChanQueued),
                                 Field<int32_t>(decoder, kDecoderMs), 0);
            n.ok = true;
        }
    }
    MutexRelease(mutex);
    return n;
}
StreamTrack Named(int32_t track) {  // with what the radio knows of it while it heads its queue
    StreamTrack t;
    t.track = track;
    if (track == Active<int32_t>(kQueue)) t.type = Active<int8_t>(kTypes), t.index = Active<int8_t>(kIndices);
    return t;
}

// the track that sounds on our radio and the point in it; not ok while the radio starts one
struct Sound {
    bool ok = false;
    int32_t track = -1, pos = -1, length = 0;
    bool followed = false;
};
Sound Sounding() {
    Sound out;
    if (Field<int32_t>(Radio(), kMode) != MODE_PLAYING || Active<int32_t>(kPlayTime) < 0) return out;
    StreamNow n = ReadStream();
    if (!n.ok) return out;
    StreamTrack decoder = Named(n.track);
    if (n.track == Active<int32_t>(kQueue) && n.track == Active<int32_t>(kPlayingTrack)) decoder.length = Active<int32_t>(kTrackLength);
    int64_t pos = 0;
    const StreamTrack* t = g_heard.Sounding(decoder, n.raw, n.point + g_heard.CursorOf(n.track), NowMs(), pos);
    if (!t) return out;
    out.ok = true, out.track = t->track, out.pos = (int32_t)std::min<int64_t>(pos, INT32_MAX), out.length = t->length, out.followed = t->followed;
    return out;
}
void* VehicleOf(void* ped) { return (Field<uint8_t>(ped, kPedFlags) & 1) ? Field<void*>(ped, kPedVehicle) : nullptr; }

// what a driver's radio plays (the PC's RadioState)
struct State {
    uint16_t veh = 0;
    int8_t station = RADIO_OFF;
    int n = 0;  // tracks known (none for the radio off or the user's tracks)
    int32_t tracks[kQueueLength] = {};
    int8_t types[kQueueLength] = {}, indices[kQueueLength] = {};
    uint8_t flags = 0;
    int32_t pos = -1, length = 0;  // ms into the first track, its length
    int32_t prev = -1;             // the driver's track before this one
    uint64_t recvMs = 0;
    bool fresh = false;  // not compared with ours yet
    bool steady = false; // its point goes on from the message before it: a track's first points are not to be trusted
    bool own = false;    // our own radio's, made here (Repair): its point is of this game's clock
};

// ---------------------------------------------------------------- the driver
// our radio as the driver's message has it; false while it retunes
bool ReadLocal(State& s) {
    s.station = Requested<int8_t>(kStation);  // the station it goes to, set at once by StartRadio
    s.n = 0, s.pos = -1;
    if (s.station == RADIO_OFF || s.station == RADIO_USER) return true;
    if (Field<int32_t>(Radio(), kMode) != MODE_PLAYING || Active<int8_t>(kStation) != s.station) return false;
    s.pos = Active<int32_t>(kPlayTime);  // below 0 while it loads; what sounds and its point are read when it is sent
    if (s.pos < 0 || Active<int32_t>(kPlayingTrack) != Active<int32_t>(kQueue)) return false;
    for (; s.n < kQueueLength && Active<int32_t>(kQueue + s.n * 4) >= 0; ++s.n) {
        s.tracks[s.n] = Active<int32_t>(kQueue + s.n * 4);
        s.types[s.n] = Active<int8_t>(kTypes + s.n);
        s.indices[s.n] = Active<int8_t>(kIndices + s.n);
    }
    s.flags = Active<uint8_t>(kFlags);
    s.length = Active<int32_t>(kTrackLength);
    return s.n > 0;
}

State g_sent;
uint64_t g_sentMs = 0;
bool g_hadRiders = false;

void Driver(void* veh) {
    bool riders = false;
    for (int i = 0; i < 8; ++i)
        if (void* p = Field<void*>(veh, kPassengers + i * 8); p && players::CopyOf(p) >= 0) riders = true;
    uint16_t id = riders ? vehicles::NetIdOf(veh) : 0;
    if (!id) {
        g_hadRiders = false;
        return;
    }
    State s;
    s.veh = id;
    if (!ReadLocal(s) || s.station <= 0) return;  // 0: the police scanner of an emergency vehicle
    // The message is of what sounds: that track first, the ones the decoder went through after it, then the radio's
    // queue after the decoder's track. A track that followed another one goes out once it sounds for 3 s: a PC
    // passenger's own reading of a track is wrong in its first moments, and a right point against it started the
    // passenger's track over.
    if (s.n) {
        static uint64_t askedMs = 0;  // the stream is read while its thread stands: four times a second is enough
        if (NowMs() - askedMs < 250) return;
        askedMs = NowMs();
        Sound now = Sounding();
        if (!now.ok || (now.followed && now.pos < kFlowedMs)) return;
        State queue = s;
        const auto& heard = g_heard.List();
        s.n = 0;
        for (size_t i = 0; i < heard.size() && s.n < kQueueLength; ++i, ++s.n)
            s.tracks[s.n] = heard[i].track, s.types[s.n] = heard[i].type, s.indices[s.n] = heard[i].index;
        if (heard.back().track == queue.tracks[0])
            for (int i = 1; i < queue.n && s.n < kQueueLength; ++i, ++s.n)
                s.tracks[s.n] = queue.tracks[i], s.types[s.n] = queue.types[i], s.indices[s.n] = queue.indices[i];
        s.pos = now.pos;
        // its length is the radio's while the decoder is on it; a track begun near its end is past that at once
        s.length = now.length > 0 ? now.length : std::max(now.pos + 60000, 600000);
    }
    bool changed = !g_hadRiders || s.veh != g_sent.veh || s.station != g_sent.station || (s.n && s.tracks[0] != g_sent.tracks[0]);
    if (!changed && NowMs() - g_sentMs < kResendMs) return;
    if (changed) LOGI("Radio of our car %04X for its passengers: station %d, track %d", s.veh, s.station, s.n ? s.tracks[0] : -1);
    g_sent = s, g_sentMs = NowMs(), g_hadRiders = true;
    Writer w(proto::G_RADIO);
    w.U16(s.veh);
    w.I8(s.station);
    w.U8((uint8_t)s.n);
    for (int i = 0; i < s.n; ++i) w.I32(s.tracks[i]), w.I8(s.types[i]), w.I8(s.indices[i]);
    w.U8(s.flags);
    w.I32(s.pos);
    w.I32(s.length);
    net::Net().Send(proto::CH_RELIABLE, w);
}

// ---------------------------------------------------------------- the passenger
std::map<uint8_t, State> g_drivers;  // the latest radio of each player who drives with players in its car

// a retune of ours that has not started playing yet
bool g_pending = false, g_pendingSync = false;
uint64_t g_pendingMs = 0, g_playTrackMs = 0;
int32_t g_pendingTrack = -1;
State g_pendingState;      // the driver's radio it was started for
int32_t g_loadMs = 250;    // from PlayTrack to the first sound, as last measured
int32_t g_fixedTrack = -1;  // a driver's track ours was put right on, how many times
int g_fixes = 0;
bool g_unproven = false;    // a retune of ours not compared with the driver yet
bool g_toldUser = false, g_toldButtons = false;
std::atomic<bool> g_remoteDriver{false};  // we ride with another player at the wheel (the retune hook reads it)

int32_t DriverPos(const State& s) { return s.pos + (int32_t)(NowMs() - s.recvMs) + (s.own ? 0 : (int32_t)net::Net().Rtt()); }

uint32_t g_resyncTrack = UINT32_MAX;  // the driver's track ours was put on the driver's point in, once each
bool Removed(int32_t track) { return IsRemovedTrack && IsRemovedTrack(track); }
// The driver's track can be joined at its point: the stream starts any track at a point (CAEStreamThread::Service:
// CAEMP3Decoder::SetCursor), one this build has, with enough of it left for the start (the driver's next ones follow
// it then, in step).
bool CanJoin(const State& s, int32_t at) { return s.n && !Removed(s.tracks[0]) && at >= 0 && at < s.length - 2000; }

// the driver's station on our radio; with its radio given, its track from its point and its tracks after it (CanJoin),
// without it the game's own choice
void Tune(int8_t station, const State* s) {
    int8_t was = Active<int8_t>(kStation);
    // StartRadio as CheckForStationRetune calls it: the tracks go into the requested settings, Service starts them
    StartRadio(Radio(), station, Active<int8_t>(kBass), Active<float>(kBassGain), 0);
    if (Requested<int8_t>(kStation) != station) return;  // a mission's ambience track holds the radio
    if (station != was) {
        if (Frontend) Frontend(g_engine, station == RADIO_OFF ? CLICK_OFF : was == RADIO_OFF ? CLICK_ON : RETUNE_START, 0.0f, 1.0f);
        Field<uint8_t>(Radio(), 0x01) = 1;  // m_bDisplayStationName
    }
    g_pending = true, g_pendingMs = NowMs(), g_pendingSync = s != nullptr, g_pendingTrack = -1;
    if (!s) return;
    g_pendingState = *s;
    // the driver's tracks as far as it knows them and this build has them: the game goes on with its own after them
    int n = 1;
    while (n < s->n && !Removed(s->tracks[n])) ++n;
    for (int i = 0; i < kQueueLength; ++i) {
        bool known = i < n;
        Requested<int32_t>(kQueue + i * 4) = known ? s->tracks[i] : -1;
        Requested<int8_t>(kTypes + i) = known ? s->types[i] : 6;  // TYPE_NONE
        Requested<int8_t>(kIndices + i) = known ? s->indices[i] : -1;
    }
    Requested<uint8_t>(kFlags) = s->flags;
    Requested<int32_t>(kPlayTime) = 0;  // set again as the track starts (HookPlayTrack)
    g_pendingTrack = s->tracks[0];
    g_unproven = true;
}

// The radio's queue after the track its decoder is on is the driver's, as far as the driver's message goes past that
// track. After the tracks a retune queued the game chose its own, and at the driver's next track ours went on with
// another one (24.11).
// From the third on only. The second is with the stream already (PlayTrack's "next", its decoder made), and the radio
// moves its queue on when the stream names that very track (CheckForTrackConcatenation): with another number written
// there the queue never moved, nothing came after the track the stream went on to, and the radio fell silent till the
// next retune (28.11, a players' log: the PC's game puts a DJ's clip and an advert in as its queue moves on). The
// second becomes the stream's as our queue moves, from what stands third by then.
void FollowQueue(const State& s) {
    int32_t head = Active<int32_t>(kQueue);
    int k = 0;
    while (k < s.n && s.tracks[k] != head) ++k;
    for (int i = 2; k + i < s.n && i < kQueueLength; ++i) {
        if (Active<int32_t>(kQueue + i * 4) == s.tracks[k + i] || Removed(s.tracks[k + i])) continue;
        Active<int32_t>(kQueue + i * 4) = s.tracks[k + i];
        Active<int8_t>(kTypes + i) = s.types[k + i];
        Active<int8_t>(kIndices + i) = s.indices[k + i];
    }
}

// The tracks after the one that sounds, as the stream has them already (those its decoder went through and the one it
// was given next, the radio's second), against the driver's. Our decoder runs further ahead of the sound than a PC's
// and comes to the end of what the driver knew: the game chose its own next, and between the driver's songs our radio
// played a DJ's clip of its own till the driver's track could be joined (28.11). Once the driver's message names what
// comes after our sounding track and ours differs, the sounding track is started over at our own point with the
// driver's tracks after it: a break of half a second, and what follows is the driver's. Once per sounding track, with
// 2 s of it left at least.
uint32_t g_repairedTrack = UINT32_MAX;
bool Repair(const State& s, const Sound& now, int8_t want, int who) {
    const auto& heard = g_heard.List();
    if (heard.empty() || heard[0].track != now.track || heard[0].type == 6 || now.length <= 0 || now.pos > now.length - 2000 ||
        g_repairedTrack == (uint32_t)now.track)
        return false;
    int k = now.track == s.prev ? 0 : -1;  // where the driver's tracks go on after ours
    for (int i = 0; i < s.n; ++i)
        if (s.tracks[i] == now.track) k = i + 1;
    if (k < 0 || k >= s.n || Removed(s.tracks[k])) return false;
    int32_t ours[kQueueLength + 1];
    int n = 0;
    for (size_t i = 1; i < heard.size() && n < kQueueLength; ++i) ours[n++] = heard[i].track;
    if (heard.back().track == Active<int32_t>(kQueue) && Active<int32_t>(kQueue + 4) >= 0) ours[n++] = Active<int32_t>(kQueue + 4);
    bool differs = false;
    for (int i = 0; i < n && k + i < s.n && !differs; ++i) differs = ours[i] != s.tracks[k + i];
    if (!differs) return false;
    State own;
    own.veh = s.veh, own.station = s.station, own.flags = s.flags, own.own = true;
    own.tracks[0] = now.track, own.types[0] = heard[0].type, own.indices[0] = heard[0].index, own.n = 1;
    for (int i = k; i < s.n && own.n < kQueueLength; ++i, ++own.n)
        own.tracks[own.n] = s.tracks[i], own.types[own.n] = s.types[i], own.indices[own.n] = s.indices[i];
    own.pos = now.pos, own.length = now.length, own.recvMs = NowMs();
    g_repairedTrack = (uint32_t)now.track;
    LOGI("Radio: after track %d ours had %d, player %d's has %d: started over at %d ms with its tracks after it", now.track, ours[0], who,
         s.tracks[k], now.pos);
    Tune(want, &own);
    return true;
}

void Passenger(void* veh) {
    if (g_pending && (Field<int32_t>(Radio(), kMode) == MODE_PLAYING || NowMs() - g_pendingMs > kSettleMs)) {
        if (g_playTrackMs && Field<int32_t>(Radio(), kMode) == MODE_PLAYING) g_loadMs = std::clamp((int32_t)(NowMs() - g_playTrackMs), 0, 1500);
        g_pending = g_pendingSync = false, g_playTrackMs = 0;
    }
    void* driver = Field<void*>(veh, kDriver);
    int who = driver ? players::CopyOf(driver) : -1;
    g_remoteDriver = who >= 0;
    auto it = who >= 0 ? g_drivers.find((uint8_t)who) : g_drivers.end();
    if (it == g_drivers.end() || it->second.veh != vehicles::NetIdOf(veh) || NowMs() - it->second.recvMs > kStaleMs) {
        g_toldUser = false;
        return;
    }
    State& s = it->second;
    if (s.station != RADIO_USER) {
        g_toldUser = false;
    } else if (!g_toldUser) {  // the phone has no tracks of its own: the radio goes off
        g_toldUser = true;
        chat::Add(TR("Водитель слушает свою музыку. У вас своей музыки нет, поэтому радио выключено.",
                     "The driver is listening to their own music. You have none, so the radio is off."),
                  0xFFC8C8C8);
    }
    int8_t want = s.station == RADIO_USER ? RADIO_OFF : s.station;
    int8_t mine = Requested<int8_t>(kStation);
    if (g_pending && mine == want) return;
    if (want == RADIO_OFF || s.n == 0) {
        if (mine == want) return;
        LOGI("Radio: player %d's station %d", who, want);
        Tune(want, nullptr);
        return;
    }
    if (mine == want) {
        if (!s.fresh) return;  // compared once per message: the driver's point moves on with its game's clock
        s.fresh = false;
        Sound now = Sounding();
        if (!now.ok) return;  // our radio is starting a track (the game itself or a retune of ours): the next message's turn
        int32_t track = now.track, pos = now.pos, at = DriverPos(s);
        FollowQueue(s);
        // The driver's track sounds here: kept, put on the driver's point once if it is far off it
        if (track == s.tracks[0]) {
            if (!s.steady) return;
            if (std::abs(pos - at) > kResyncMs && CanJoin(s, at) && g_resyncTrack != (uint32_t)track) {
                g_resyncTrack = (uint32_t)track;  // once: a seek the stream does not keep is not tried again
                LOGI("Radio: track %d at %d ms, player %d's at %d ms: put on its point", track, pos, who, at);
                Tune(want, &s);
                return;
            }
            if (g_unproven) LOGI("Radio: track %d with player %d, %d ms apart", track, who, pos - at);
            g_unproven = false;
            Repair(s, now, want, who);
            return;
        }
        // A track next to the driver's: its last one (a PC's message begins with the track its stream reads, a few
        // seconds before that sounds: ours comes to it in a moment) or one of its next: each moves on by itself. A
        // retune on the move started the stream over while its last track's numbers were still there, and the radio
        // went through three tracks at once (24.11).
        bool ahead = false;
        for (int i = 1; i < s.n; ++i) ahead = ahead || track == s.tracks[i];
        bool behind = track == s.prev && at < kBehindMs;
        if (behind && Repair(s, now, want, who)) return;
        if (ahead || behind) return;
        // Another track than the driver's sounds here: our decoder, further ahead of the sound than a PC's, came to the
        // end of what the driver knew and the game chose its own. The driver's track is joined at its point, once that
        // point is steady: a PC's game names a track before it sounds, and the points it sends till then are not the
        // track's (28.11: 2987 ms, then 833 and 771 ms three and six seconds later).
        if (!s.steady || !CanJoin(s, at)) return;
        if (g_fixedTrack != s.tracks[0]) g_fixedTrack = s.tracks[0], g_fixes = 0;
        if (g_fixes >= kMaxFixes) {
            if (g_unproven) LOGW("Radio: track %d kept missing player %d's track %d at %d ms, left as it is", track, who, s.tracks[0], at);
            g_unproven = false;
            return;
        }
        ++g_fixes;
        LOGI("Radio: track %d at %d ms sounds, player %d's track %d at %d ms (%d ms long): joined at its point", track, pos, who,
             s.tracks[0], at, s.length);
        Tune(want, &s);
        return;
    }
    // another station: the driver's track from its point at once (a retune's points are right from its first one), else
    // the station with the game's own tracks till a track of the driver's can be joined
    g_fixedTrack = -1;
    s.fresh = false;
    bool join = CanJoin(s, DriverPos(s));
    LOGI("Radio: player %d's station %d, track %d%s", who, want, s.tracks[0], join ? "" : " (near its end: the game's own tracks till the next)");
    Tune(want, join ? &s : nullptr);
}

void Handle(uint8_t from, Reader& r) {
    State s;
    s.veh = r.U16();
    s.station = r.I8();
    s.n = r.U8();
    if (s.n > kQueueLength) return;
    for (int i = 0; i < s.n; ++i) s.tracks[i] = r.I32(), s.types[i] = r.I8(), s.indices[i] = r.I8();
    s.flags = r.U8();
    s.pos = r.I32();
    s.length = r.I32();
    if (!r.Ok() || from == net::Net().MyId() || s.station <= 0 || s.station > RADIO_OFF) return;  // 0: the police scanner
    if (s.n && (s.pos < 0 || s.tracks[0] < 0 || s.length <= 0)) return;
    s.recvMs = NowMs();
    s.fresh = true;
    if (auto it = g_drivers.find(from); it != g_drivers.end()) {
        const State& was = it->second;
        bool same = was.n && s.n && was.tracks[0] == s.tracks[0] && was.station == s.station;
        s.prev = was.n && s.n && !same ? was.tracks[0] : was.prev;
        int64_t gone = (int64_t)(s.recvMs - was.recvMs);
        s.steady = same && gone < (int64_t)kStaleMs && std::abs((int64_t)s.pos - was.pos - gone) < kSteadyMs;
    }
    g_drivers[from] = s;
}

// The game remembers the station of the car its player gets out of (StopRadio: the station 0x74, the time 0x58 and the
// game's clock 0x16, 0x17, read by StartRadio of the next car within a minute, as the PC's) and tunes the next car to it:
// after a ride with another player the driver's station came on in our own car. Once out of the car of the ride the game
// keeps what it remembered before the ride.
constexpr int kSavedStation = 0x74, kSavedMs = 0x58, kSavedDays = 0x16, kSavedHours = 0x17;
struct Remembered {
    int32_t station = 0;
    uint32_t ms = 0;
    uint8_t days = 0, hours = 0;
};
Remembered Remember() {
    return {Field<int32_t>(Radio(), kSavedStation), Field<uint32_t>(Radio(), kSavedMs), Field<uint8_t>(Radio(), kSavedDays),
            Field<uint8_t>(Radio(), kSavedHours)};
}
void* g_rideCar = nullptr;  // the car we ride in with another player at the wheel (compared only, never read)
Remembered g_beforeRide;
uint64_t g_rideLeftMs = 0;  // we got out: the game's own save of the station comes with its audio a frame later

void TrackRide(void* me, void* in, bool remoteDriver) {
    if (!g_rideCar) {
        if (remoteDriver && in) g_rideCar = in, g_beforeRide = Remember(), g_rideLeftMs = 0, g_fixedTrack = -1;
        return;
    }
    if (in == g_rideCar) {
        g_rideLeftMs = 0;
        if (Field<void*>(in, kDriver) == me) g_rideCar = nullptr;  // we took the wheel: the station is ours now
        return;
    }
    if (!g_rideLeftMs) g_rideLeftMs = NowMs();
    // StopRadio writes the time it saved at: once it has, or a while on if it saved nothing
    if (Field<uint32_t>(Radio(), kSavedMs) == g_beforeRide.ms && NowMs() - g_rideLeftMs < 1000) return;
    if (Field<int32_t>(Radio(), kSavedStation) != g_beforeRide.station)
        LOGI("Radio: out of the other player's car, the game remembers station %d again (not %d)", g_beforeRide.station,
             Field<int32_t>(Radio(), kSavedStation));
    Field<int32_t>(Radio(), kSavedStation) = g_beforeRide.station;
    Field<uint32_t>(Radio(), kSavedMs) = g_beforeRide.ms;
    Field<uint8_t>(Radio(), kSavedDays) = g_beforeRide.days;
    Field<uint8_t>(Radio(), kSavedHours) = g_beforeRide.hours;
    g_rideCar = nullptr;
}

// ---------------------------------------------------------------- hooks
// CAERadioTrackManager::CheckForStationRetune (from Service): the radio's buttons and RetuneRadio's requests. A passenger
// of another player keeps the driver's station.
void (*o_retune)(void*) = nullptr;
void HookRetune(void* radio) {
    if (!g_remoteDriver) return o_retune(radio);
    if ((Field<int32_t>(radio, kListedUp) || Field<int32_t>(radio, kListedDown)) && !g_toldButtons) {
        g_toldButtons = true;
        chat::Add(TR("Радио переключает только водитель.", "Only the driver can change the station."), 0xFFC8C8C8);
    }
    Field<int32_t>(radio, kListedUp) = Field<int32_t>(radio, kListedDown) = 0;
    Field<int32_t>(radio, kScriptRequest) = Field<int32_t>(radio, kMenuRequest) = -1;
    Field<uint8_t>(radio, 0x06) = 0;  // m_bRetuneJustStarted
}

// CAEStreamThread::PlayTrack(track, next, startOffsetMs, flags, user, nextUser): our retune starts the driver's track where
// the driver is by now, ahead by the time the stream takes to start it
void (*o_playTrack)(void*, uint32_t, int32_t, uint32_t, int8_t, bool, bool) = nullptr;
void HookPlayTrack(void* thread, uint32_t track, int32_t next, uint32_t offset, int8_t flags, bool user, bool nextUser) {
    uint32_t asked = offset;
    if (g_pending && g_pendingSync && g_pendingTrack >= 0 && (int32_t)track == g_pendingTrack) {
        const State& s = g_pendingState;
        offset = (uint32_t)std::clamp(DriverPos(s) + g_loadMs, 0, std::max(s.length - 1000, 0));
        g_playTrackMs = NowMs();
    }
    // What the stream does with it (CAEStreamThread::Service): on this track already (the radio moving its queue on,
    // CheckForTrackConcatenation) it only takes the next one and the sound goes on unbroken; else it is prepared anew
    // at the point given. A track this build has a stub of is not started at all (PlayTrack returns).
    g_thread = thread;
    StreamNow n = ReadStream();
    bool goesOn = n.ok && n.playing == (int32_t)track && n.track == (int32_t)track;
    if (!Removed((int32_t)track)) {
        const auto& heard = g_heard.List();
        if (!goesOn) g_heard.Started(Named((int32_t)track), offset);
        else if (heard.empty() || heard.back().track != (int32_t)track) g_heard.Followed(Named((int32_t)track), n.raw, n.point);
    }
    if (g_remoteDriver)
        LOGD("Radio: PlayTrack %u from %u ms (the game's %u), next %d, flags %d%s", track, offset, asked, next, flags,
             goesOn ? ", following the one before" : "");
    o_playTrack(thread, track, next, offset, flags, user, nextUser);
}

}  // namespace

void Install() {
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    StartRadio = game::Fn<decltype(StartRadio)>("_ZN20CAERadioTrackManager10StartRadioEaafh");
    Frontend = game::Fn<decltype(Frontend)>("_ZN12CAudioEngine24ReportFrontendAudioEventEiff");
    MutexObtain = game::Fn<decltype(MutexObtain)>("_Z14OS_MutexObtainPv");
    MutexRelease = game::Fn<decltype(MutexRelease)>("_Z15OS_MutexReleasePv");
    ChannelPlayTime = game::Fn<decltype(ChannelPlayTime)>("_ZN19CAEStreamingChannel11GetPlayTimeEv");
    ChannelTrack = game::Fn<decltype(ChannelTrack)>("_ZN19CAEStreamingChannel16GetActiveTrackIDEv");
    ChannelPlaying = game::Fn<decltype(ChannelPlaying)>("_ZN19CAEStreamingChannel17GetPlayingTrackIDEv");
    IsRemovedTrack = game::Fn<decltype(IsRemovedTrack)>("_Z14IsRemovedTracki");
    g_engine = (void*)game::Addr("AudioEngine");
    if (!FindPlayerPed || !StartRadio || !g_engine || !Radio() || !MutexObtain || !MutexRelease || !ChannelPlayTime || !ChannelTrack ||
        !ChannelPlaying) {
        LOGW("Radio: the radio is not known in this build, each game plays its own");
        StartRadio = nullptr;
        return;
    }
    if (!game::Hook("_ZN20CAERadioTrackManager21CheckForStationRetuneEv", (void*)HookRetune, (void**)&o_retune))
        LOGW("Radio: a passenger's own retunes are not held");
    if (!game::Hook("_ZN15CAEStreamThread9PlayTrackEjijcbb", (void*)HookPlayTrack, (void**)&o_playTrack))
        LOGW("Radio: the driver's point in its track is not taken (the station and the track are)");
    net::Net().SetHandler(proto::G_RADIO, Handle);
}

void Update() {
    if (!StartRadio || !net::Net().Online() || !FindPlayerPed) return;
    void* me = FindPlayerPed(-1);
    void* veh = me ? VehicleOf(me) : nullptr;
    void* driver = veh ? Field<void*>(veh, kDriver) : nullptr;
    if (me) TrackRide(me, veh, driver && driver != me && players::CopyOf(driver) >= 0);
    if (!veh) {
        g_remoteDriver = false, g_hadRiders = false;
        return;
    }
    if (Field<void*>(veh, kDriver) == me) {
        g_remoteDriver = false;
        Driver(veh);
    } else {
        Passenger(veh);
    }
}

void OnPeerLeave(uint8_t id) { g_drivers.erase(id); }

void Clear() {
    g_drivers.clear();
    g_sent = {}, g_hadRiders = false;
    g_pending = g_pendingSync = g_unproven = false;
    g_playTrackMs = 0, g_fixedTrack = -1, g_resyncTrack = g_repairedTrack = UINT32_MAX;
    g_heard.Clear();
    g_toldUser = g_toldButtons = false;
    g_remoteDriver = false;
    g_rideCar = nullptr;
}

}  // namespace coop::radio
