#pragma once
// What people carry (G_PROP, the PC's Props.cpp, the same message): an object a person holds (CTaskSimpleHoldEntity: a
// cigarette or a bottle of the window U's animations, the gym's weights, a phone, a fast food tray) or one tied to it (a
// parachute's canopy). Each game tells those of its player and of its people the others have copies of, the others
// hang the same object on their copy of that person, without collision, with its own animation (the canopy's opening,
// steering, landing: its IFP block's and its name's keys, its time, a count of its starts); let go, it stays where its
// owner's is until that one is gone. Lying in the street go a police roadblock's barriers near another player and a
// basketball in flight near ours (as the PC's); whatever lies so in another game shows here where it lies there. At the
// range of a PC's we joined its targets' copies are solid and our hits go to it (OP_HIT), which breaks them as its
// player's shots. Not here: OP_HIT on our own range (the PC's Jobs.cpp lanes), and a side job's things of our own (the
// phone runs no side job for two whose things lie about).
// Game thread.
#include <cstdint>

namespace coop::props {

void Install();
void Update();  // once a frame: ours looked at every 100 ms, the copies placed
void OnPeerResync(uint8_t id);  // its game started over: everything again, its props of before gone
void OnPeerLeave(uint8_t id);
void Clear();
// the copy of what that player holds in its hand (the cue of a pool table's owner), null for none
void* HeldCopy(uint8_t player);
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
// an object another module tells the others about already (the host's crate in our hands, our mission's objects)
extern bool (*sharedElsewhere)(void* object);
// we joined that player's shooting range (side-jobs): the copies of its targets take our shots (OP_HIT to it)
extern bool (*rangeJoined)(uint8_t owner);

}  // namespace coop::props
