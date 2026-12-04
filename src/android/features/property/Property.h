#pragma once
// Bought property in the shared world (the PC's Property.cpp, G_PROPERTY): a player buys a for-sale pickup, the game's
// buying threads (BUY_PRO, BUY1-3) launch BUYPRO1 with the property's index, and a partner's game reports its purchases
// (a phone host's own stay its own: its PC partner keeps its own world next to it).
// The host's world is the shared one: a host applies the partners' purchases, an ordinary house (3..31) quietly as
// BUYPRO1 does it without its camera, a story purchase (0 Wang Cars, 1 Zero's RC shop, 2 Verdant Meadows) with BUYPRO1
// itself once the host is free (it starts mission chains). A phone partner plays its own world under the host's values:
// what the others bought is not put into it (its for-sale pickups, blips and garages would stay in its own saves). A
// story purchase of the host hides our own for-sale blip of it for the session, and a purchase of ours stays ours after
// the session (keepOwn).
// Game thread.
#include <cstdint>

namespace coop::property {

// app: a pickup of ours kept as if taken for a while (features/pickups)
extern void (*keepTaken)(int handle, uint32_t ms);

// app: hostworld::KeepOwn (a value our own world keeps after the session)
extern void (*keepOwn)(uint16_t offset, int32_t value);

void Install();
void Update();  // once a frame: our purchases out, the others' applied on a host
void Clear();   // the session ended
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched

}  // namespace coop::property
