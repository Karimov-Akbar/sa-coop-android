#include "features/waypoint/Waypoint.h"

#include <cmath>
#include <map>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "shared/game/Game.h"
#include "shared/game/Radar.h"
#include "shared/net/Session.h"

namespace coop::waypoint {

namespace {

struct V2 {
    float x, y;
};
constexpr uint16_t kWaypointSprite = 41;  // RADAR_SPRITE_WAYPOINT

std::map<uint8_t, V2> g_remote;  // the other players' waypoints
std::map<uint8_t, uint64_t> g_setMs;  // when each was set
bool g_sentOn = false;
V2 g_sent{};
uint64_t g_pollMs = 0;

// Ours: the phone's map puts it with PlaceRedMarker (CRadar::SetCoordBlip of BLIP_COORD, then SetBlipSprite 41) and keeps
// its blip's handle in gMobileMenu + 0x68 (game::radar::MapTarget), as the PC's menu keeps m_nTargetBlipIndex: no blip of
// a script with the same sprite is taken for it
bool LocalWaypoint(V2& out) {
    const uint8_t* t = game::radar::Of(game::radar::MapTarget());
    if (!t) return false;
    out = {game::Field<float>(t, game::radar::POS), game::Field<float>(t, game::radar::POS + 4)};
    return true;
}

void (*o_drawBlips)(float) = nullptr;
void (*ToRadar)(V2&, const V2&) = nullptr;   // CRadar::TransformRealWorldPointToRadarSpace
float (*Limit)(V2&) = nullptr;                // CRadar::LimitRadarPoint: onto the radar's edge
void (*ToScreen)(V2&, const V2&) = nullptr;  // CRadar::TransformRadarPointToScreenSpace
void (*DrawSprite)(uint16_t, float, float, uint8_t) = nullptr;  // CRadar::DrawRadarSprite
void** g_sprites = nullptr;  // CRadar::RadarBlipSprites: a CSprite2d of 8 bytes each, its RwTexture* alone

// The waypoint's sprite is a red cross on a black disc, and a colour the game draws it in only darkens the red: a copy in a
// player's colour, its red turned into that colour, the black kept (the PC's TintedWaypoint). The game's texture is not
// read here (its pixels are on the GPU): the same cross is painted, measured on hud.txd's radar_waypoint (64 px): a disc of
// radius 30.2, the cross's bars 16 wide out to radius 27.8, a ring of radius 17.3 round its middle and a hole of radius 8 in
// it, 4 x 4 samples a pixel for its edges. An RwImage into an 8888 raster as the mod's font; made once for each colour
// (8 at most: the colours were changed over and over), null when it could not be made: red then.
std::map<uint32_t, void*> g_tinted;  // RwTexture* by ARGB
void* TintedWaypoint(uint32_t argb) {
    argb |= 0xFF000000u;
    if (auto it = g_tinted.find(argb); it != g_tinted.end()) return it->second;
    static auto textureDestroy = game::Fn<int (*)(void*)>("_Z16RwTextureDestroyP9RwTexture");
    if (g_tinted.size() >= 8) {
        for (auto& [k, t] : g_tinted)
            if (t && textureDestroy) textureDestroy(t);  // its raster with it
        g_tinted.clear();
    }
    void*& made = g_tinted[argb];  // stays null for a colour whose copy failed
    static auto imageCreate = game::Fn<void* (*)(int, int, int)>("_Z13RwImageCreateiii");
    static auto imageAlloc = game::Fn<void* (*)(void*)>("_Z21RwImageAllocatePixelsP7RwImage");
    static auto imageDestroy = game::Fn<int (*)(void*)>("_Z14RwImageDestroyP7RwImage");
    static auto rasterCreate = game::Fn<void* (*)(int, int, int, int)>("_Z14RwRasterCreateiiii");
    static auto rasterFromImage = game::Fn<void* (*)(void*, void*)>("_Z20RwRasterSetFromImageP8RwRasterP7RwImage");
    static auto rasterDestroy = game::Fn<int (*)(void*)>("_Z15RwRasterDestroyP8RwRaster");
    static auto textureCreate = game::Fn<void* (*)(void*)>("_Z15RwTextureCreateP8RwRaster");
    if (!imageCreate || !imageAlloc || !imageDestroy || !rasterCreate || !rasterFromImage || !rasterDestroy || !textureCreate)
        return nullptr;
    constexpr int kSize = 64;
    void* image = imageCreate(kSize, kSize, 32);
    if (!image || !imageAlloc(image)) {
        if (image) imageDestroy(image);
        return nullptr;
    }
    int stride = game::Field<int32_t>(image, 0x10);  // RwImage: flags, width, height, depth, stride, then the pixels
    auto* px = game::Field<uint8_t*>(image, 0x18);
    uint8_t r = (uint8_t)(argb >> 16), g = (uint8_t)(argb >> 8), b = (uint8_t)argb;
    for (int y = 0; y < kSize; ++y)
        for (int x = 0; x < kSize; ++x) {
            int disc = 0, red = 0;
            for (int s = 0; s < 16; ++s) {
                float dx = x + (s % 4 + 0.5f) / 4.0f - 32.0f, dy = y + (s / 4 + 0.5f) / 4.0f - 32.0f;
                float d = std::sqrt(dx * dx + dy * dy);
                if (d > 30.2f) continue;
                ++disc;
                red += d >= 8.0f && (d <= 17.3f || ((std::fabs(dx) <= 8.0f || std::fabs(dy) <= 8.0f) && d <= 27.8f));
            }
            uint8_t* o = px + (size_t)y * stride + x * 4;  // RwRGBA
            o[0] = disc ? (uint8_t)(r * red / disc) : 0;
            o[1] = disc ? (uint8_t)(g * red / disc) : 0;
            o[2] = disc ? (uint8_t)(b * red / disc) : 0;
            o[3] = (uint8_t)(disc * 255 / 16);
        }
    void* raster = rasterCreate(kSize, kSize, 32, 0x04 | 0x0500);  // rwRASTERTYPETEXTURE | rwRASTERFORMAT8888
    bool set = raster && rasterFromImage(raster, image);
    imageDestroy(image);
    made = set ? textureCreate(raster) : nullptr;
    if (!made) {
        if (raster) rasterDestroy(raster);
        LOGW("Waypoint: no copy of its sprite in a colour, the players' ones stay red");
        return nullptr;
    }
    game::Field<uint32_t>(made, 0x60) = 0x3302;  // RwTexture::filterAddressing: linear, clamped (the font's)
    return made;
}

// RADAR_SPRITE_WAYPOINT in a colour: the game draws it (its size the radar's), with our copy in its sprite for that call
void DrawWaypoint(float x, float y, const uint32_t* argb) {
    void** slot = g_sprites ? g_sprites + kWaypointSprite : nullptr;
    void* stock = slot ? *slot : nullptr;
    if (void* tinted = slot && argb ? TintedWaypoint(*argb) : nullptr) *slot = tinted;
    DrawSprite(kWaypointSprite, x, y, 255);
    if (slot) *slot = stock;
}

// the radar of the HUD and the map draw their blips here: the others' waypoints after them
void HookDrawBlips(float arg) {
    // our own waypoint, the game's, in our colour when we chose one (the PC's): the copy in its sprite's slot for the game
    void** slot = g_sprites ? g_sprites + kWaypointSprite : nullptr;
    void* stock = slot ? *slot : nullptr;
    uint32_t own = 0;
    if (slot && players::OwnMarkArgb(own))
        if (void* tinted = TintedWaypoint(own)) *slot = tinted;
    o_drawBlips(arg);
    if (slot) *slot = stock;
    if (!net::Net().Online()) return;
    players::DrawRadarArrows();  // the other players, over the game's blips as the game's own player
    bool many = net::Net().Peers().size() > 1;  // more than one partner: the partners' marks are told apart by colour
    for (auto& [id, p] : g_remote) {
        V2 radar{}, screen{};
        ToRadar(radar, p);
        Limit(radar);
        ToScreen(screen, radar);
        uint32_t argb = 0;
        bool tint = players::MarkArgb(id, argb) || (many && id != net::Net().HostId() && (argb = players::AlliesArgb()));
        DrawWaypoint(screen.x, screen.y, tint ? &argb : nullptr);
    }
}

void Handle(uint8_t from, Reader& r) {
    bool on = r.U8() != 0;
    V2 p{r.F32(), r.F32()};
    if (!r.Ok() || from == net::Net().MyId() || !std::isfinite(p.x) || !std::isfinite(p.y)) return;
    if (on) g_remote[from] = p, g_setMs[from] = NowMs();
    else g_remote.erase(from), g_setMs.erase(from);
    LOGI("Waypoint of player %d: %s %.0f, %.0f", from, on ? "set" : "cleared", p.x, p.y);
}

}  // namespace

void Install() {
    ToRadar = game::Fn<void (*)(V2&, const V2&)>("_ZN6CRadar35TransformRealWorldPointToRadarSpaceER9CVector2DRKS0_");
    Limit = game::Fn<float (*)(V2&)>("_ZN6CRadar15LimitRadarPointER9CVector2D");
    ToScreen = game::Fn<void (*)(V2&, const V2&)>("_ZN6CRadar32TransformRadarPointToScreenSpaceER9CVector2DRKS0_");
    DrawSprite = game::Fn<void (*)(uint16_t, float, float, uint8_t)>("_ZN6CRadar15DrawRadarSpriteEtffh");
    g_sprites = (void**)game::Addr("_ZN6CRadar16RadarBlipSpritesE");
    if (!ToRadar || !Limit || !ToScreen || !DrawSprite) return;
    if (game::Hook("_ZN6CRadar9DrawBlipsEf", (void*)HookDrawBlips, (void**)&o_drawBlips)) {
        net::Net().SetHandler(proto::G_WAYPOINT, Handle);
        players::SetRadarArrowsHooked(true);
    }
}

void Clear() {
    g_remote.clear();
    g_setMs.clear();
    g_sentOn = false;
}

void OnPeerJoin() { g_sentOn = false; }  // a newcomer gets ours

void OnPeerLeave(uint8_t id) {
    g_remote.erase(id);
    g_setMs.erase(id);
}

bool Latest(float& x, float& y, uint8_t& who) {
    uint64_t best = 0;
    bool found = false;
    for (auto& [id, p] : g_remote)
        if (!found || g_setMs[id] > best) best = g_setMs[id], x = p.x, y = p.y, who = id, found = true;
    return found;
}

void Update() {
    if (!net::Net().Online() || NowMs() - g_pollMs < 500) return;
    g_pollMs = NowMs();
    V2 p{};
    bool on = LocalWaypoint(p);
    if (on == g_sentOn && (!on || std::fabs(p.x - g_sent.x) + std::fabs(p.y - g_sent.y) < 1.0f)) return;
    g_sentOn = on, g_sent = p;
    Writer w(proto::G_WAYPOINT);
    w.U8(on);
    w.F32(p.x);
    w.F32(p.y);
    net::Net().Send(proto::CH_RELIABLE, w);
    LOGI("Our waypoint %s %.0f, %.0f", on ? "set" : "cleared", p.x, p.y);
}

}  // namespace coop::waypoint
