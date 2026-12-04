#include "shared/ui/font/Font.h"

#include <jni.h>
#include <mod/amlmod.h>

#include <cmath>
#include <cstring>
#include <unordered_map>
#include <vector>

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

constexpr int kAtlasW = 2048, kAtlasH = 512, kPad = 4;
constexpr float kPixelSize = 56.0f;  // the glyphs' size in the atlas: drawn smaller or larger as asked

int g_state = 0;  // 0 not tried, 1 ready, -1 failed
std::unordered_map<uint32_t, Glyph> g_glyphs;
float g_cellH = 0;
struct Sprite {
    void* texture;  // CSprite2d: its RwTexture* alone
} g_sprite{nullptr};
void (*Draw)(Sprite*, const GameRect*, const CRGBA*, float, float, float, float, float, float, float, float) = nullptr;

bool Failed(JNIEnv* env) {
    if (!env->ExceptionCheck()) return false;
    env->ExceptionClear();
    return true;
}

// the letters the mod's texts use; any other is drawn as '?'
std::u32string Charset() {
    std::u32string s;
    for (char32_t c = 32; c < 127; ++c) s += c;
    for (char32_t c = 0x410; c <= 0x44F; ++c) s += c;
    s += U"ЁёІіЇїЄєҐґ«»—–…№°•·";  // · in the packs' titles
    return s;
}

// Android draws the glyphs: a bitmap of white letters on a clear ground, read back as ARGB
bool Render(std::vector<uint32_t>& pixels) {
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
        env->CallVoidMethod(paint, env->GetMethodID(paintC, "setTextSize", "(F)V"), kPixelSize);
        env->CallVoidMethod(paint, env->GetMethodID(paintC, "setColor", "(I)V"), (jint)0xFFFFFFFF);
        if (Failed(env)) break;
        float ascent = -env->CallFloatMethod(paint, env->GetMethodID(paintC, "ascent", "()F"));
        float descent = env->CallFloatMethod(paint, env->GetMethodID(paintC, "descent", "()F"));
        if (Failed(env)) break;
        g_cellH = std::ceil(ascent + descent) + kPad * 2;
        jobject config = env->GetStaticObjectField(configC, env->GetStaticFieldID(configC, "ARGB_8888", "Landroid/graphics/Bitmap$Config;"));
        jobject bitmap = env->CallStaticObjectMethod(
            bitmapC, env->GetStaticMethodID(bitmapC, "createBitmap", "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;"),
            kAtlasW, kAtlasH, config);
        if (Failed(env) || !bitmap) break;
        jobject canvas = env->NewObject(canvasC, env->GetMethodID(canvasC, "<init>", "(Landroid/graphics/Bitmap;)V"), bitmap);
        jmethodID measure = env->GetMethodID(paintC, "measureText", "(Ljava/lang/String;)F");
        jmethodID drawText = env->GetMethodID(canvasC, "drawText", "(Ljava/lang/String;FFLandroid/graphics/Paint;)V");
        if (Failed(env) || !canvas) break;
        float x = 0, y = 0;
        bool fits = true;
        for (char32_t c : Charset()) {
            std::wstring w(1, (wchar_t)c);
            jstring str = env->NewStringUTF(WideToUtf8(w).c_str());
            float advance = env->CallFloatMethod(paint, measure, str);
            float cell = std::ceil(advance) + kPad * 2;
            if (x + cell > kAtlasW) x = 0, y += g_cellH;
            if (y + g_cellH > kAtlasH) {
                fits = false;
                break;
            }
            env->CallVoidMethod(canvas, drawText, str, x + kPad, y + kPad + ascent, paint);
            env->DeleteLocalRef(str);
            if (Failed(env)) {
                fits = false;
                break;
            }
            g_glyphs[(uint32_t)c] = Glyph{x / kAtlasW, y / kAtlasH, (x + cell) / kAtlasW, (y + g_cellH) / kAtlasH, cell, advance};
            x += cell;
        }
        if (!fits) break;
        jintArray array = env->NewIntArray(kAtlasW * kAtlasH);
        env->CallVoidMethod(bitmap, env->GetMethodID(bitmapC, "getPixels", "([IIIIIII)V"), array, 0, kAtlasW, 0, 0, kAtlasW, kAtlasH);
        if (Failed(env) || !array) break;
        pixels.resize((size_t)kAtlasW * kAtlasH);
        env->GetIntArrayRegion(array, 0, kAtlasW * kAtlasH, (jint*)pixels.data());
        env->CallVoidMethod(bitmap, env->GetMethodID(bitmapC, "recycle", "()V"));
        ok = !Failed(env);
    } while (false);
    env->PopLocalFrame(nullptr);
    return ok;
}

// the bitmap into a texture of the game: RwImage, RwRaster (8888), RwTexture with linear filtering
bool Upload(const std::vector<uint32_t>& argb) {
    auto imageCreate = game::Fn<void* (*)(int, int, int)>("_Z13RwImageCreateiii");
    auto imageAlloc = game::Fn<void* (*)(void*)>("_Z21RwImageAllocatePixelsP7RwImage");
    auto imageDestroy = game::Fn<int (*)(void*)>("_Z14RwImageDestroyP7RwImage");
    auto rasterCreate = game::Fn<void* (*)(int, int, int, int)>("_Z14RwRasterCreateiiii");
    auto rasterFromImage = game::Fn<void* (*)(void*, void*)>("_Z20RwRasterSetFromImageP8RwRasterP7RwImage");
    auto textureCreate = game::Fn<void* (*)(void*)>("_Z15RwTextureCreateP8RwRaster");
    Draw = game::Fn<decltype(Draw)>("_ZN9CSprite2d4DrawERK5CRectRK5CRGBAffffffff");
    if (!imageCreate || !imageAlloc || !imageDestroy || !rasterCreate || !rasterFromImage || !textureCreate || !Draw) return false;
    void* image = imageCreate(kAtlasW, kAtlasH, 32);
    if (!image || !imageAlloc(image)) return false;
    // RwImage: flags, width, height, depth, stride (ints), then the pixels' pointer (RwRGBA, 4 bytes each)
    int stride = game::Field<int32_t>(image, 0x10);
    auto* dst = game::Field<uint8_t*>(image, 0x18);
    for (int row = 0; row < kAtlasH; ++row)
        for (int col = 0; col < kAtlasW; ++col) {
            uint32_t p = argb[(size_t)row * kAtlasW + col];
            uint8_t* o = dst + (size_t)row * stride + col * 4;
            o[0] = o[1] = o[2] = 0xFF, o[3] = (uint8_t)(p >> 24);  // white, the glyph's coverage as its alpha
        }
    constexpr int rwRASTERTYPETEXTURE = 0x04, rwRASTERFORMAT8888 = 0x0500;
    void* raster = rasterCreate(kAtlasW, kAtlasH, 32, rwRASTERTYPETEXTURE | rwRASTERFORMAT8888);
    if (raster) rasterFromImage(raster, image);
    imageDestroy(image);
    void* texture = raster ? textureCreate(raster) : nullptr;
    if (!texture) return false;
    // RwTexture::filterAddressing (after raster, dictionary, its list link, name[32], mask[32]): linear, clamped
    game::Field<uint32_t>(texture, 0x60) = 0x3302;
    g_sprite.texture = texture;
    return true;
}

bool Build() {
    std::vector<uint32_t> pixels;
    if (!Render(pixels) || !Upload(pixels)) {
        LOGW("the mod's own font could not be made: texts use the game's font (Latin letters for Russian)");
        g_glyphs.clear();
        return false;
    }
    LOGI("The mod's font: %zu letters", g_glyphs.size());
    return true;
}

const Glyph* Find(uint32_t c) {
    auto it = g_glyphs.find(c);
    if (it != g_glyphs.end()) return &it->second;
    it = g_glyphs.find('?');
    return it != g_glyphs.end() ? &it->second : nullptr;
}

}  // namespace

bool Ready() {
    if (g_state == 0) g_state = Build() ? 1 : -1;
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
