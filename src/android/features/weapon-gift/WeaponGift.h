#pragma once
// Weapons as gifts (the PC's features/weapon-gift, G_WEAPON_GIFT): a gun with some or all of its rounds goes to another
// player, as money does. It leaves the giver at once and is given in the other game, which says it came. A slot holds
// one weapon: a gift for a slot that holds another one there comes back, so that player's own gun is not thrown away.
// So does one that never came (the other player left first). Given from the SA:COOP menu's players list. Game thread.
#include <cstdint>
#include <string>
#include <vector>

namespace coop::weapongift {

void Install();
void Update();  // once a frame: the gifts that came wait for their weapon's model
void Clear();   // the session ended
void OnPeerLeave(uint8_t id);

struct Owned {
    int type, ammo;
    bool whole;  // goes with all of it (a melee weapon, one round)
};
std::vector<Owned> Ours();  // what our player could give now
const char* Name(int type);
bool Give(uint8_t to, int type, int ammo, std::string& error);  // false: error says why

}  // namespace coop::weapongift
