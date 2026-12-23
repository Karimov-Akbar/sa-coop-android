#include "features/weapon-gift/WeaponGift.h"

#include <algorithm>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/chat/Chat.h"

namespace coop::weapongift {

namespace {

using game::Cmd;
using game::Field;

enum : uint8_t { OP_GIVE = 1, OP_GOT = 2, OP_BACK = 3 };
constexpr int kMaxAmmo = 99999;  // CWeapon's own limit
constexpr uint32_t kSystem = 0xFFC8C8C8;
// CPed of the mobile build: weapons at 0x730 by 0x20 (type, state, clip, total), 13 slots
constexpr int kWeapons = 0x730, kWeaponSize = 0x20, kClip = 0x08, kTotal = 0x0C, kSlots = 13;

struct Gift {
    uint8_t peer;
    int type, ammo;
    bool back;  // ours coming back, not a gift
};
std::vector<Gift> g_unsure;    // ours not come there yet
std::vector<Gift> g_incoming;  // come, waiting for the weapon's model

void* (*FindPlayerPed)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;

// eWeaponType has no 19-21 (rockets, the bomb), and the detonator goes with the satchels already thrown
bool Giftable(int type) { return type >= 1 && type <= 46 && (type < 19 || type > 21) && type != 40; }
// a melee weapon (1-15, weapon.dat's FIRE_MELEE ones) or one round goes whole
bool Whole(int type, int ammo) { return type <= 15 || ammo <= 1; }
int SlotOf(int type) {
    int slot = -1;
    Cmd(0x0782).I(type).Out(&slot).Run();  // GET_WEAPONTYPE_SLOT
    return slot >= 0 && slot < kSlots ? slot : -1;
}
int& Total(void* me, int slot) { return Field<int32_t>(me, kWeapons + slot * kWeaponSize + kTotal); }
int& Clip(void* me, int slot) { return Field<int32_t>(me, kWeapons + slot * kWeaponSize + kClip); }
int TypeIn(void* me, int slot) { return Field<int32_t>(me, kWeapons + slot * kWeaponSize); }

void Send(uint8_t op, uint8_t to, int type, int ammo) {
    Writer w(proto::G_WEAPON_GIFT);
    w.U8(op);
    w.U8(to);
    w.U8(type <= 0xFF ? (uint8_t)type : 0);
    w.I32(ammo);
    w.U16((uint16_t)type);  // the whole number at the end (the PC's 0.3.6, #180: a mod's weapon past the parachute)
    net::Net().Send(proto::CH_RELIABLE, w);
}

std::string WithAmmo(int type, int ammo, bool whole) {
    return whole ? std::string(Name(type)) : Format(TR("%s (патроны: %d)", "%s (ammo: %d)"), Name(type), ammo);
}

// false: its model is not in memory yet (GIVE_WEAPON_TO_CHAR shows nothing without it), tried again next frame
bool Take(const Gift& g) {
    void* me = FindPlayerPed(-1);
    int model = -1;
    Cmd(0x0781).I(g.type).Out(&model).Run();  // GET_WEAPONTYPE_MODEL
    if (model > 0 && !game::ModelReady(model)) return false;
    std::string from = net::Net().PeerName(g.peer);
    int slot = SlotOf(g.type), had = slot >= 0 ? TypeIn(me, slot) : -1;
    if (!g.back && (slot < 0 || (had != 0 && had != g.type))) {
        Send(OP_BACK, g.peer, g.type, g.ammo);
        if (slot >= 0)
            chat::Add(Format(TR("%s хочет передать вам оружие (%s), но это место занято (%s). Оружие вернулось к игроку.",
                                "%s wants to give you a weapon (%s), but its slot is taken (%s). The weapon went back."),
                             from.c_str(), Name(g.type), Name(had)),
                      kSystem);
        LOGI("Weapon %d x%d from player %d: slot %d holds weapon %d, sent back", g.type, g.ammo, g.peer, slot, had);
        return true;
    }
    Cmd(0x01B2).I(GetPedRef(me)).I(g.type).I(std::clamp(g.ammo, 1, kMaxAmmo)).Run();  // GIVE_WEAPON_TO_CHAR: rounds added
    if (model > 0) game::ModelNotNeeded(model);  // the weapon holds it now
    if (g.back) {
        chat::Add(Format(TR("К вам вернулось оружие: %s.", "Your weapon came back to you: %s."), Name(g.type)), kSystem);
        LOGI("Weapon %d x%d given to player %d came back", g.type, g.ammo, g.peer);
    } else {
        Send(OP_GOT, g.peer, g.type, g.ammo);
        chat::Add(Format(TR("%s передаёт вам: %s.",
                            "%s gives you: %s."), from.c_str(), WithAmmo(g.type, g.ammo, Whole(g.type, g.ammo)).c_str()),
                  kSystem);
        LOGI("Weapon %d x%d from player %d", g.type, g.ammo, g.peer);
    }
    return true;
}

void Handle(uint8_t from, Reader& r) {
    uint8_t op = r.U8(), to = r.U8();
    int type = r.U8();
    int32_t ammo = r.I32();
    if (r.Ok() && r.Remaining() >= 2) type = r.U16();  // a PC of 0.3.6 and later: the whole number (#180)
    auto& s = net::Net();
    if (!r.Ok() || from == s.MyId() || to != s.MyId() || type <= 0 || ammo <= 0 || ammo > kMaxAmmo) return;
    // A mod's weapon past the parachute (a PC with a limit adjuster's table, #143): the phone's game has none of them. It
    // goes back, not lost on the way (the PC's #180).
    if (op == OP_GIVE && type > 46) {
        Send(OP_BACK, from, type, ammo);
        chat::Add(Format(TR("%s хочет передать вам оружие из мода (номер %d), но в вашей игре его нет. Оружие вернулось к игроку.",
                            "%s wants to give you a modded weapon (number %d), but your game does not have it. The weapon went back."),
                         s.PeerName(from).c_str(), type),
                  kSystem);
        LOGI("Weapon %d x%d from player %d: no such weapon here, sent back", type, ammo, from);
        return;
    }
    if (!Giftable(type)) return;
    if (op == OP_GIVE) {
        g_incoming.push_back({from, type, ammo, false});
        return;
    }
    auto it = std::find_if(g_unsure.begin(), g_unsure.end(), [&](const Gift& g) { return g.peer == from && g.type == type && g.ammo == ammo; });
    if (it == g_unsure.end() || (op != OP_GOT && op != OP_BACK)) return;
    g_unsure.erase(it);
    if (op == OP_BACK) g_incoming.push_back({from, type, ammo, true});
}

}  // namespace

void Install() {
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    net::Net().SetHandler(proto::G_WEAPON_GIFT, Handle);
}

void Update() {
    if (g_incoming.empty() || !net::Net().Online() || !FindPlayerPed || !FindPlayerPed(-1)) return;
    std::vector<Gift> later;
    for (const Gift& g : g_incoming)
        if (!Take(g)) later.push_back(g);
    g_incoming.swap(later);
}

void Clear() {
    g_unsure.clear();
    g_incoming.clear();
}

void OnPeerLeave(uint8_t id) {
    for (auto it = g_unsure.begin(); it != g_unsure.end();) {
        if (it->peer != id) {
            ++it;
            continue;
        }
        g_incoming.push_back({id, it->type, it->ammo, true});
        LOGI("Weapon %d x%d to player %d never came: given back", it->type, it->ammo, id);
        it = g_unsure.erase(it);
    }
}

std::vector<Owned> Ours() {
    std::vector<Owned> out;
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    for (int i = 0; me && i < kSlots; ++i) {
        int type = TypeIn(me, i), ammo = Total(me, i);
        bool whole = Giftable(type) && Whole(type, ammo);
        if (Giftable(type) && (whole || ammo > 0)) out.push_back({type, ammo, whole});
    }
    return out;
}

const char* Name(int type) {
    switch (type) {
        case 1: return TR("Кастет", "Brass knuckles");
        case 2: return TR("Клюшка для гольфа", "Golf club");
        case 3: return TR("Дубинка", "Nightstick");
        case 4: return TR("Нож", "Knife");
        case 5: return TR("Бита", "Baseball bat");
        case 6: return TR("Лопата", "Shovel");
        case 7: return TR("Кий", "Pool cue");
        case 8: return TR("Катана", "Katana");
        case 9: return TR("Бензопила", "Chainsaw");
        case 10: return TR("Фиолетовый дилдо", "Purple dildo");
        case 11: return TR("Дилдо", "Dildo");
        case 12: return TR("Вибратор", "Vibrator");
        case 13: return TR("Серебряный вибратор", "Silver vibrator");
        case 14: return TR("Цветы", "Flowers");
        case 15: return TR("Трость", "Cane");
        case 16: return TR("Гранаты", "Grenades");
        case 17: return TR("Слезоточивый газ", "Tear gas");
        case 18: return TR("Коктейли Молотова", "Molotov cocktails");
        case 22: return TR("Пистолет", "Pistol");
        case 23: return TR("Пистолет с глушителем", "Silenced pistol");
        case 24: return TR("Desert Eagle", "Desert Eagle");
        case 25: return TR("Дробовик", "Shotgun");
        case 26: return TR("Обрез", "Sawn-off shotgun");
        case 27: return TR("Боевой дробовик", "Combat shotgun");
        case 28: return TR("Узи", "Micro SMG");
        case 29: return TR("MP5", "MP5");
        case 30: return TR("АК-47", "AK-47");
        case 31: return TR("M4", "M4");
        case 32: return TR("Tec-9", "Tec-9");
        case 33: return TR("Охотничья винтовка", "Country rifle");
        case 34: return TR("Снайперская винтовка", "Sniper rifle");
        case 35: return TR("Гранатомёт", "Rocket launcher");
        case 36: return TR("Самонаводящийся гранатомёт", "Heat-seeking rocket launcher");
        case 37: return TR("Огнемёт", "Flamethrower");
        case 38: return TR("Миниган", "Minigun");
        case 39: return TR("Взрывчатка", "Satchel charges");
        case 41: return TR("Баллончик с краской", "Spray can");
        case 42: return TR("Огнетушитель", "Fire extinguisher");
        case 43: return TR("Фотоаппарат", "Camera");
        case 44: return TR("Очки ночного видения", "Night-vision goggles");
        case 45: return TR("Тепловизор", "Thermal goggles");
        case 46: return TR("Парашют", "Parachute");
        default: return TR("Оружие", "Weapon");
    }
}

bool Give(uint8_t to, int type, int ammo, std::string& error) {
    auto& s = net::Net();
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    int slot = me && Giftable(type) ? SlotOf(type) : -1;
    if (!s.Online() || !s.Peers().count(to)) {
        error = TR("Этот игрок уже вышел из игры.", "This player has already left.");
    } else if (!me) {
        error = TR("Оружие можно передавать только во время игры.", "You can only give weapons while you are in the game.");
    } else if (slot < 0 || TypeIn(me, slot) != type) {
        error = TR("У вас уже нет этого оружия.", "You no longer have this weapon.");
    } else {
        int total = Total(me, slot);
        bool whole = Whole(type, total);
        if (whole) ammo = std::max(total, 1);
        if (ammo <= 0) {
            error = TR("Введите число патронов.", "Enter the amount of ammo.");
        } else if (!whole && ammo > total) {
            error = Format(TR("У вас нет столько патронов. Всего их %d.", "You do not have that much ammo. You have %d."), total);
        } else {
            if (whole || ammo >= total) {
                Cmd(0x0555).I(GetPedRef(me)).I(type).Run();  // REMOVE_WEAPON_FROM_CHAR
            } else {
                Total(me, slot) -= ammo;
                Clip(me, slot) = std::min(Clip(me, slot), Total(me, slot));
            }
            g_unsure.push_back({to, type, ammo, false});
            Send(OP_GIVE, to, type, ammo);
            chat::Add(Format(TR("Вы передали оружие (%s) игроку %s.",
                                "You gave a weapon (%s) to %s."), WithAmmo(type, ammo, whole).c_str(), s.PeerName(to).c_str()),
                      kSystem);
            LOGI("Weapon %d x%d to player %d", type, ammo, to);
            return true;
        }
    }
    return false;
}

}  // namespace coop::weapongift
