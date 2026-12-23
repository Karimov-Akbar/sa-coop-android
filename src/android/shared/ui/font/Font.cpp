#include "shared/ui/font/Font.h"

#include <jni.h>
#include <mod/amlmod.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>
#include <unordered_map>
#include <vector>

#include "common/lib/i18n/I18n.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"

namespace coop::ui::font {

namespace {

using game::CRGBA;

struct GameRect {
    float left, top, right, bottom;
};
struct Glyph {
    float u0, v0, u1, v1;  // in the atlas
    float w;               // its cell's width in atlas pixels (with the padding)
    float advance;         // to the next letter, in atlas pixels
};

constexpr int kAtlasW = 2048, kPad = 4;
// the glyphs' size in the atlas: drawn smaller or larger as asked. With Chinese smaller, for its hundreds of characters
constexpr float kPixelSize = 56.0f, kPixelSizeMany = 40.0f;

int g_state = 0;  // 0 not tried, 1 ready, -1 failed
int g_atlasH = 512;  // doubled when the letters do not fit, to 2048
std::unordered_map<uint32_t, Glyph> g_glyphs;
float g_cellH = 0;
struct Sprite {
    void* texture;  // CSprite2d: its RwTexture* alone
} g_sprite{nullptr}, g_before{nullptr};  // g_before: of the last atlas, till what was drawn with it this frame is on the screen
uint64_t g_beforeUntil = 0;
// Characters asked for that the atlas has not (Chinese, a nickname's): it is made anew with them a moment later, when the
// whole window has asked for its own. g_none: the ones that did not fit, '?' from then on
std::set<uint32_t> g_extra, g_wanted, g_none;
uint64_t g_growAt = 0;
void (*Draw)(Sprite*, const GameRect*, const CRGBA*, float, float, float, float, float, float, float, float) = nullptr;

bool Failed(JNIEnv* env) {
    if (!env->ExceptionCheck()) return false;
    env->ExceptionClear();
    return true;
}

// the letters the mod's texts use; any other comes when it is asked for (Grow)
std::u32string Charset() {
    std::u32string s;
    for (char32_t c = 32; c < 127; ++c) s += c;
    for (char32_t c = 0x410; c <= 0x44F; ++c) s += c;
    s += U"ЁёІіЇїЄєҐґ«»—–…№°•·";  // · in the packs' titles
    s += U"¡¿ºÀÁÂÃÄÇÈÉÊËÍÎÏÑÓÔÕÖÙÚÛÜßàáâãäçèéêëíîïñóôõöùúûüŒœĄąĆćĘęŁłŃńŚśŹźŻżĞğİıŞş“”„’";  // the other languages'
    for (uint32_t c : g_extra) s += (char32_t)c;
    return s;
}

// Android draws the glyphs: a bitmap of white letters on a clear ground, read back as ARGB
bool Render(std::vector<uint32_t>& pixels, std::unordered_map<uint32_t, Glyph>& glyphs, int height, float& cellH, bool& fits) {
    const std::u32string letters = Charset();
    bool many = std::any_of(letters.begin(), letters.end(), [](char32_t c) { return i18n::Ideograph((wchar_t)c); });
    JavaVM* vm = aml ? aml->GetJavaVM() : nullptr;
    JNIEnv* env = nullptr;
    if (!vm || vm->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK || !env) return false;  // a Java thread: the game's
    if (env->PushLocalFrame(64) != JNI_OK) return false;
    bool ok = false;
    do {
        jclass paintC = env->FindClass("android/graphics/Paint");
        jclass typefaceC = env->FindClass("android/graphics/Typeface");
        jclass bitmapC = env->FindClass("android/graphics/Bitmap");
        jclass configC = env->FindClass("android/graphics/Bitmap$Config");
        jclass canvasC = env->FindClass("android/graphics/Canvas");
        if (Failed(env) || !paintC || !typefaceC || !bitmapC || !configC || !canvasC) break;
        jobject paint = env->NewObject(paintC, env->GetMethodID(paintC, "<init>", "(I)V"), 1 | 0x80);  // ANTI_ALIAS | SUBPIXEL
        jobject bold = env->GetStaticObjectField(typefaceC, env->GetStaticFieldID(typefaceC, "DEFAULT_BOLD", "Landroid/graphics/Typeface;"));
        if (Failed(env) || !paint) break;
        env->CallObjectMethod(paint, env->GetMethodID(paintC, "setTypeface", "(Landroid/graphics/Typeface;)Landroid/graphics/Typeface;"), bold);
        env->CallVoidMethod(paint, env->GetMethodID(paintC, "setTextSize", "(F)V"), many ? kPixelSizeMany : kPixelSize);
        env->CallVoidMethod(paint, env->GetMethodID(paintC, "setColor", "(I)V"), (jint)0xFFFFFFFF);
        if (Failed(env)) break;
        float ascent = -env->CallFloatMethod(paint, env->GetMethodID(paintC, "ascent", "()F"));
        float descent = env->CallFloatMethod(paint, env->GetMethodID(paintC, "descent", "()F"));
        if (Failed(env)) break;
        cellH = std::ceil(ascent + descent) + kPad * 2;
        jobject config = env->GetStaticObjectField(configC, env->GetStaticFieldID(configC, "ARGB_8888", "Landroid/graphics/Bitmap$Config;"));
        jobject bitmap = env->CallStaticObjectMethod(
            bitmapC, env->GetStaticMethodID(bitmapC, "createBitmap", "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;"),
            kAtlasW, height, config);
        if (Failed(env) || !bitmap) break;
        jobject canvas = env->NewObject(canvasC, env->GetMethodID(canvasC, "<init>", "(Landroid/graphics/Bitmap;)V"), bitmap);
        jmethodID measure = env->GetMethodID(paintC, "measureText", "(Ljava/lang/String;)F");
        jmethodID drawText = env->GetMethodID(canvasC, "drawText", "(Ljava/lang/String;FFLandroid/graphics/Paint;)V");
        if (Failed(env) || !canvas) break;
        float x = 0, y = 0;
        for (char32_t c : letters) {
            std::wstring w(1, (wchar_t)c);
            jstring str = env->NewStringUTF(WideToUtf8(w).c_str());
            float advance = env->CallFloatMethod(paint, measure, str);
            float cell = std::ceil(advance) + kPad * 2;
            if (x + cell > kAtlasW) x = 0, y += cellH;
            if (y + cellH > height) {
                fits = false;
                break;
            }
            env->CallVoidMethod(canvas, drawText, str, x + kPad, y + kPad + ascent, paint);
            env->DeleteLocalRef(str);
            if (Failed(env)) {
                fits = false;
                break;
            }
            glyphs[(uint32_t)c] = Glyph{x / kAtlasW, y / height, (x + cell) / kAtlasW, (y + cellH) / height, cell, advance};
            x += cell;
        }
        if (!fits) break;
        jintArray array = env->NewIntArray(kAtlasW * height);
        if (Failed(env) || !array) break;  // up to 16 MB of the Java heap
        env->CallVoidMethod(bitmap, env->GetMethodID(bitmapC, "getPixels", "([IIIIIII)V"), array, 0, kAtlasW, 0, 0, kAtlasW, height);
        if (Failed(env)) break;
        pixels.resize((size_t)kAtlasW * height);
        env->GetIntArrayRegion(array, 0, kAtlasW * height, (jint*)pixels.data());
        env->CallVoidMethod(bitmap, env->GetMethodID(bitmapC, "recycle", "()V"));
        ok = !Failed(env);
    } while (false);
    env->PopLocalFrame(nullptr);
    return ok;
}

// the bitmap into a texture of the game: RwImage, RwRaster (8888), RwTexture with linear filtering
bool Upload(const std::vector<uint32_t>& argb, int height) {
    auto imageCreate = game::Fn<void* (*)(int, int, int)>("_Z13RwImageCreateiii");
    auto imageAlloc = game::Fn<void* (*)(void*)>("_Z21RwImageAllocatePixelsP7RwImage");
    auto imageDestroy = game::Fn<int (*)(void*)>("_Z14RwImageDestroyP7RwImage");
    auto rasterCreate = game::Fn<void* (*)(int, int, int, int)>("_Z14RwRasterCreateiiii");
    auto rasterFromImage = game::Fn<void* (*)(void*, void*)>("_Z20RwRasterSetFromImageP8RwRasterP7RwImage");
    auto textureCreate = game::Fn<void* (*)(void*)>("_Z15RwTextureCreateP8RwRaster");
    Draw = game::Fn<decltype(Draw)>("_ZN9CSprite2d4DrawERK5CRectRK5CRGBAffffffff");
    if (!imageCreate || !imageAlloc || !imageDestroy || !rasterCreate || !rasterFromImage || !textureCreate || !Draw) return false;
    void* image = imageCreate(kAtlasW, height, 32);
    if (!image || !imageAlloc(image)) return false;
    // RwImage: flags, width, height, depth, stride (ints), then the pixels' pointer (RwRGBA, 4 bytes each)
    int stride = game::Field<int32_t>(image, 0x10);
    auto* dst = game::Field<uint8_t*>(image, 0x18);
    for (int row = 0; row < height; ++row)
        for (int col = 0; col < kAtlasW; ++col) {
            uint32_t p = argb[(size_t)row * kAtlasW + col];
            uint8_t* o = dst + (size_t)row * stride + col * 4;
            o[0] = o[1] = o[2] = 0xFF, o[3] = (uint8_t)(p >> 24);  // white, the glyph's coverage as its alpha
        }
    constexpr int rwRASTERTYPETEXTURE = 0x04, rwRASTERFORMAT8888 = 0x0500;
    void* raster = rasterCreate(kAtlasW, height, 32, rwRASTERTYPETEXTURE | rwRASTERFORMAT8888);
    if (raster) rasterFromImage(raster, image);
    imageDestroy(image);
    void* texture = raster ? textureCreate(raster) : nullptr;
    if (!texture) return false;
    // RwTexture::filterAddressing (after raster, dictionary, its list link, name[32], mask[32]): linear, clamped
    game::Field<uint32_t>(texture, 0x60) = 0x3302;
    g_sprite.texture = texture;
    return true;
}

// the atlas with the letters of Charset; on a failure the one before stays
bool Make() {
    for (int height = g_atlasH; height <= 2048; height *= 2) {
        std::vector<uint32_t> pixels;
        std::unordered_map<uint32_t, Glyph> glyphs;
        float cellH = 0;
        bool fits = true;
        if (!Render(pixels, glyphs, height, cellH, fits)) {
            if (!fits) continue;
            return false;
        }
        if (!Upload(pixels, height)) return false;
        g_atlasH = height, g_cellH = cellH, g_glyphs = std::move(glyphs);
        LOGI("The mod's font: %zu letters, %d x %d", g_glyphs.size(), kAtlasW, height);
        return true;
    }
    return false;
}

bool Build() {
    if (Make()) return true;
    LOGW("the mod's own font could not be made: texts use the game's font (Latin letters for Russian)");
    return false;
}

void Drop(Sprite& s) {
    static auto destroy = game::Fn<int (*)(void*)>("_Z16RwTextureDestroyP9RwTexture");
    if (s.texture && destroy) destroy(s.texture);
    s.texture = nullptr;
}

// once a text is drawn: the atlas made anew with the characters asked for since
void Grow() {
    uint64_t now = NowMs();
    if (g_before.texture && now >= g_beforeUntil) Drop(g_before);
    if (g_wanted.empty() || now < g_growAt || g_before.texture) return;
    std::set<uint32_t> was = g_extra;
    g_extra.insert(g_wanted.begin(), g_wanted.end());
    void* old = g_sprite.texture;
    if (Make()) {
        g_before.texture = old, g_beforeUntil = now + 500;
    } else {
        LOGW("The mod's font: %zu more characters did not fit", g_wanted.size());
        g_extra = was;
        g_none.insert(g_wanted.begin(), g_wanted.end());
    }
    g_wanted.clear();
}

const Glyph* Find(uint32_t c) {
    auto it = g_glyphs.find(c);
    if (it != g_glyphs.end()) return &it->second;
    if (c >= 0xA0 && c < 0xFFFE && !(c >= 0xD800 && c < 0xE000) && !g_none.count(c)) {  // one Java's NewStringUTF takes
        if (g_wanted.empty()) g_growAt = NowMs() + 50;
        g_wanted.insert(c);
        return nullptr;
    }
    it = g_glyphs.find('?');
    return it != g_glyphs.end() ? &it->second : nullptr;
}

}  // namespace

bool Ready() {
    if (g_state == 0) g_state = Build() ? 1 : -1;
    if (g_state == 1) Grow();
    return g_state == 1;
}

float Width(const std::string& utf8, float px) {
    if (!Ready()) return 0.0f;
    float scale = px / g_cellH, w = 0;
    for (wchar_t c : Utf8ToWide(utf8))
        if (const Glyph* g = Find((uint32_t)c)) w += g->advance * scale;
    return w;
}

void Text(float x, float y, const std::string& utf8, float px, uint32_t argb, int align) {
    if (!Ready() || utf8.empty()) return;
    float scale = px / g_cellH;
    if (align) x -= Width(utf8, px) * (align == 1 ? 0.5f : 1.0f);
    std::wstring text = Utf8ToWide(utf8);
    float pad = kPad * scale;
    // a dark copy a little down and right first: the letters stand out on any ground, as the game's own with its drop
    float shadow = std::max(1.0f, px * 0.06f);
    CRGBA dark{0, 0, 0, (uint8_t)(((argb >> 24) * 200) / 255)}, colour{(uint8_t)(argb >> 16), (uint8_t)(argb >> 8), (uint8_t)argb,
                                                                       (uint8_t)(argb >> 24)};
    for (int pass = 0; pass < 2; ++pass) {
        float cx = x - pad;
        float off = pass == 0 ? shadow : 0.0f;
        for (wchar_t c : text) {
            const Glyph* g = Find((uint32_t)c);
            if (!g) continue;
            if (c != ' ') {
                GameRect r{cx + off, y + off - pad, cx + off + g->w * scale, y + off - pad + g_cellH * scale};
                // corners: top left, top right, bottom left, bottom right; the raster's rows go up from the bottom (GL):
                // with the bitmap's v the letters stood on their heads
                Draw(&g_sprite, &r, pass == 0 ? &dark : &colour, g->u0, g->v1, g->u1, g->v1, g->u0, g->v0, g->u1, g->v0);
            }
            cx += g->advance * scale;
        }
    }
}

}  // namespace coop::ui::font
