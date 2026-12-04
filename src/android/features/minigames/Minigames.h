#pragma once
// The story's music minigames played by two (the PC's features/story/minigames, G_BEAT and G_BEAT_SCORE):
//  * the dance ("Life's a Beach": the PC's MUSIC1, our STRAP1) both ways. The host's game tells where its DANCE runs (its
//    spot, heading, beat track, its five cameras); a partner's game runs its own DANCE (streamed script 35 in both builds)
//    beside it, with its own prompts (here the touch screen's), and its running score goes into the host's ($26720 here,
//    the PC's $21184). The host holds the dance's end up to 3 s for the partners' last points.
//  * the lowrider contest ("Cesar Vialpando", SWEET6) both ways. As the host: a partner bounces a car of its own beside
//    ours, on our beat track's play time (10 times a second), its points go into our score ($4104, the PC's $4072) and
//    LOWGAME's end is held for it. As a partner: our own lowrider (or a Savanna with hydraulics) beside the host's car, a
//    girl on its door, our BDISPLY's arrows on the host's clock (CAEStreamThread::GetTrackPlayTime held to it), judged
//    here by LOWGAME's rules from the right stick (the touch screen moves it as in the phone's own contest), each beat's
//    points to the host; SWEET6's cameras at the meet.
// Game thread.
#include <cstdint>
#include <functional>

namespace coop::minigames {

void Install();
void Update();  // once a frame
void Clear();   // the session ended
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
void OnPeerLeave(uint8_t id);
void AfterCommand(void* script, uint16_t op, const uint8_t* ip);  // a command a script ran (host-rules' watch)
bool HostRuns();  // as the host, our dance or lowrider meet goes to the partners (the PC's HostMinigame)
bool OwnDance();                   // our own dance runs beside the host's: the host's counters are not ours meanwhile
bool PartnerJudges(void* script);  // LOWGAME of our contest with a partner in it: its lines are for us alone
extern std::function<bool()> hostOnMission;  // the host's story mission runs (the app)
extern std::function<bool()> replicating;    // our story mission goes to the partners (story-sender)

}  // namespace coop::minigames
