#include "shared/ui/Ui.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "common/lib/i18n/I18n.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"
#include "shared/ui/font/Font.h"

namespace coop::ui {

namespace {

using game::CRGBA;

struct GameRect {
    float left, top, right, bottom;  // CRect of the mobile build (aml-psdk gta_base/Rect.h)
};

int (*ScreenWidth)() = nullptr;
int (*ScreenHeight)() = nullptr;
void (*PrintString)(float, float, int16_t*) = nullptr;
float (*GetStringWidth)(int16_t*, uint8_t, uint8_t) = nullptr;
void (*SetScale)(float) = nullptr;
// CRGBA has its own copy constructor in the game: arm64 passes it by a pointer to a copy (22.11.2026, Overlay)
void (*SetColor)(const CRGBA*) = nullptr;
void (*SetDropColor)(const CRGBA*) = nullptr;
void (*SetFontStyle)(uint8_t) = nullptr;
void (*SetEdge)(int8_t) = nullptr;
void (*SetOrientation)(uint8_t) = nullptr;
void (*SetBackground)(uint8_t, uint8_t) = nullptr;
void (*SetProportional)(uint8_t) = nullptr;
void (*SetWrapx)(float) = nullptr;
void (*SetCentreSize)(float) = nullptr;
void (*DrawRect)(const GameRect*, const CRGBA*) = nullptr;
struct Sprite {
    void* texture;  // CSprite2d: its RwTexture* alone
};
void (*DrawSprite)(Sprite*, const GameRect*, const CRGBA*, float, float, float, float, float, float, float, float) = nullptr;
bool* g_russian = nullptr;  // CFont::UsingRussianLanguage
const bool* g_efigs = nullptr;  // CFont::UsingEFIGSLanguage: the stars' font is 0 then, else 4 (DrawWanted)
// CHudColours::GetRGB returns a CRGBA, which has a copy constructor of its own: indirectly (x8), as this one does
struct HudRgba {
    uint8_t r = 0, g = 0, b = 0, a = 0;
    HudRgba() = default;
    HudRgba(const HudRgba& o) : r(o.r), g(o.g), b(o.b), a(o.a) {}
};
HudRgba (*HudRgb)(const void*, uint8_t, uint8_t) = nullptr;
const void* g_hudColour = nullptr;  // HudColour

int g_missing = 0;
template <typename F>
void Get(F& f, const char* symbol) {
    f = game::Fn<F>(symbol);
    g_missing += f == nullptr;
}

CRGBA Colour(uint32_t argb) { return CRGBA{(uint8_t)(argb >> 16), (uint8_t)(argb >> 8), (uint8_t)argb, (uint8_t)(argb >> 24)}; }

// CFont::SetScale(1) letters are about 1/40 of a 1080 high screen
float ScaleFor(float size) { return size * ScreenH() / 27.0f; }
// the mod's own font (font/Font.h) takes the line's height: about as tall letters as the game's at the same size
float LinePx(float size) { return size * ScreenH() * 1.55f; }
// its texts in the mod's font when it could be made: Russian letters whatever the game's language; the menu font's
// Latin labels stay the game's
bool OwnFont(Font font) { return font == FONT_TEXT && font::Ready(); }

void Style(float size, uint32_t argb, Font font = FONT_TEXT) {
    SetBackground(0, 0);
    SetProportional(1);
    SetFontStyle(font == FONT_PRICEDOWN && g_efigs && !*g_efigs ? 5 : (uint8_t)font);
    SetScale(ScaleFor(size));
    SetEdge(1);
    CRGBA shadow{0, 0, 0, (uint8_t)(argb >> 24)}, colour = Colour(argb);
    SetDropColor(&shadow);
    SetColor(&colour);
    SetWrapx(ScreenW() * 2);
    SetCentreSize(ScreenW() * 2);
}

const char* Latin(uint32_t cp) {
    static const char* const kRu[] = {"a", "b", "v", "g", "d", "e", "zh", "z", "i", "y", "k", "l", "m", "n", "o", "p",
                                      "r", "s", "t", "u", "f", "h", "ts", "ch", "sh", "sch", "", "y", "", "e", "yu", "ya"};
    if (cp >= 0x430 && cp <= 0x44F) return kRu[cp - 0x430];
    if (cp >= 0x410 && cp <= 0x42F) return kRu[cp - 0x410];  // capitals in small letters: rare, and readable
    if (cp == 0x401 || cp == 0x451) return "e";
    return "?";
}

}  // namespace

void ToGame(const std::string& utf8, int16_t* out, size_t max, bool russian) {
    std::wstring w = Utf8ToWide(utf8);
    size_t n = 0;
    auto put = [&](uint32_t c) {
        if (n + 1 < max) out[n++] = (int16_t)c;
    };
    for (wchar_t wc : w) {
        uint32_t c = (uint32_t)wc;
        if (c == 0x401) c = 0x415;  // Ё, ё: the texture has none
        if (c == 0x451) c = 0x435;
        if (c < 0x80) put(c == '~' ? '-' : c);  // '~' starts the game's colour tokens
        else if (russian && c >= 0x410 && c <= 0x44F) put(c - 0x390);
        else if (c >= 0x400 && c <= 0x45F)
            for (const char* p = Latin(c); *p; ++p) put((uint8_t)*p);
        else put('?');
    }
    out[n] = 0;
}

std::string FromGame(const int16_t* text, bool russian) {
    std::wstring w;
    for (size_t i = 0; text && text[i] && i < 400; ++i) {
        uint32_t c = (uint16_t)text[i];
        if (c == '~') {  // a token up to the next '~'
            size_t j = i + 1;
            while (text[j] && text[j] != '~' && j - i < 4) ++j;
            if (text[j] == '~') {
                i = j;
                continue;
            }
        }
        if (c < 0x80) w.push_back((wchar_t)c);
        else if (russian && c >= 0x80 && c <= 0xBF) w.push_back((wchar_t)(c + 0x390));
        else w.push_back(L'?');
    }
    return WideToUtf8(w);
}

bool Init() {
    Get(ScreenWidth, "_Z17OS_ScreenGetWidthv");
    Get(ScreenHeight, "_Z18OS_ScreenGetHeightv");
    Get(PrintString, "_ZN5CFont11PrintStringEffPs");
    Get(GetStringWidth, "_ZN5CFont14GetStringWidthEPshh");
    Get(SetScale, "_ZN5CFont8SetScaleEf");
    Get(SetColor, "_ZN5CFont8SetColorE5CRGBA");
    Get(SetDropColor, "_ZN5CFont12SetDropColorE5CRGBA");
    Get(SetFontStyle, "_ZN5CFont12SetFontStyleEh");
    Get(SetEdge, "_ZN5CFont7SetEdgeEa");
    Get(SetOrientation, "_ZN5CFont14SetOrientationEh");
    Get(SetBackground, "_ZN5CFont13SetBackgroundEhh");
    Get(SetProportional, "_ZN5CFont15SetProportionalEh");
    Get(SetWrapx, "_ZN5CFont8SetWrapxEf");
    Get(SetCentreSize, "_ZN5CFont13SetCentreSizeEf");
    Get(DrawRect, "_ZN9CSprite2d8DrawRectERK5CRectRK5CRGBA");
    Get(DrawSprite, "_ZN9CSprite2d4DrawERK5CRectRK5CRGBAffffffff");
    g_russian = (bool*)game::Addr("_ZN5CFont20UsingRussianLanguageE");
    g_efigs = (const bool*)game::Addr("_ZN5CFont18UsingEFIGSLanguageE");
    HudRgb = game::Fn<decltype(HudRgb)>("_ZN11CHudColours6GetRGBEhh");
    g_hudColour = (const void*)game::Addr("HudColour");
    g_missing += g_russian == nullptr;

    // self-check of ToGame: Cyrillic as russian.gxt has it ("Для" 0x84 0xAB 0xBF), else in Latin letters
    int16_t t[16];
    ToGame("Для ~", t, 16, true);
    assert(t[0] == 0x84 && t[1] == 0xAB && t[2] == 0xBF && t[3] == ' ' && t[4] == '-' && t[5] == 0);
    ToGame("Жук", t, 16, false);
    assert(t[0] == 'z' && t[1] == 'h' && t[2] == 'u' && t[3] == 'k' && t[4] == 0);
    (void)t;
    return g_missing == 0;
}

namespace {
std::vector<int> g_down;  // the fingers down (Android's UI thread)
bool g_putDown = false;
std::atomic<uint64_t> g_drawnMs{0};
}  // namespace

namespace {
float g_bandsY = 0;  // game thread: this frame's bands end there
}  // namespace

void NoteDrawn() {
    g_drawnMs = NowMs();
    g_bandsY = 0;
}
bool Shown() { return NowMs() - g_drawnMs < 400; }
float BandsTop(float least) { return std::max(least, g_bandsY); }
void BandsUsed(float bottom) { g_bandsY = std::max(g_bandsY, bottom); }

bool GameWidget(int index, float& x0, float& y0, float& x1, float& y1, bool* shown) {
    static auto* widgets = (void* const*)game::Addr("_ZN15CTouchInterface10m_pWidgetsE");
    const void* w = widgets && index >= 0 && index < 300 ? widgets[index] : nullptr;
    if (!w) return false;
    float a = game::Field<float>(w, 0x2C), b = game::Field<float>(w, 0x30), c = game::Field<float>(w, 0x34), d = game::Field<float>(w, 0x38);
    x0 = std::min(a, c), x1 = std::max(a, c), y0 = std::min(b, d), y1 = std::max(b, d);
    if (shown) *shown = game::Field<uint8_t>(w, 0x58) != 0;
    return x1 > x0 && y1 > y0;
}

bool GameWidgetOn(int index) {
    static auto* widgets = (void* const*)game::Addr("_ZN15CTouchInterface10m_pWidgetsE");
    const uint8_t* w = widgets && index >= 0 && index < 190 ? (const uint8_t*)widgets[index] : nullptr;
    return w && w[0x59] && w[0x58];
}

bool GameButtonIn(float x0, float y0, float x1, float y1, float cx, float cy, float r) {
    static auto* widgets = (void* const*)game::Addr("_ZN15CTouchInterface10m_pWidgetsE");
    if (!widgets) return false;
    float H = ScreenH();
    for (int n = 0; n < 190; ++n) {  // CTouchInterface::Update walks 0x5F0 bytes of them
        const uint8_t* w = (const uint8_t*)widgets[n];
        if (!w || !w[0x59] || !w[0x58]) continue;  // not enabled this frame, or faded out
        // a button by its kind (CWidget's third virtual, GetName: "BTN EC", "BT Skip", "RKT", "VC Shoot"...); the regions,
        // boards and texts (the look, the radar, the timers, the help) take no tap of a place
        auto getName = (*(const char* (***)(const void*))w)[2];
        const char* name = getName ? getName(w) : nullptr;
        if (!name || !(!strncmp(name, "BT", 2) || !strcmp(name, "RKT") || !strcmp(name, "TGT") || !strcmp(name, "VC Shoot") ||
                       !strcmp(name, "Hydraulics") || !strcmp(name, "Auto Hydraulics") || !strcmp(name, "Basketball Shoot")))
            continue;
        float a = game::Field<float>(w, 0x2C), b = game::Field<float>(w, 0x30), c = game::Field<float>(w, 0x34), d = game::Field<float>(w, 0x38);
        float wx0 = std::min(a, c), wx1 = std::max(a, c), wy0 = std::min(b, d), wy1 = std::max(b, d);
        if (wx1 - wx0 > H * 0.4f || wy1 - wy0 > H * 0.4f) continue;  // not a button's size
        if (r > 0.0f) {  // a circle: its nearest point of the box within its radius
            float dx = std::max({wx0 - cx, 0.0f, cx - wx1}), dy = std::max({wy0 - cy, 0.0f, cy - wy1});
            if (dx * dx + dy * dy < r * r) return true;
        } else if (wx0 < x1 && wx1 > x0 && wy0 < y1 && wy1 > y0) {
            return true;
        }
    }
    return false;
}

namespace {
struct Box {
    float x0, y0, x1, y1;
};
std::vector<Box> g_reserved;  // game thread
}  // namespace

void Reserve(float x0, float y0, float x1, float y1) {
    if (g_reserved.size() < 32) g_reserved.push_back({x0, y0, x1, y1});  // the chat takes them every frame
}

float TakeReservedLeft(float y0, float y1) {
    float left = 0;
    for (const Box& b : g_reserved)
        if (b.y1 > y0 && b.y0 < y1) left = left == 0 ? b.x0 : std::min(left, b.x0);
    g_reserved.clear();
    return left;
}

void NoteTouch(int type, int id) {
    auto it = std::find(g_down.begin(), g_down.end(), id);
    g_putDown = type == 2 && it == g_down.end();
    if (g_putDown) g_down.push_back(id);
    if (type == 1 && it != g_down.end()) g_down.erase(it);
}

bool TouchDown() { return g_putDown; }

float ScreenW() { return ScreenWidth ? (float)ScreenWidth() : 1920.0f; }
float ScreenH() { return ScreenHeight ? (float)ScreenHeight() : 1080.0f; }
bool RussianFont() { return g_russian && *g_russian; }

void Text(float x, float y, const std::string& utf8, float size, uint32_t argb, Align align, Font font) {
    if (g_missing || utf8.empty()) return;
    if (OwnFont(font)) return font::Text(x, y, utf8, LinePx(size), argb, align == LEFT ? 0 : align == CENTER ? 1 : 2);
    int16_t buf[512];
    ToGame(utf8, buf, 512, RussianFont());
    Style(size, argb, font);
    SetOrientation(align == LEFT ? 1 : align == RIGHT ? 2 : 0);
    PrintString(x, y, buf);
}

float TextWidth(const std::string& utf8, float size, Font font) {
    if (g_missing || utf8.empty()) return 0.0f;
    if (OwnFont(font)) return font::Width(utf8, LinePx(size));
    int16_t buf[512];
    ToGame(utf8, buf, 512, RussianFont());
    Style(size, 0xFFFFFFFF, font);
    return GetStringWidth(buf, 1, 0);
}

float Within(const std::string& utf8, float size, float room) {
    float wide = TextWidth(utf8, size);
    return wide > room && wide > 0.0f ? size * std::max(room, 1.0f) / wide : size;
}

std::vector<std::string> Lines(const std::string& utf8, float width, float size) {
    std::vector<std::string> out;
    std::wstring all = Utf8ToWide(utf8), line;
    for (size_t at = 0; at < all.size();) {
        size_t end = at + 1;  // the next piece: a word with the space after it, or up to where Chinese may be broken
        while (end < all.size() && all[end - 1] != L' ' && !i18n::MayBreak(all[end - 1], all[end])) ++end;
        std::wstring piece = all.substr(at, end - at);
        if (!line.empty() && TextWidth(Trim(WideToUtf8(line + piece)), size) > width) out.push_back(Trim(WideToUtf8(line))), line.clear();
        line += piece;
        at = end;
    }
    if (!Trim(WideToUtf8(line)).empty()) out.push_back(Trim(WideToUtf8(line)));
    return out;
}

float LineHeight(float size) { return font::Ready() ? LinePx(size) : size * ScreenH() * 1.15f; }

void Rect(float x0, float y0, float x1, float y1, uint32_t argb) {
    if (g_missing) return;
    GameRect r{x0, y0, x1, y1};
    CRGBA c = Colour(argb);
    DrawRect(&r, &c);
}

void Stars(float x, float y, int count, float size, uint8_t alpha) {
    if (g_missing || count <= 0 || !g_efigs || !HudRgb || !g_hudColour) return;
    int16_t text[8];
    int n = std::min(count, 6);
    for (int i = 0; i < n; ++i) text[i] = ']';
    text[n] = 0;
    SetBackground(0, 0);
    SetProportional(1);
    SetFontStyle(*g_efigs ? 0 : 4);
    SetScale(ScaleFor(size));
    SetEdge(1);
    CRGBA shadow{0, 0, 0, alpha};
    SetDropColor(&shadow);
    HudRgba gold = HudRgb(g_hudColour, 7, alpha);  // the lit stars' colour of DrawWanted
    CRGBA colour{gold.r, gold.g, gold.b, alpha};
    SetColor(&colour);
    SetWrapx(ScreenW() * 2);
    SetCentreSize(ScreenW() * 2);
    SetOrientation(2);  // right
    PrintString(x, y, text);
}

void Image(float x0, float y0, float x1, float y1, void* texture, uint32_t argb) {
    if (g_missing || !texture) return;
    game::Field<uint32_t>(texture, 0x60) = 0x3302;  // RwTexture::filterAddressing: linear, clamped (as font/Font.cpp's)
    Sprite sprite{texture};
    GameRect r{x0, y0, x1, y1};
    CRGBA colour = Colour(argb);
    // the corners' order of CSprite2d::Draw with this rect: bottom left, bottom right, top left, top right (font/Font.cpp)
    DrawSprite(&sprite, &r, &colour, 0.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f);
}

namespace {
// White on a clear ground, 4x4 samples a pixel for a smooth edge (as the waypoint's sprite, features/waypoint): a whole
// disc, or its rim from 0.9 of its radius out. Made at their first use; null when the game's functions are missing.
void* RoundTexture(bool rim) {
    static void* made[2] = {};
    static bool tried[2] = {};
    if (tried[rim]) return made[rim];
    tried[rim] = true;
    static auto imageCreate = game::Fn<void* (*)(int, int, int)>("_Z13RwImageCreateiii");
    static auto imageAlloc = game::Fn<void* (*)(void*)>("_Z21RwImageAllocatePixelsP7RwImage");
    static auto imageDestroy = game::Fn<int (*)(void*)>("_Z14RwImageDestroyP7RwImage");
    static auto rasterCreate = game::Fn<void* (*)(int, int, int, int)>("_Z14RwRasterCreateiiii");
    static auto rasterFromImage = game::Fn<void* (*)(void*, void*)>("_Z20RwRasterSetFromImageP8RwRasterP7RwImage");
    static auto rasterDestroy = game::Fn<int (*)(void*)>("_Z15RwRasterDestroyP8RwRaster");
    static auto textureCreate = game::Fn<void* (*)(void*)>("_Z15RwTextureCreateP8RwRaster");
    if (!imageCreate || !imageAlloc || !imageDestroy || !rasterCreate || !rasterFromImage || !rasterDestroy || !textureCreate)
        return nullptr;
    constexpr int kSize = 128;
    constexpr float kR = kSize * 0.5f - 1.0f, kInner = kR * 0.9f;
    void* image = imageCreate(kSize, kSize, 32);
    if (!image || !imageAlloc(image)) {
        if (image) imageDestroy(image);
        return nullptr;
    }
    int stride = game::Field<int32_t>(image, 0x10);  // RwImage: flags, width, height, depth, stride, then the pixels
    auto* px = game::Field<uint8_t*>(image, 0x18);
    for (int y = 0; y < kSize; ++y)
        for (int x = 0; x < kSize; ++x) {
            int in = 0;
            for (int s = 0; s < 16; ++s) {
                float dx = x + (s % 4 + 0.5f) / 4.0f - kSize * 0.5f, dy = y + (s / 4 + 0.5f) / 4.0f - kSize * 0.5f;
                float d = std::sqrt(dx * dx + dy * dy);
                in += d <= kR && (!rim || d >= kInner);
            }
            uint8_t* o = px + (size_t)y * stride + x * 4;  // RwRGBA
            o[0] = o[1] = o[2] = 255;
            o[3] = (uint8_t)(in * 255 / 16);
        }
    void* raster = rasterCreate(kSize, kSize, 32, 0x04 | 0x0500);  // rwRASTERTYPETEXTURE | rwRASTERFORMAT8888
    bool set = raster && rasterFromImage(raster, image);
    imageDestroy(image);
    made[rim] = set ? textureCreate(raster) : nullptr;
    if (!made[rim] && raster) rasterDestroy(raster);
    return made[rim];
}
}  // namespace

void Disc(float cx, float cy, float r, uint32_t argb) {
    if (void* t = RoundTexture(false)) Image(cx - r, cy - r, cx + r, cy + r, t, argb);
    else Rect(cx - r, cy - r, cx + r, cy + r, argb);  // square without the texture
}

void Ring(float cx, float cy, float r, uint32_t argb) {
    if (void* t = RoundTexture(true)) Image(cx - r, cy - r, cx + r, cy + r, t, argb);
}

void Mic(float cx, float cy, float s, uint32_t c) {
    float hw = s * 0.2f;
    Disc(cx, cy - s * 0.5f + hw, hw, c);
    Disc(cx, cy + s * 0.12f - hw, hw, c);
    Rect(cx - hw, cy - s * 0.5f + hw, cx + hw, cy + s * 0.12f - hw, c);
    float t = s * 0.08f;
    Rect(cx - s * 0.34f, cy - s * 0.12f, cx - s * 0.34f + t, cy + s * 0.24f, c);
    Rect(cx + s * 0.34f - t, cy - s * 0.12f, cx + s * 0.34f, cy + s * 0.24f, c);
    Rect(cx - s * 0.34f, cy + s * 0.24f, cx + s * 0.34f, cy + s * 0.24f + t, c);
    Rect(cx - t * 0.5f, cy + s * 0.24f, cx + t * 0.5f, cy + s * 0.48f, c);
    Rect(cx - s * 0.22f, cy + s * 0.46f, cx + s * 0.22f, cy + s * 0.46f + t, c);
}

float TalkMarkWidth(float size) { return LineHeight(size) * (0.85f * 0.68f + 0.3f); }

float TalkMark(float x, float y, float size, uint32_t argb) {
    float h = LineHeight(size), s = h * 0.85f;
    Mic(x + s * 0.34f, y + h * 0.5f, s, argb);
    return TalkMarkWidth(size);
}

void* GameTexture(const char* name) {
    // as the touch widgets do (CWidget::SetTexture): the buttons' database "mobile" registered for the look
    // (CTouchInterface::LoadTextureDB), TextureDatabaseRuntime::GetTexture, the database let go again; it is not
    // registered in the game, and the look found nothing without it (25.11)
    static auto get = game::Fn<void* (*)(const char*)>("_ZN22TextureDatabaseRuntime10GetTextureEPKc");
    static auto load = game::Fn<void* (*)()>("_ZN15CTouchInterface13LoadTextureDBEv");
    static auto unload = game::Fn<void (*)(void*)>("_ZN15CTouchInterface15UnloadTextureDBEP22TextureDatabaseRuntime");
    static std::map<std::string, void*> found;
    if (auto it = found.find(name); it != found.end()) return it->second;
    if (!get) return nullptr;
    void* db = load ? load() : nullptr;
    void* t = get(name);
    if (db && unload) unload(db);
    found[name] = t;  // kept with the reference it took (null too: the database has it or it never will)
    return t;
}

void Quad(float ax, float ay, float bx, float by, float cx, float cy, float dx, float dy, uint32_t argb) {
    // CSprite2d::Draw2DPolygon: a strip of its 3rd, 4th, 1st, 2nd point (2.11.311's): the corners round it go as a, b, d, c
    static auto polygon = game::Fn<void (*)(float, float, float, float, float, float, float, float, const CRGBA*)>(
        "_ZN9CSprite2d13Draw2DPolygonEffffffffRK5CRGBA");
    if (g_missing || !polygon) return;
    CRGBA colour = Colour(argb);
    polygon(ax, ay, bx, by, dx, dy, cx, cy, &colour);
}

void Line(float x0, float y0, float x1, float y1, float width, uint32_t argb) {
    float dx = x1 - x0, dy = y1 - y0, len = std::sqrt(dx * dx + dy * dy);
    if (len <= 0.0f) return;
    float nx = -dy / len * width * 0.5f, ny = dx / len * width * 0.5f;
    Quad(x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny, argb);
}

void Pill(float x0, float y0, float x1, float y1, uint32_t argb) {
    float r = (y1 - y0) * 0.5f;
    if (x1 - x0 < r * 2) return Disc((x0 + x1) * 0.5f, (y0 + y1) * 0.5f, r, argb);
    // the ends' halves and the box between them, edge to edge (a half of each disc under the box would show darker
    // through a see-through colour)
    void* t = RoundTexture(false);
    if (!t) return Rect(x0, y0, x1, y1, argb);
    Sprite sprite{t};
    CRGBA colour = Colour(argb);
    game::Field<uint32_t>(t, 0x60) = 0x3302;
    GameRect left{x0, y0, x0 + r, y1}, right{x1 - r, y0, x1, y1};
    // CSprite2d::Draw's corners: bottom left, bottom right, top left, top right (u, v each): the disc's left half, its right
    DrawSprite(&sprite, &left, &colour, 0.0f, 1.0f, 0.5f, 1.0f, 0.0f, 0.0f, 0.5f, 0.0f);
    DrawSprite(&sprite, &right, &colour, 0.5f, 1.0f, 1.0f, 1.0f, 0.5f, 0.0f, 1.0f, 0.0f);
    Rect(x0 + r, y0, x1 - r, y1, argb);
}

}  // namespace coop::ui
