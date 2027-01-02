/*
 ============================================================================
  Typing Maestro - Unified Desktop HUD   (SDL3 + SDL3_ttf, single file)  v5
 ============================================================================
  C++ / SDL3 port of the HTML HUD prototype, then redesigned. All data is
  hard-coded sample data so you can review the look before integrating.

  BUILD
  -----
  Linux / macOS (SDL3 + SDL3_ttf installed, pkg-config available):
      g++ -std=c++17 -O2 typing_maestro_hud.cpp -o typing_maestro_hud \
          $(pkg-config --cflags --libs sdl3 sdl3-ttf)
  Windows (MSYS2 / MinGW-w64): same command, output typing_maestro_hud.exe
  Windows (MSVC, vcpkg):  vcpkg install sdl3 sdl3-ttf ; then
      cl /std:c++17 /O2 /EHsc typing_maestro_hud.cpp /link SDL3.lib SDL3_ttf.lib
  CMake:
      cmake_minimum_required(VERSION 3.16)
      project(typing_maestro_hud CXX)
      set(CMAKE_CXX_STANDARD 17)
      find_package(SDL3 REQUIRED)
      find_package(SDL3_ttf REQUIRED)
      add_executable(typing_maestro_hud typing_maestro_hud.cpp)
      target_link_libraries(typing_maestro_hud PRIVATE SDL3::SDL3 SDL3_ttf::SDL3_ttf)
  Android: build as the SDL3 app's main source; put optional fonts in assets/fonts/.

  CARD SYSTEM (v4)
  ----------------
  Every card defines its silhouette once as a Shape (shapeRR / shapeRRc per-corner radii / shapeCut / rrRot ...).
  drawCard() then draws shadow, ambient glow, tinted glass base, gloss, hairline, gradient border and the bottom
  colour strip THROUGH that same Shape, and geom() clips every triangle to it (gClip) - so there are no
  rectangular artifacts at any corner, whatever the shape. Training-mode tiles use the same clipping.
  Training-mode / Create / Race icons only animate while hovered or clicked (each has its own clock).

  PERFORMANCE (v5)
  ----------------
  * All geometry of a frame is batched (flushed only before text draws) -> ~10x fewer SDL_RenderGeometry calls.
  * Shapes use fixed storage, scratch buffers are static, colour functions are templates: no heap allocation per draw.
  * Silhouette clipping runs on the CPU only for triangles touching rounded corners (safe bands/inner rect pass through).
  * Background grid is built once per window size; aurora orbs are a pre-baked gaussian mesh (set kCyberGrid=false
    for the pure-orb look of e.html).

  RENDERING NOTES
  ---------------
  * Every shape (rounded rects, circles, lines, arcs, polygons) is drawn with
    SDL_RenderGeometry plus a 1px alpha "feather" fringe -> smooth anti-aliased
    edges, and NO per-frame texture generation, so animation stays smooth.
  * Text uses SDL3_ttf with light hinting (even glyph spacing, no ragged text).
    Fonts are auto-found in ./fonts, Android /system/fonts (Devanagari is scanned
    by name), Windows, Linux and macOS font folders. Override on the command line:
        ./typing_maestro_hud --font ui.ttf --mono mono.ttf --deva devanagari.ttf
    Hindi needs a Devanagari font; best results with SDL3_ttf built with HarfBuzz.

  CONTROLS
  --------
    Mouse   hover / click everything     Shift (hold) or SHIFT button: shifted keys
    Esc     close the 50-day calendar popup
 ============================================================================
*/

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>
#include "typing_backend.hpp"
#include "app_prefs.hpp"
#include "keymap_heatmap.hpp"
#include "review_page.hpp"
#include "typing_arcade.hpp"
#include "hindi_keymap.hpp"
#include "ttf_script_text.hpp"
#include "learn_typing.hpp"
#include "typing_race.hpp"
#include "instant_sprint.hpp"
#include "profile_page.hpp"
#include "typing_test_setup.hpp"
#include "typing_test_session.hpp"
#include "custom_typing_config.hpp"
#include "notebook_session.hpp"
#include "online_test_hub.hpp"
#include "exam_config.hpp"
#include "exam_typing.hpp"
#include "test_history_page.hpp"
#include "paragraph_bank.hpp"
#include "firebase_client.hpp"
#include "english_words.hpp"
#include "hindi_words.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>
#if defined(__ANDROID__)
#include <sys/system_properties.h>
#include <unistd.h>
#endif
#if defined(SDL_PLATFORM_ANDROID)
#include <jni.h>
#endif

// ============================================================================
//  Math helpers
// ============================================================================
static constexpr float PI = 3.14159265358979f;
static float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
static float lerpf(float a, float b, float t) { return a + (b - a) * t; }
static float easeOut(float t) { t = clampf(t, 0, 1); return 1 - std::pow(1 - t, 3.f); }
static float easeExpo(float t) { t = clampf(t, 0, 1); return t >= 1 ? 1.f : 1 - std::pow(2.f, -10 * t); }
static float smoothTo(float cur, float tgt, float k, float dt) { return cur + (tgt - cur) * (1.f - std::exp(-k * dt)); }
static std::string fmt(const char* f, ...) {
    char buf[256]; va_list ap; va_start(ap, f); vsnprintf(buf, sizeof buf, f, ap); va_end(ap); return buf;
}

// ============================================================================
//  Colors
// ============================================================================
struct Col { uint8_t r, g, b; float a; };
static Col hx(uint32_t rgb, float a = 1.f) { return Col{(uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8), (uint8_t)rgb, a}; }
static Col mixc(Col a, Col b, float t) {
    return Col{(uint8_t)lerpf(a.r, b.r, t), (uint8_t)lerpf(a.g, b.g, t), (uint8_t)lerpf(a.b, b.b, t), lerpf(a.a, b.a, t)};
}
static Col A(Col c, float a) { c.a *= a; return c; }
static const Col BG = hx(0x050712), CYAN = hx(0x00F2FE), MAGENTA = hx(0xFF2A85), VIOLET = hx(0x9D4EDD),
                 NEON = hx(0x00F5A0), TXT = hx(0xF8FAFC), TXT2 = hx(0xCBD5E1), WHITE = hx(0xFFFFFF);

static void flushGeom();
static void resetHudPointerState();
static std::string utf8TakeCodepoints(const std::string& s, size_t maxCp);
static SDL_Window*   WIN = nullptr;
static SDL_Renderer* REN = nullptr;
static float W = 1280, H = 720, SC = 1.f;   // output pixel size, UI scale
static float gA = 1.f;                      // global alpha (panel fade-ins)
static float gT = 0.f;                      // global animation clock (seconds)
static bool  gUseSmallTabletTextBoost = false;
static float FS(float px) {
    (void)gUseSmallTabletTextBoost;
    return px * SC * 1.28f;
}   // font size scale

enum PhoneTab { TAB_HOME = 0, TAB_ANALYSIS = 1, TAB_HISTORY = 2 };
static int   gForceFormFactor = 0;          // 0 = auto, 1 = phone, 2 = tablet/desktop
static int   gPhoneTab = TAB_HOME;
static int   gPhoneTabLast = TAB_HOME;
static float gPhoneTabAnim = 0.f;
static SDL_Texture* gPhoneTabOutTex = nullptr;
static SDL_Texture* gPhoneTabInTex = nullptr;
static int   gPhoneTabTexW = 0, gPhoneTabTexH = 0;
static float gPhoneTabSlideT = 1.f;
static int   gPhoneTabSlideDir = 1;

// Fullscreen phone push/pop page transition textures (ping-pong)
static SDL_Texture* gPhonePageTex[2] = {nullptr, nullptr};
static int   gPhonePageSlot = 0;
static int   gPhonePageTexW = 0, gPhonePageTexH = 0;
static bool  gPhonePageHavePrev = false;
static int   gPhonePageLastKind = -1;
static int   gPhonePageLastDepth = 0;
static float gPhonePageTransT = 1.f;
static int   gPhonePageTransDir = 1;

// Tablet/desktop rounded panel entrance animation state
static int   gDeskGameKind = 0, gDeskMidKind = 0, gDeskRightKind = 0;
static float gDeskGameT = 1.f, gDeskMidT = 1.f, gDeskRightT = 1.f;

static void freePhoneTransAssets() {
    if (gPhoneTabOutTex) { SDL_DestroyTexture(gPhoneTabOutTex); gPhoneTabOutTex = nullptr; }
    if (gPhoneTabInTex) { SDL_DestroyTexture(gPhoneTabInTex); gPhoneTabInTex = nullptr; }
    gPhoneTabTexW = gPhoneTabTexH = 0;
    gPhoneTabSlideT = 1.f;
    for (int i = 0; i < 2; ++i) {
        if (gPhonePageTex[i]) { SDL_DestroyTexture(gPhonePageTex[i]); gPhonePageTex[i] = nullptr; }
    }
    gPhonePageTexW = gPhonePageTexH = 0;
    gPhonePageHavePrev = false;
    gPhonePageLastKind = -1;
    gPhonePageTransT = 1.f;
}

static bool ensureTargetTex(SDL_Texture*& tex, int& tw, int& th, int pw, int ph) {
    if (pw <= 0 || ph <= 0 || !REN) return false;
    if (tex) {
        float cw = 0.f, ch = 0.f;
        if (SDL_GetTextureSize(tex, &cw, &ch) && (int)std::lround(cw) == pw && (int)std::lround(ch) == ph) {
            tw = pw; th = ph;
            return true;
        }
        SDL_DestroyTexture(tex);
        tex = nullptr;
    }
    tex = SDL_CreateTexture(REN, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, pw, ph);
    if (tex) {
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        tw = pw; th = ph;
    }
    return tex != nullptr;
}

static void currentPhonePageId(bool reviewEmbedded, int& kind, int& depth) {
    if (ReviewPage::Embed::isOpen() && !reviewEmbedded) { kind = 8; depth = 2; return; }
    if (LearnTyping::Embed::isOpen()) { kind = 9; depth = 1; return; }
    if (TestHistoryPage::Embed::isOpen()) { kind = 7; depth = 1; return; }
    if (CustomTypingConfig::isOpen()) { kind = 6; depth = 1; return; }
    if (TypingArcade::Embed::isOpen()) { kind = 10; depth = 1; return; }
    if (ProfilePage::Embed::isOpen()) {
        if (ProfilePage::Embed::isRightOpen()) { kind = 2; depth = 2; }
        else { kind = 1; depth = 1; }
        return;
    }
    if (ExamConfig::Embed::isOpen()) {
        if (TypingTestSetup::isParagraphOpen()) { kind = 5; depth = 2; }
        else { kind = 4; depth = 1; }
        return;
    }
    if (TypingTestSetup::isConfigOpen()) {
        if (TypingTestSetup::isParagraphOpen()) { kind = 5; depth = 2; }
        else { kind = 3; depth = 1; }
        return;
    }
    kind = 0; depth = 0;
}

static void compositePhonePageTransition(float w, float h, float dt, bool allowAnim) {
    if (gPhonePageTransT < 1.f && allowAnim) {
        gPhonePageTransT = std::min(1.f, gPhonePageTransT + dt / 0.26f);
        const float e = easeOut(gPhonePageTransT);
        const int prevSlot = 1 - gPhonePageSlot;
        SDL_SetRenderTarget(REN, nullptr);
        SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
        SDL_SetRenderClipRect(REN, nullptr);
        SDL_SetRenderScale(REN, 1.f, 1.f);
        SDL_SetRenderDrawColor(REN, BG.r, BG.g, BG.b, 255);
        SDL_RenderClear(REN);
        SDL_FRect outDst{-(float)gPhonePageTransDir * w * e, 0.f, w, h};
        SDL_FRect inDst{(float)gPhonePageTransDir * w * (1.f - e), 0.f, w, h};
        if (gPhonePageTex[prevSlot]) {
            SDL_SetTextureAlphaMod(gPhonePageTex[prevSlot], 255);
            SDL_RenderTexture(REN, gPhonePageTex[prevSlot], nullptr, &outDst);
            SDL_SetRenderDrawColor(REN, 5, 7, 18, (Uint8)std::lround(72.f * e));
            SDL_RenderFillRect(REN, &outDst);
        }
        if (gPhonePageTex[gPhonePageSlot]) {
            SDL_SetTextureAlphaMod(gPhonePageTex[gPhonePageSlot], 255);
            SDL_RenderTexture(REN, gPhonePageTex[gPhonePageSlot], nullptr, &inDst);
        }
    } else {
        SDL_SetRenderTarget(REN, nullptr);
        SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
        SDL_SetRenderClipRect(REN, nullptr);
        SDL_SetRenderScale(REN, 1.f, 1.f);
        if (gPhonePageTex[gPhonePageSlot]) {
            SDL_SetTextureAlphaMod(gPhonePageTex[gPhonePageSlot], 255);
            SDL_FRect dst{0.f, 0.f, w, h};
            SDL_RenderTexture(REN, gPhonePageTex[gPhonePageSlot], nullptr, &dst);
        }
    }
}
static float gPhoneScrollY[3] = {}, gPhoneScrollMax[3] = {}, gPhoneScrollVel[3] = {};
static bool  gPhoneDragging = false, gPhoneDragMoved = false;
static float gPhoneDownX = 0.f, gPhoneDownY = 0.f, gPhoneLastY = 0.f, gPhoneDragVel = 0.f;
static Uint64 gPhoneLastMoveNs = 0;
static SDL_FingerID gPhoneFingerId = 0;
static uint64_t gFrameNo = 1;
static int   gLastOrientMode = -1;          // -1 = unset, 0 = portrait, 1 = landscape
static float gDeviceDpi = 0.f;
static bool  gDeviceIsTabletProp = false;
static bool  gDeviceProbed = false;

static void probeDeviceMetricsOnce() {
    if (gDeviceProbed) return;
    gDeviceProbed = true;
#if defined(__ANDROID__)
    auto readProp = [](const char* key) -> std::string {
        char buf[PROP_VALUE_MAX] = {};
        int len = __system_property_get(key, buf);
        return (len > 0) ? std::string(buf, (size_t)len) : std::string();
    };
    std::string chars = readProp("ro.build.characteristics");
    if (chars.find("tablet") != std::string::npos) gDeviceIsTabletProp = true;
    std::string dens = readProp("ro.sf.lcd_density");
    if (dens.empty()) dens = readProp("qemu.sf.lcd_density");
    if (!dens.empty()) {
        int d = std::atoi(dens.c_str());
        if (d >= 100 && d <= 800) gDeviceDpi = (float)d;
    }
#elif defined(__linux__)
    auto readCmd = [](const char* cmd) -> std::string {
        std::string out;
        if (FILE* f = popen(cmd, "r")) {
            char buf[128];
            if (fgets(buf, sizeof(buf), f)) out = buf;
            pclose(f);
        }
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) out.pop_back();
        return out;
    };
    std::string chars = readCmd("/system/bin/getprop ro.build.characteristics 2>/dev/null");
    if (chars.find("tablet") != std::string::npos) gDeviceIsTabletProp = true;
    std::string dens = readCmd("/system/bin/getprop ro.sf.lcd_density 2>/dev/null");
    if (dens.empty()) dens = readCmd("/system/bin/getprop qemu.sf.lcd_density 2>/dev/null");
    if (!dens.empty()) {
        int d = std::atoi(dens.c_str());
        if (d >= 100 && d <= 800) gDeviceDpi = (float)d;
    }
#endif
}

static bool isLandscapeOnlyScreenActive() {
    // Only active typing/play screens (not setup/config/menus) enter immersive
    // fullscreen on Android (both phones and tablets) and landscape on phones.
    return InstantSprint::Embed::isOpen() ||
           TypingRace::Embed::isOpen() ||
           TypingTestSession::isOpen() ||
           (NotebookSession::Embed::isOpen() && !NotebookSession::Embed::inResultForTest()) ||
           OnlineTestHub::isFullscreenOpen() ||
           ExamTyping::Embed::isOpen() ||
           TypingArcade::Embed::inFullscreenGame() ||
           LearnTyping::Embed::inFullscreenSession();
}

#if defined(SDL_PLATFORM_ANDROID)
static void androidDebugLog(const char* msg);
#else
static inline void androidDebugLog(const char*) {}
#endif

// True while a typing engine is in an active typing/play session. During these
// states the Android on-screen keyboard (IME) must never appear, whether or not
// a physical keyboard is attached. Setup/config/profile/name fields stay
// outside this predicate so they keep normal on-screen keyboard input.
static bool isActiveTypingSession() {
    bool dbg = false;
#if defined(SDL_PLATFORM_ANDROID)
    static int calls = 0;
    dbg = (calls++ < 2);
    if (dbg) androidDebugLog("isActiveTypingSession enter");
#endif
    if (InstantSprint::Embed::isActiveTyping()) { if (dbg) androidDebugLog("active: InstantSprint"); return true; }
    if (dbg) androidDebugLog("check 2 TypingTestSession");
    if (TypingTestSession::isOpen()) { if (dbg) androidDebugLog("active: TypingTestSession"); return true; }
    if (dbg) androidDebugLog("check 3 ExamTyping");
    if (ExamTyping::Embed::isOpen() && !ExamTyping::Embed::isSpectator()) { if (dbg) androidDebugLog("active: ExamTyping"); return true; }
    if (dbg) androidDebugLog("check 4 Notebook");
    if (NotebookSession::Embed::isActiveTyping()) { if (dbg) androidDebugLog("active: Notebook"); return true; }
    if (dbg) androidDebugLog("check 5 LearnTyping");
    if (LearnTyping::Embed::inFullscreenSession()) { if (dbg) androidDebugLog("active: LearnTyping"); return true; }
    if (dbg) androidDebugLog("check 6 TypingRace");
    if (TypingRace::Embed::isActiveRaceTyping()) { if (dbg) androidDebugLog("active: TypingRace"); return true; }
    if (dbg) androidDebugLog("check 7 TypingArcade");
    if (TypingArcade::Embed::inFullscreenGame()) { if (dbg) androidDebugLog("active: TypingArcade"); return true; }
    if (dbg) androidDebugLog("active: none");
    return false;
}

// Physical phone form factor, independent of current window orientation. Used for
// the SDL orientation hint: a phone must be able to rotate to landscape for active
// typing screens even while it is still showing a portrait window.
static bool isPhoneDevice() {
    if (gForceFormFactor == 1) return true;
    if (gForceFormFactor == 2) return false;
    probeDeviceMetricsOnce();
    if (gDeviceIsTabletProp) return false;
    SDL_DisplayID did = WIN ? SDL_GetDisplayForWindow(WIN) : SDL_GetPrimaryDisplay();
    if (!did) did = SDL_GetPrimaryDisplay();
    SDL_Rect db{};
    if (SDL_GetDisplayBounds(did, &db) && db.w > 0 && db.h > 0) {
        const float shortSide = (float)std::min(db.w, db.h);
        float scale = SDL_GetDisplayContentScale(did);
        if (WIN) scale = std::max(scale, SDL_GetWindowDisplayScale(WIN));
        // Android density property is only meaningful for physical display drivers
        // (termux-x11/X11 or native Android). Offscreen/dummy drivers report arbitrary
        // desktop-sized windows that must not be mistaken for high-DPI phone screens.
        const char* drv = SDL_GetCurrentVideoDriver();
        const bool physical = drv && (std::strcmp(drv, "x11") == 0 || std::strcmp(drv, "android") == 0);
        if (physical && scale < 1.25f && gDeviceDpi >= 160.f) scale = gDeviceDpi / 160.f;
        if (physical && scale >= 1.25f && shortSide / scale < 600.f) return true;
        if (db.w < db.h) return true;
    }
    return W < H;
}

// Layout predicate: portrait or narrow windows fall back to the tabbed single-column
// layout even on tablets/desktop (e.g. before the display finishes rotating).
static bool isPhoneUi() {
    if (gForceFormFactor == 1) return true;
    if (W < H || W < 820.f) return true;
    if (gForceFormFactor == 2) return false;
    return isPhoneDevice();
}

#if defined(SDL_PLATFORM_ANDROID)
static int gLastAndroidDisplayMode = -1;   // bit0 = landscape, bit1 = immersive
static bool gAndroidDisplayGate = false;
static int gAndroidDisplayGateMode = 0;
static int gAndroidDisplayGateGeneration = 0;
static Uint64 gAndroidDisplayGateStartNs = 0;
static Uint64 gAndroidDisplayGateCallbackNs = 0;
static bool gAndroidDisplayGateHaveCallback = false;
static unsigned gAndroidDisplaySettleSeen = 0;

static std::atomic<unsigned> gAndroidDisplaySettleSeq{0};
static std::atomic<int> gAndroidDisplaySettleGeneration{0};
static std::atomic<int> gAndroidDisplaySettleMode{0};
static std::atomic<int> gAndroidDisplaySettleW{0};
static std::atomic<int> gAndroidDisplaySettleH{0};

// Called by MainActivity on the UI thread once the requested orientation and
// surface size have settled. Only atomics are touched here so the native
// render loop can wait without blocking the UI thread.
extern "C" JNIEXPORT void JNICALL
Java_com_typingmaestro_hud_MainActivity_nativeOnDisplayModeSettled(
        JNIEnv*, jclass, jint generation, jint mode, jint width, jint height) {
    gAndroidDisplaySettleGeneration.store((int)generation, std::memory_order_relaxed);
    gAndroidDisplaySettleMode.store((int)mode, std::memory_order_relaxed);
    gAndroidDisplaySettleW.store((int)width, std::memory_order_relaxed);
    gAndroidDisplaySettleH.store((int)height, std::memory_order_relaxed);
    gAndroidDisplaySettleSeq.fetch_add(1, std::memory_order_release);
}

// Startup diagnostics disabled to avoid JNI + MediaStore I/O overhead during cold start.
static inline void androidDebugLog(const char*) {}

// Ask the Android host activity (MainActivity.applyDisplayMode) to switch between
// the portrait dashboard and a landscape, immersive fullscreen secondary screen.
static bool androidApplyDisplayMode(bool landscape, bool immersive, int* outGeneration) {
    androidDebugLog("androidApplyDisplayMode enter");
    JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
    if (!env) { androidDebugLog("androidApplyDisplayMode no env"); return false; }
    jobject activity = (jobject)SDL_GetAndroidActivity();
    androidDebugLog(activity ? "androidApplyDisplayMode have activity" : "androidApplyDisplayMode no activity");
    if (!activity) return false;
    bool ok = false;
    jclass cls = env->GetObjectClass(activity);
    if (cls) {
        jmethodID mid = env->GetStaticMethodID(cls, "applyDisplayMode", "(ZZ)I");
        if (mid) {
            jint gen = env->CallStaticIntMethod(cls, mid,
                                                (jboolean)(landscape ? 1 : 0),
                                                (jboolean)(immersive ? 1 : 0));
            if (!env->ExceptionCheck()) {
                ok = true;
                if (outGeneration) *outGeneration = (int)gen;
            }
        }
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            ok = false;
        }
        env->DeleteLocalRef(cls);
    }
    env->DeleteLocalRef(activity);
    return ok;
}

// Synchronous predicate queried by SDLActivity.showTextInput() on the native
// thread: while an active typing session is running, refuse to create/focus
// the hidden edit view or raise the IME. SDL's own text-input-active flag is
// left untouched so physical keyboards still deliver SDL_EVENT_TEXT_INPUT.
extern "C" JNIEXPORT jboolean JNICALL
Java_org_libsdl_app_SDLActivity_nativeShouldBlockScreenKeyboard(JNIEnv*, jclass) {
    return isActiveTypingSession() ? JNI_TRUE : JNI_FALSE;
}

// Push the block state to the Android activity so an already-visible IME is
// hidden immediately when entering an active session.
static bool androidApplyScreenKeyboardBlock(bool blocked) {
    androidDebugLog(blocked ? "androidApplyScreenKeyboardBlock(true) enter"
                            : "androidApplyScreenKeyboardBlock(false) enter");
    JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
    if (!env) return false;
    jobject activity = (jobject)SDL_GetAndroidActivity();
    androidDebugLog(activity ? "androidApplyScreenKeyboardBlock have activity"
                             : "androidApplyScreenKeyboardBlock no activity");
    if (!activity) return false;
    bool ok = false;
    jclass cls = env->GetObjectClass(activity);
    if (cls) {
        jmethodID mid = env->GetStaticMethodID(cls, "setScreenKeyboardBlockedFromNative", "(Z)V");
        if (mid) {
            env->CallStaticVoidMethod(cls, mid, (jboolean)(blocked ? 1 : 0));
            if (!env->ExceptionCheck()) ok = true;
        }
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            ok = false;
        }
        env->DeleteLocalRef(cls);
    }
    env->DeleteLocalRef(activity);
    androidDebugLog(ok ? "androidApplyScreenKeyboardBlock done ok"
                       : "androidApplyScreenKeyboardBlock done fail");
    return ok;
}

static void syncScreenKeyboardBlock() {
    static bool first = true;
    if (first) { first = false; androidDebugLog("syncScreenKeyboardBlock first"); }
    const bool blocked = isActiveTypingSession();
    static bool initialized = false;
    static bool lastBlocked = false;
    if (initialized && blocked == lastBlocked) return;
    if (androidApplyScreenKeyboardBlock(blocked)) {
        initialized = true;
        lastBlocked = blocked;
    }
}

// Replace the outgoing screen with the flat app backdrop while Android rotates
// and relayouts the window. Presenting once here (instead of letting each
// intermediate surface size draw a new layout) keeps the system rotation clean
// and avoids showing the returning setup/preview page in landscape.
static void androidPresentDisplayBackdrop() {
    if (!REN) return;
    SDL_SetRenderTarget(REN, nullptr);
    SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
    SDL_SetRenderClipRect(REN, nullptr);
    SDL_SetRenderViewport(REN, nullptr);
    SDL_SetRenderScale(REN, 1.f, 1.f);
    SDL_SetRenderLogicalPresentation(REN, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    flushGeom();
    SDL_SetRenderDrawColor(REN, 6, 5, 16, 255);
    SDL_RenderClear(REN);
    SDL_RenderPresent(REN);
}
#endif

// Keeps the display mode (portrait dashboard on phones, landscape on tablets,
// and immersive fullscreen for active screens on both Android phones & tablets)
// in sync with the current HUD screen. Returns true while an Android
// orientation/immersive transition is in flight; the caller must skip drawing
// and presenting until the target surface is settled.
static bool syncDisplayMode() {
    const bool active = isLandscapeOnlyScreenActive();
    const bool phone = isPhoneDevice();
    const bool landscape = active || !phone;
#if defined(SDL_PLATFORM_ANDROID)
    const bool immersive = active;
    syncScreenKeyboardBlock();
    const int mode = (landscape ? 1 : 0) | (immersive ? 2 : 0);
    if (mode != gLastAndroidDisplayMode) {
        int ow = 0, oh = 0;
        if (REN) SDL_GetRenderOutputSize(REN, &ow, &oh);
        const bool initialNormal = (gLastAndroidDisplayMode == -1) && !immersive &&
                                   ow > 0 && oh > 0 && ((ow > oh) == landscape);
        if (!initialNormal) androidPresentDisplayBackdrop();
        int generation = 0;
        if (androidApplyDisplayMode(landscape, immersive, &generation)) {
            gLastAndroidDisplayMode = mode;
            gLastOrientMode = landscape ? 1 : 0;
            SDL_SetHint(SDL_HINT_ORIENTATIONS, landscape ? "LandscapeLeft LandscapeRight" : "Portrait");
            if (!initialNormal) {
                resetHudPointerState();
                gAndroidDisplayGate = true;
                gAndroidDisplayGateMode = mode;
                gAndroidDisplayGateGeneration = generation;
                gAndroidDisplayGateStartNs = SDL_GetTicksNS();
                gAndroidDisplayGateCallbackNs = 0;
                gAndroidDisplayGateHaveCallback = false;
                gAndroidDisplaySettleSeen = gAndroidDisplaySettleSeq.load(std::memory_order_acquire);
            }
        }
    }
    if (gAndroidDisplayGate) {
        unsigned seq = gAndroidDisplaySettleSeq.load(std::memory_order_acquire);
        if (seq != gAndroidDisplaySettleSeen) {
            gAndroidDisplaySettleSeen = seq;
            int generation = gAndroidDisplaySettleGeneration.load(std::memory_order_relaxed);
            int settledMode = gAndroidDisplaySettleMode.load(std::memory_order_relaxed);
            if (generation == gAndroidDisplayGateGeneration && settledMode == gAndroidDisplayGateMode) {
                gAndroidDisplayGateHaveCallback = true;
                gAndroidDisplayGateCallbackNs = SDL_GetTicksNS();
            }
        }
        Uint64 nowNs = SDL_GetTicksNS();
        bool release = false;
        if (gAndroidDisplayGateHaveCallback) {
            int ow = 0, oh = 0;
            if (REN) SDL_GetRenderOutputSize(REN, &ow, &oh);
            const bool wantLandscape = (gAndroidDisplayGateMode & 1) != 0;
            const bool frameMatches = ow > 0 && oh > 0 && ((ow > oh) == wantLandscape);
            if (frameMatches) release = true;
            else if ((nowNs - gAndroidDisplayGateCallbackNs) > 500000000ULL) release = true;
        }
        if ((nowNs - gAndroidDisplayGateStartNs) > 3000000000ULL) release = true;
        if (release) {
            gAndroidDisplayGate = false;
            gAndroidDisplayGateHaveCallback = false;
            return false;
        }
        return true;
    }
    return false;
#else
    const int wantLandscape = landscape ? 1 : 0;
    if (wantLandscape != gLastOrientMode) {
        gLastOrientMode = wantLandscape;
        SDL_SetHint(SDL_HINT_ORIENTATIONS, wantLandscape ? "LandscapeLeft LandscapeRight" : "Portrait");
    }
    return false;
#endif
}

static bool displayTransitionPending() {
#if defined(SDL_PLATFORM_ANDROID)
    return gAndroidDisplayGate;
#else
    return false;
#endif
}

// Keep the window covering the whole X11 screen/display. Xvnc's framebuffer can
// be resized dynamically by a VNC client (RandR) after connecting; re-fit the
// window whenever the display bounds change so the HUD never stays at the old
// size in a corner of the new framebuffer.
static int gFitW = -1, gFitH = -1, gFitX = -999999, gFitY = -999999;
static void fitWindowToDisplay() {
    if (!WIN) return;
    SDL_DisplayID did = SDL_GetDisplayForWindow(WIN);
    if (!did) did = SDL_GetPrimaryDisplay();
    SDL_Rect db{};
    if (!SDL_GetDisplayBounds(did, &db) || db.w <= 0 || db.h <= 0) return;
    if (db.w == gFitW && db.h == gFitH && db.x == gFitX && db.y == gFitY) return;
    bool sizeChanged = (db.w != gFitW || db.h != gFitH);
    bool posChanged = (db.x != gFitX || db.y != gFitY);
    gFitW = db.w; gFitH = db.h; gFitX = db.x; gFitY = db.y;
    if (posChanged) SDL_SetWindowPosition(WIN, db.x, db.y);
    if (sizeChanged) SDL_SetWindowSize(WIN, db.w, db.h);
    if (sizeChanged || posChanged) SDL_SyncWindow(WIN);
}

// ============================================================================
//  Fonts + text cache
// ============================================================================
struct FontFam {
    std::string mainPath, devaPath; bool bold = false;
    struct Entry { TTF_Font* f = nullptr; uint64_t lastUsed = 0; };
    std::map<int, Entry> sizes;
    std::map<int, Entry> devaSizes;
    static constexpr size_t kMaxSizes = 24;
    void evictOldest(std::map<int, Entry>& m) {
        while (m.size() >= kMaxSizes) {
            auto oldest = m.begin();
            for (auto it = m.begin(); it != m.end(); ++it) {
                if (it->second.lastUsed < oldest->second.lastUsed) oldest = it;
            }
            if (oldest->second.f) TTF_CloseFont(oldest->second.f);
            m.erase(oldest);
        }
    }
    void closeAll() {
        for (auto& p : sizes) if (p.second.f) TTF_CloseFont(p.second.f);
        sizes.clear();
        for (auto& p : devaSizes) if (p.second.f) TTF_CloseFont(p.second.f);
        devaSizes.clear();
    }
    TTF_Font* get(int px) {
        auto it = sizes.find(px);
        if (it != sizes.end()) {
            it->second.lastUsed = gFrameNo;
            return it->second.f;
        }
        if (mainPath.empty()) return nullptr;
        TTF_Font* f = TTF_OpenFont(mainPath.c_str(), (float)px);
        if (!f) {
            SDL_Log("TTF_OpenFont('%s') failed: %s", mainPath.c_str(), SDL_GetError());
            return nullptr;
        }
        TTF_SetFontHinting(f, TTF_HINTING_NORMAL);   // even glyph advances, crisp but not ragged
        if (bold) { TTF_SetFontStyle(f, TTF_STYLE_BOLD); }   // regular-weight system fonts look thin on dark UI
        evictOldest(sizes);
        sizes[px] = Entry{f, gFrameNo};
        return f;
    }
    TTF_Font* getDeva(int px) {
        auto it = devaSizes.find(px);
        if (it != devaSizes.end()) {
            it->second.lastUsed = gFrameNo;
            return it->second.f;
        }
        TTF_Font* df = TTF_ScriptText::openDevaFont(bold, (float)px, TTF_HINTING_NORMAL,
                                                    devaPath.empty() ? nullptr : devaPath.c_str());
        if (!df) return nullptr;
        evictOldest(devaSizes);
        devaSizes[px] = Entry{df, gFrameNo};
        return df;
    }
};
static FontFam FF[4];  // 0 = UI (bold), 1 = mono, 2 = UI regular, 3 = UI italic

static std::string firstExisting(const std::vector<const char*>& l) {
    for (auto p : l) { if (SDL_IOStream* io = SDL_IOFromFile(p, "rb")) { SDL_CloseIO(io); return p; } }
    return "";
}
struct ScanCtx { std::string want; std::vector<std::string> avoid; std::string found; };
static SDL_EnumerationResult SDLCALL scanCb(void* ud, const char* dir, const char* fn) {
    ScanCtx* c = (ScanCtx*)ud; std::string f = fn;
    bool ext = f.size() > 4 && (f.compare(f.size() - 4, 4, ".ttf") == 0 || f.compare(f.size() - 4, 4, ".otf") == 0 || f.compare(f.size() - 4, 4, ".ttc") == 0);
    if (ext && f.find(c->want) != std::string::npos) {
        for (auto& a : c->avoid) if (f.find(a) != std::string::npos) return SDL_ENUM_CONTINUE;
        if (c->found.empty()) { std::string d = dir; if (!d.empty() && d.back() != '/' && d.back() != '\\') d += '/'; c->found = d + f; }
    }
    return SDL_ENUM_CONTINUE;
}
static std::string scanFonts(const char* want, const std::vector<std::string>& avoid) {   // Android system font folders
    for (const char* d : {"/system/fonts/", "/product/fonts/", "/system_ext/fonts/", "/data/fonts/"}) {
        ScanCtx c{want, avoid, ""}; SDL_EnumerateDirectory(d, scanCb, &c);
        if (!c.found.empty()) return c.found;
    }
    return "";
}

static std::string gCliMonoFont, gCliDevaFont;
static bool gSecondaryFontsReady = false;
static void setupSecondaryFonts() {
    if (gSecondaryFontsReady) return;
    gSecondaryFontsReady = true;
    auto heavy = [](std::string p) { for (auto& c : p) if (c >= 'A' && c <= 'Z') c += 32; return p.find("bold") != std::string::npos || p.find("medium") != std::string::npos || p.find("black") != std::string::npos; };
    std::string mono = gCliMonoFont;
    if (mono.empty()) mono = firstExisting({
        "fonts/JetBrainsMono-Bold.ttf", "/system/fonts/DroidSansMono.ttf", "/system/fonts/CutiveMono.ttf", "C:/Windows/Fonts/consolab.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf", "/usr/share/fonts/TTF/DejaVuSansMono-Bold.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationMono-Bold.ttf", "/System/Library/Fonts/Menlo.ttc"});
    if (mono.empty()) mono = FF[0].mainPath;
    std::string deva = gCliDevaFont;
    if (deva.empty()) deva = firstExisting({
        "fonts/NotoSansDevanagari-Bold.ttf", "fonts/NotoSansDevanagari-Regular.ttf",
        "C:/Windows/Fonts/Nirmalab.ttf", "C:/Windows/Fonts/Nirmala.ttf", "C:/Windows/Fonts/mangalb.ttf", "C:/Windows/Fonts/mangal.ttf",
        "/usr/share/fonts/truetype/noto/NotoSansDevanagari-Bold.ttf", "/usr/share/fonts/truetype/noto/NotoSansDevanagari-Regular.ttf",
        "/usr/share/fonts/opentype/noto/NotoSansDevanagari-Regular.ttf", "/usr/share/fonts/noto/NotoSansDevanagari-Regular.ttf",
        "/usr/share/fonts/TTF/NotoSansDevanagari-Regular.ttf", "/usr/share/fonts/truetype/lohit-devanagari/Lohit-Devanagari.ttf",
        "/System/Library/Fonts/Kohinoor.ttc", "/System/Library/Fonts/Supplemental/DevanagariMT.ttc"});
    if (deva.empty()) deva = scanFonts("Devanagari", {"Serif", "Mono"});      // Android: NotoSansDevanagari*.ttf/.otf/-VF
    if (deva.empty()) deva = scanFonts("Hindi", {});
    if (deva.empty()) deva = scanFonts("Mukta", {});
    FF[1].bold = !heavy(mono);
    FF[1].mainPath = mono;
    for (int i = 0; i < 4; i++) FF[i].devaPath = deva;
    SDL_Log("Fonts -> ui:'%s' regular:'%s' italic:'%s' mono:'%s' deva:'%s'",
            FF[0].mainPath.c_str(), FF[2].mainPath.c_str(), FF[3].mainPath.c_str(), mono.c_str(), deva.c_str());
    if (deva.empty()) SDL_Log("WARNING: no Devanagari font found - Hindi keys will show boxes. Use --deva or put NotoSansDevanagari-*.ttf in ./fonts");
}

static void setupFonts(int argc, char** argv) {
    std::string ui;
    gCliMonoFont.clear();
    gCliDevaFont.clear();
    gSecondaryFontsReady = false;
    for (int i = 1; i + 1 < argc; i++) {
        if (!std::strcmp(argv[i], "--font")) ui = argv[i + 1];
        if (!std::strcmp(argv[i], "--mono")) gCliMonoFont = argv[i + 1];
        if (!std::strcmp(argv[i], "--deva")) gCliDevaFont = argv[i + 1];
    }
    if (ui.empty()) ui = firstExisting({
        "fonts/NotoSans-Bold.ttf",
        "fonts/Inter-Bold.ttf", "fonts/Inter-SemiBold.ttf", "fonts/Inter.ttf",
        "/system/fonts/Roboto-Bold.ttf", "/system/fonts/Roboto-Medium.ttf", "/system/fonts/Roboto-Regular.ttf",
        "C:/Windows/Fonts/segoeuib.ttf", "C:/Windows/Fonts/arialbd.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
        "/System/Library/Fonts/Supplemental/Arial Bold.ttf", "/Library/Fonts/Arial Bold.ttf"});
    if (ui.empty()) ui = scanFonts("Roboto", {"Mono", "Condensed", "Slab", "Serif"});
    if (ui.empty()) ui = scanFonts("NotoSans-", {"Serif", "Mono"});
    if (ui.empty()) ui = scanFonts("DroidSans", {"Mono", "Fallback"});
    std::string regular = firstExisting({
        "fonts/NotoSans-Regular.ttf", "fonts/Inter-Regular.ttf", "fonts/Inter.ttf",
        "/system/fonts/Roboto-Regular.ttf",
        "C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/arial.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/System/Library/Fonts/Supplemental/Arial.ttf", "/Library/Fonts/Arial.ttf"});
    if (regular.empty()) regular = ui;
    std::string italic = firstExisting({
        "fonts/NotoSans-Italic.ttf", "fonts/Inter-Italic.ttf",
        "/system/fonts/Roboto-Italic.ttf",
        "C:/Windows/Fonts/segoeuiit.ttf", "C:/Windows/Fonts/ariali.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Oblique.ttf", "/usr/share/fonts/TTF/DejaVuSans-Oblique.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Italic.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Italic.ttf",
        "/System/Library/Fonts/Supplemental/Arial Italic.ttf", "/Library/Fonts/Arial Italic.ttf"});
    if (italic.empty()) italic = regular;
    auto heavy = [](std::string p) { for (auto& c : p) if (c >= 'A' && c <= 'Z') c += 32; return p.find("bold") != std::string::npos || p.find("medium") != std::string::npos || p.find("black") != std::string::npos; };
    FF[0].bold = !heavy(ui); FF[0].mainPath = ui;      FF[0].devaPath.clear();
    FF[1].bold = FF[0].bold; FF[1].mainPath = ui;      FF[1].devaPath.clear();
    FF[2].bold = false;      FF[2].mainPath = regular; FF[2].devaPath.clear();
    FF[3].bold = false;      FF[3].mainPath = italic;  FF[3].devaPath.clear();
    if (ui.empty()) SDL_Log("WARNING: no UI font found - using built-in debug font. Use --font or ./fonts (assets/fonts on Android)");
}

struct TextTex { SDL_Texture* t = nullptr; int w = 0, h = 0; bool dbg = false; uint64_t lastUsed = 0; size_t bytes = 0; };
static std::unordered_map<std::string, TextTex> tcache;
static size_t gTCacheBytes = 0;
static constexpr size_t kMaxTCacheEntries = 768;
static constexpr size_t kMaxTCacheBytes = 16u * 1024u * 1024u;
static void tcacheClear() {
    for (auto& p : tcache) if (p.second.t) SDL_DestroyTexture(p.second.t);
    tcache.clear();
    gTCacheBytes = 0;
}
static void tcacheTrim(bool aggressive = false) {
    if (!aggressive && tcache.size() <= kMaxTCacheEntries && gTCacheBytes <= kMaxTCacheBytes) return;
    size_t targetEntries = aggressive ? 0 : (kMaxTCacheEntries * 3) / 4;
    size_t targetBytes = aggressive ? 0 : (kMaxTCacheBytes * 3) / 4;
    if (aggressive) { tcacheClear(); return; }
    std::vector<std::pair<uint64_t, std::string>> order;
    order.reserve(tcache.size());
    for (const auto& p : tcache) order.push_back({p.second.lastUsed, p.first});
    std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& e : order) {
        if (tcache.size() <= targetEntries && gTCacheBytes <= targetBytes) break;
        auto it = tcache.find(e.second);
        if (it != tcache.end()) {
            if (it->second.t) SDL_DestroyTexture(it->second.t);
            gTCacheBytes = (it->second.bytes <= gTCacheBytes) ? (gTCacheBytes - it->second.bytes) : 0;
            tcache.erase(it);
        }
    }
}
static TextTex& tex(int fam, int px, const std::string& s) {
    static std::string key; key.clear(); key += (char)('0' + fam); key += '|'; key += std::to_string(px); key += '|'; key += s;   // reused buffer: no allocation per lookup
    auto it = tcache.find(key);
    if (it != tcache.end()) { it->second.lastUsed = gFrameNo; return it->second; }
    static TextTex transientFail;
    TextTex tt;
    tt.lastUsed = gFrameNo;
    TTF_Font* f = FF[fam].get(px);
    TTF_Font* df = FF[fam].getDeva(px);
    if ((f || df) && !s.empty()) {
        SDL_Surface* sf = TTF_ScriptText::renderStringBlended(f, df, s.c_str(), s.size(), SDL_Color{255, 255, 255, 255});
        if (sf) {
            tt.t = SDL_CreateTextureFromSurface(REN, sf);
            tt.w = sf->w; tt.h = sf->h;
            SDL_DestroySurface(sf);
            if (!tt.t) {
                transientFail = TextTex{};
                return transientFail;
            }
            SDL_SetTextureScaleMode(tt.t, SDL_SCALEMODE_NEAREST);
            tt.bytes = (size_t)std::max(0, tt.w) * (size_t)std::max(0, tt.h) * 4u;
        }
    }
    if (!f && !df && !s.empty()) { tt.dbg = true; tt.w = (int)s.size() * px; tt.h = px; }
    gTCacheBytes += tt.bytes;
    return tcache.emplace(key, tt).first->second;
}
static int ipx(float px) { return std::max(8, (int)std::lround(px)); }
static float measureTextW(const std::string& s, int p, int fam = 0) {
    if (s.empty()) return 0.f;
    static std::string key; key.clear(); key += (char)('0' + fam); key += '|'; key += std::to_string(p); key += '|'; key += s;
    auto it = tcache.find(key);
    if (it != tcache.end()) { it->second.lastUsed = gFrameNo; return (float)it->second.w; }
    TTF_Font* f = FF[fam].get(p);
    TTF_Font* df = FF[fam].getDeva(p);
    if (!f && !df) return (float)(s.size() * (size_t)p);
    int mw = 0, mh = 0;
    TTF_ScriptText::measureString(f, df, s.c_str(), s.size(), &mw, &mh);
    return (float)mw;
}
static float textW(const std::string& s, float px, int fam = 0) { return (float)tex(fam, ipx(px), s).w; }

// (x, yc): yc is the vertical centre. align 0 left / 1 centre / 2 right. Returns drawn width.
static float text(const std::string& s, float x, float yc, float px, Col c, int fam = 0, int align = 0, float maxW = 0) {
    int p = ipx(px);
    std::string tmp; const std::string* ts = &s;
    TextTex* tt = nullptr;
    if (maxW > 0 && measureTextW(s, p, fam) > maxW) {
        // Measure without opening/rasterizing every intermediate pixel size or prefix texture.
        int minp = std::max(8, (int)(p * .62f));
        int lo = minp, hi = p, bestP = minp;
        while (lo <= hi) {
            int mid = lo + (hi - lo) / 2;
            if (measureTextW(s, mid, fam) <= maxW) { bestP = mid; lo = mid + 1; }
            else hi = mid - 1;
        }
        p = bestP;
        if (measureTextW(s, p, fam) > maxW) {
            // Collect valid UTF-8 codepoint boundary offsets and binary-search longest fitting prefix.
            static std::vector<size_t> bounds;
            bounds.clear();
            bounds.push_back(0);
            for (size_t i = 0; i < s.size();) {
                unsigned char ch = (unsigned char)s[i];
                size_t step = (ch < 0x80) ? 1 : ((ch & 0xE0) == 0xC0 ? 2 : ((ch & 0xF0) == 0xE0 ? 3 : 4));
                if (i + step > s.size()) break;
                i += step;
                bounds.push_back(i);
            }
            size_t blo = 0, bhi = bounds.size() - 1, bestIdx = 0;
            std::string cand;
            while (blo <= bhi) {
                size_t bmid = blo + (bhi - blo) / 2;
                cand.assign(s, 0, bounds[bmid]);
                cand += "...";
                if (measureTextW(cand, p, fam) <= maxW) { bestIdx = bmid; blo = bmid + 1; }
                else if (bmid == 0) break;
                else bhi = bmid - 1;
            }
            tmp.assign(s, 0, bounds[bestIdx]);
            tmp += "...";
            ts = &tmp;
        }
    }
    tt = &tex(fam, p, *ts);
    float dx = align == 1 ? x - tt->w / 2.f : (align == 2 ? x - tt->w : x);
    if (tt->dbg) {
        flushGeom();
        float k = p / 8.f;
        SDL_SetRenderDrawColor(REN, c.r, c.g, c.b, (Uint8)(clampf(c.a * gA, 0, 1) * 255.f + 0.5f));
        SDL_SetRenderScale(REN, k, k);
        SDL_RenderDebugText(REN, std::roundf(dx) / k, std::roundf(yc - tt->h / 2.f) / k, ts->c_str());
        SDL_SetRenderScale(REN, 1.f, 1.f);
        return (float)tt->w;
    }
    if (!tt->t) return 0;
    flushGeom();   // keep z-order: geometry queued so far is drawn before this text
    SDL_FRect d{std::roundf(dx), std::roundf(yc - tt->h / 2.f), (float)tt->w, (float)tt->h};
    SDL_SetTextureColorMod(tt->t, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(tt->t, (Uint8)(clampf(c.a * gA, 0, 1) * 255.f + 0.5f));
    SDL_RenderTexture(REN, tt->t, nullptr, &d);
    return (float)tt->w;
}

// ============================================================================
//  Anti-aliased geometry primitives (triangles + 1px alpha feather)
// ============================================================================
struct P2 { float x, y; };
static SDL_Vertex vtx(float x, float y, Col c) {
    SDL_Vertex v; v.position = {x, y};
    v.color = {c.r / 255.f, c.g / 255.f, c.b / 255.f, clampf(c.a * gA, 0, 1)};
    v.tex_coord = {0, 0}; return v;
}
struct Shape {
    P2 p[64], n[64]; int cnt = 0;                                  // fixed storage: shapes never touch the heap
    float bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;                      // bounds
    float ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0; bool hasInner = false;   // conservative inner rectangle (no clipping needed inside)
    float hx0 = 0, hy0 = 0, hx1 = 0, hy1 = 0, vx0 = 0, vy0 = 0, vx1 = 0, vy1 = 0; bool hasBands = false;   // "cross" safe bands: only corners need polygon clipping
    void add(P2 q) { if (cnt < 64) p[cnt++] = q; }
};
// When set, every triangle drawn through geom() is clipped to this convex silhouette. Only triangles that touch the
// rounded corners are clipped on the CPU; everything inside the safe bands passes straight through.
static const Shape* gClip = nullptr;
static void tri(std::vector<int>& id, int a, int b, int c) { id.push_back(a); id.push_back(b); id.push_back(c); }

// ---- draw-call batching: all geometry of a frame is accumulated and submitted in as few SDL_RenderGeometry calls as
//      possible; the batch is flushed only before text/texture draws, so z-order is preserved. ----
struct Batch { std::vector<SDL_Vertex> v; std::vector<int> id; };
static Batch gBatch;
static int gGeomCalls = 0;   // perf counter (--perf)
static void flushGeom() {
    if (gBatch.id.empty()) return;
    gGeomCalls++;
    SDL_RenderGeometry(REN, nullptr, gBatch.v.data(), (int)gBatch.v.size(), gBatch.id.data(), (int)gBatch.id.size());
    gBatch.v.clear(); gBatch.id.clear();
}
static void batchAdd(const SDL_Vertex* v, int nv, const int* idx, int ni) {
    if (gBatch.v.size() + (size_t)nv > 60000) flushGeom();
    int base = (int)gBatch.v.size();
    gBatch.v.insert(gBatch.v.end(), v, v + nv);
    size_t s0 = gBatch.id.size(); gBatch.id.resize(s0 + (size_t)ni);
    for (int i = 0; i < ni; i++) gBatch.id[s0 + i] = idx[i] + base;
}
struct CV { float x, y, r, g, b, a; };
static int clipEdge(const CV* in, int n, CV* out, float ax, float ay, float bx, float by) {
    int m = 0; float dx = bx - ax, dy = by - ay;
    for (int i = 0; i < n; i++) {
        const CV& P = in[i]; const CV& Q = in[(i + 1) % n];
        float dp = dx * (P.y - ay) - dy * (P.x - ax), dq = dx * (Q.y - ay) - dy * (Q.x - ax);
        bool pin = dp >= 0, qin = dq >= 0;
        if (pin) out[m++] = P;
        if (pin != qin) {
            float t = dp / (dp - dq); CV R;
            R.x = P.x + (Q.x - P.x) * t; R.y = P.y + (Q.y - P.y) * t; R.r = P.r + (Q.r - P.r) * t;
            R.g = P.g + (Q.g - P.g) * t; R.b = P.b + (Q.b - P.b) * t; R.a = P.a + (Q.a - P.a) * t; out[m++] = R;
        }
    }
    return m;
}
static void geomRaw(const SDL_Vertex* v, int nv, const int* idx, int ni) {
    if (nv <= 0 || ni <= 0) return;
    if (!gClip) { batchAdd(v, nv, idx, ni); return; }
    const Shape& S = *gClip; int ne = S.cnt;
    static std::vector<SDL_Vertex> ov; static std::vector<int> oi; ov.clear(); oi.clear();
    for (int i = 0; i + 2 < ni; i += 3) {
        const SDL_Vertex& a = v[idx[i]]; const SDL_Vertex& b = v[idx[i + 1]]; const SDL_Vertex& c = v[idx[i + 2]];
        float mnx = std::min(a.position.x, std::min(b.position.x, c.position.x)), mxx = std::max(a.position.x, std::max(b.position.x, c.position.x));
        float mny = std::min(a.position.y, std::min(b.position.y, c.position.y)), mxy = std::max(a.position.y, std::max(b.position.y, c.position.y));
        if (mxx < S.bx0 || mnx > S.bx1 || mxy < S.by0 || mny > S.by1) continue;
        bool pass = (S.hasInner && mnx >= S.ix0 && mxx <= S.ix1 && mny >= S.iy0 && mxy <= S.iy1) ||
                    (S.hasBands && ((mnx >= S.hx0 && mxx <= S.hx1 && mny >= S.hy0 && mxy <= S.hy1) || (mnx >= S.vx0 && mxx <= S.vx1 && mny >= S.vy0 && mxy <= S.vy1)));
        if (pass) { int b0 = (int)ov.size(); ov.push_back(a); ov.push_back(b); ov.push_back(c); tri(oi, b0, b0 + 1, b0 + 2); continue; }
        CV bufA[160], bufB[160]; CV* cur = bufA; CV* nxt = bufB; int n = 3; const SDL_Vertex* tv[3] = {&a, &b, &c};
        for (int k = 0; k < 3; k++) cur[k] = {tv[k]->position.x, tv[k]->position.y, tv[k]->color.r, tv[k]->color.g, tv[k]->color.b, tv[k]->color.a};
        for (int e = 0; e < ne && n >= 3 && n < 120; e++) {
            const P2& ea = S.p[e]; const P2& eb = S.p[(e + 1) % ne];
            if (ea.x == eb.x && ea.y == eb.y) continue;
            n = clipEdge(cur, n, nxt, ea.x, ea.y, eb.x, eb.y); std::swap(cur, nxt);
        }
        if (n >= 3) {
            int base = (int)ov.size();
            for (int k = 0; k < n; k++) { SDL_Vertex o; o.position = {cur[k].x, cur[k].y}; o.color = {cur[k].r, cur[k].g, cur[k].b, cur[k].a}; o.tex_coord = {0, 0}; ov.push_back(o); }
            for (int k = 1; k + 1 < n; k++) tri(oi, base, base + k, base + k + 1);
        }
    }
#ifdef TM_CLIPCHECK
    TM_CLIPCHECK(ov.data(), (int)ov.size());   // test hook: compiled out in normal builds
#endif
    if (!ov.empty()) batchAdd(ov.data(), (int)ov.size(), oi.data(), (int)oi.size());
}
static void geom(const std::vector<SDL_Vertex>& v, const std::vector<int>& idx) { geomRaw(v.data(), (int)v.size(), idx.data(), (int)idx.size()); }
static void stripIdx(std::vector<int>& id, int a0, int b0, int M) {   // closed strip between two rings of M verts
    for (int i = 0; i < M; i++) { int j = (i + 1) % M; tri(id, a0 + i, b0 + i, a0 + j); tri(id, b0 + i, b0 + j, a0 + j); }
}

static void rrPath(std::vector<P2>& out, float x, float y, float w, float h, float r, float d, int N) {
    x += d; y += d; w -= 2 * d; h -= 2 * d;
    if (w < .01f) w = .01f;
    if (h < .01f) h = .01f;
    float rr = std::min(std::max(r - d, 0.f), std::min(w, h) / 2.f);
    const float cxs[4] = {x + w - rr, x + w - rr, x + rr, x + rr}, cys[4] = {y + rr, y + h - rr, y + h - rr, y + rr};
    const float a0[4] = {-PI / 2, 0, PI / 2, PI};
    out.clear();
    for (int c = 0; c < 4; c++) for (int i = 0; i <= N; i++) { float a = a0[c] + PI / 2 * i / N; out.push_back({cxs[c] + std::cos(a) * rr, cys[c] + std::sin(a) * rr}); }
}
static int rrN(float r) { return std::max(2, std::min(6, (int)std::ceil(r / 3.2f))); }
static void rrRing(std::vector<SDL_Vertex>& v, float x, float y, float w, float h, float r, float d, int N, Col c) {
    static std::vector<P2> pts; rrPath(pts, x, y, w, h, r, d, N);
    for (auto& p : pts) v.push_back(vtx(p.x, p.y, c));
}
// bw <= 0: filled rounded rect;  bw > 0: outline of width bw drawn inside the rect
static void rrDraw(float x, float y, float w, float h, float r, float bw, Col c) {
    if (w < 1 || h < 1 || c.a * gA < .003f) return;
    r = std::min(r, std::min(w, h) / 2.f);
    int N = rrN(r), M = 4 * (N + 1);
    Col z = c; z.a = 0;
    static std::vector<SDL_Vertex> v; static std::vector<int> id; v.clear(); id.clear(); v.reserve(M * 4 + 1);
    if (bw <= 0) {
        v.push_back(vtx(x + w / 2, y + h / 2, c));
        rrRing(v, x, y, w, h, r, .5f, N, c);
        rrRing(v, x, y, w, h, r, -.5f, N, z);
        for (int i = 0; i < M; i++) tri(id, 0, 1 + i, 1 + ((i + 1) % M));
        stripIdx(id, 1, M + 1, M);
    } else {
        float al = 1.f; bw = std::max(.3f, std::min(bw, std::min(w, h) / 2.f - 1.f));
        if (bw < 1.f) { al = bw; bw = 1.f; }
        Col cc = c; cc.a *= al; Col zz = cc; zz.a = 0;
        rrRing(v, x, y, w, h, r, -.5f, N, zz); rrRing(v, x, y, w, h, r, .5f, N, cc);
        rrRing(v, x, y, w, h, r, bw - .5f, N, cc); rrRing(v, x, y, w, h, r, bw + .5f, N, zz);
        stripIdx(id, 0, M, M); stripIdx(id, M, 2 * M, M); stripIdx(id, 2 * M, 3 * M, M);
    }
    geom(v, id);
}
static void fillRR(float x, float y, float w, float h, float r, Col c) { rrDraw(x, y, w, h, r, 0, c); }
static void strokeRR(float x, float y, float w, float h, float r, float bw, Col c) { rrDraw(x, y, w, h, r, bw, c); }
static void card(float x, float y, float w, float h, float r, Col fill, Col border, float bw) {
    fillRR(x, y, w, h, r, fill);
    if (bw > 0 && border.a > 0) strokeRR(x, y, w, h, r, bw, border);
}
static void circle(float cx, float cy, float r, Col c) { fillRR(cx - r, cy - r, 2 * r, 2 * r, r, c); }
static void ringC(float cx, float cy, float r, float bw, Col c) { strokeRR(cx - r, cy - r, 2 * r, 2 * r, r, bw, c); }
static void fillRect(float x, float y, float w, float h, Col c) {
    SDL_Vertex v[4] = {vtx(x, y, c), vtx(x + w, y, c), vtx(x + w, y + h, c), vtx(x, y + h, c)}; static const int id[6] = {0, 1, 2, 0, 2, 3}; geomRaw(v, 4, id, 6);
}

// vertical gradient rounded rect (feathered on all sides)
static void fillRRGrad(float x, float y, float w, float h, float r, Col top, Col bot) {
    if (w < 2 || h < 2 || gA < .003f) return;
    r = std::min(r, std::min(w, h) / 2.f);
    const int N = std::max(2, std::min(6, (int)std::ceil(r / 2.6f))); struct L { float y, in; }; L rows[14]; int nr = 0;
    for (int i = 0; i <= N; i++) { float th = PI / 2 * i / N; rows[nr++] = {y + r * (1 - std::cos(th)), r * (1 - std::sin(th))}; }
    for (int i = N; i >= 0; i--) { float th = PI / 2 * i / N; rows[nr++] = {y + h - r * (1 - std::cos(th)), r * (1 - std::sin(th))}; }
    static std::vector<SDL_Vertex> v; static std::vector<int> id; v.clear(); id.clear();
    for (int i = 0; i < nr; i++) {
        Col c = mixc(top, bot, clampf((rows[i].y - y) / h, 0, 1)); Col z = c; z.a = 0;
        float lx = x + rows[i].in + .5f, rx = x + w - rows[i].in - .5f;
        v.push_back(vtx(lx, rows[i].y, c)); v.push_back(vtx(rx, rows[i].y, c));
        v.push_back(vtx(lx - 1.f, rows[i].y, z)); v.push_back(vtx(rx + 1.f, rows[i].y, z));
    }
    for (int i = 0; i + 1 < nr; i++) {
        int b = 4 * i;
        tri(id, b, b + 1, b + 4); tri(id, b + 1, b + 5, b + 4);
        tri(id, b, b + 2, b + 4); tri(id, b + 2, b + 6, b + 4);
        tri(id, b + 1, b + 3, b + 5); tri(id, b + 3, b + 7, b + 5);
    }
    Col ct = top; ct.a = 0; Col cb = bot; cb.a = 0; int T = (int)v.size(), lb = 4 * (nr - 1);
    v.push_back(vtx(v[0].position.x, y - 1.f, ct)); v.push_back(vtx(v[1].position.x, y - 1.f, ct));
    v.push_back(vtx(v[lb].position.x, y + h + 1.f, cb)); v.push_back(vtx(v[lb + 1].position.x, y + h + 1.f, cb));
    tri(id, 0, 1, T + 1); tri(id, 0, T + 1, T); tri(id, lb, lb + 1, T + 3); tri(id, lb, T + 3, T + 2);
    geom(v, id);
}

static void fillPolyArr(const P2* p, int n, Col c) {   // convex polygon, feathered, zero heap alloc
    if (!p || n < 3) return;
    float cx = 0, cy = 0; for (int i = 0; i < n; i++) { cx += p[i].x; cy += p[i].y; } cx /= n; cy /= n;
    Col z = c; z.a = 0;
    static std::vector<SDL_Vertex> v; static std::vector<int> id; v.clear(); id.clear();
    v.push_back(vtx(cx, cy, c));
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < n; i++) {
            const P2& q = p[i];
            float dx = q.x - cx, dy = q.y - cy, L = std::hypot(dx, dy); if (L < .001f) { dx = dy = 0; L = 1; }
            float off = pass == 0 ? -.5f : .5f;
            v.push_back(vtx(q.x + dx / L * off, q.y + dy / L * off, pass == 0 ? c : z));
        }
    for (int i = 0; i < n; i++) tri(id, 0, 1 + i, 1 + (i + 1) % n);
    stripIdx(id, 1, 1 + n, n);
    geom(v, id);
}
static void fillPoly(const std::vector<P2>& p, Col c) { fillPolyArr(p.data(), (int)p.size(), c); }
template <size_t N> static void fillPoly(const P2 (&p)[N], Col c) { fillPolyArr(p, (int)N, c); }
static void line(float x1, float y1, float x2, float y2, float w, Col c, bool round = true) {
    float dx = x2 - x1, dy = y2 - y1, L = std::hypot(dx, dy);
    if (L < .001f) { if (round) circle(x1, y1, w / 2, c); return; }
    float nx = -dy / L, ny = dx / L, hw = std::max(w, 1.f) / 2.f;
    if (w < 1.f) c.a *= w;
    float ci = std::max(hw - .5f, 0.f), co = hw + .5f; Col z = c; z.a = 0;
    static std::vector<SDL_Vertex> v; static std::vector<int> id; v.clear(); id.clear();
    for (int e = 0; e < 2; e++) {
        float px = e ? x2 : x1, py = e ? y2 : y1;
        v.push_back(vtx(px + nx * co, py + ny * co, z)); v.push_back(vtx(px + nx * ci, py + ny * ci, c));
        v.push_back(vtx(px - nx * ci, py - ny * ci, c)); v.push_back(vtx(px - nx * co, py - ny * co, z));
    }
    for (int k = 0; k < 3; k++) { tri(id, k, k + 1, k + 4); tri(id, k + 1, k + 5, k + 4); }
    geom(v, id);
    if (round && w > 1.6f) { circle(x1, y1, w / 2, c); circle(x2, y2, w / 2, c); }
}
// Polyline drawn up to `frac` of its length; optional dashing (on/off in px; 0 = solid)
static void polyline(const std::vector<P2>& pts, float w, Col c, float frac = 1.f, float on = 0, float off = 0) {
    float total = 0;
    for (size_t i = 1; i < pts.size(); i++) total += std::hypot(pts[i].x - pts[i - 1].x, pts[i].y - pts[i - 1].y);
    float limit = total * clampf(frac, 0, 1), walked = 0, period = on + off, ph = 0;
    bool caps = c.a * gA >= .95f;
    for (size_t i = 1; i < pts.size() && walked < limit; i++) {
        P2 a = pts[i - 1], b = pts[i];
        float L = std::hypot(b.x - a.x, b.y - a.y);
        if (L < .001f) continue;
        float segLimit = std::min(L, limit - walked);
        if (on <= 0) {
            line(a.x, a.y, a.x + (b.x - a.x) * segLimit / L, a.y + (b.y - a.y) * segLimit / L, w, c, caps);
        } else {
            float p = 0;
            while (p < segLimit) {
                bool onPhase = ph < on;
                float step = std::max(.01f, std::min(onPhase ? on - ph : period - ph, segLimit - p));
                if (onPhase) line(a.x + (b.x - a.x) * p / L, a.y + (b.y - a.y) * p / L, a.x + (b.x - a.x) * (p + step) / L, a.y + (b.y - a.y) * (p + step) / L, w, c, false);
                p += step; ph += step; if (ph >= period - .0001f) ph -= period;
            }
        }
        walked += L;
    }
}
template <class F> static void annulus(float cx, float cy, float r0, float r1, float a0, float a1, F&& cf) {
    if (r1 - r0 < 1.f) { r0 = r1 - 1.f; }
    int n = std::max(8, (int)std::ceil(std::fabs(a1 - a0) / (2 * PI) * 72));
    static std::vector<SDL_Vertex> v; static std::vector<int> id; v.clear(); id.clear();
    for (int i = 0; i <= n; i++) {
        float a = a0 + (a1 - a0) * i / n, c = std::cos(a), s = std::sin(a); Col col = cf(a); Col z = col; z.a = 0;
        v.push_back(vtx(cx + c * (r1 + .5f), cy + s * (r1 + .5f), z)); v.push_back(vtx(cx + c * (r1 - .5f), cy + s * (r1 - .5f), col));
        v.push_back(vtx(cx + c * (r0 + .5f), cy + s * (r0 + .5f), col)); v.push_back(vtx(cx + c * (r0 - .5f), cy + s * (r0 - .5f), z));
    }
    for (int i = 0; i < n; i++) { int b = 4 * i; for (int k = 0; k < 3; k++) { tri(id, b + k, b + k + 1, b + k + 4); tri(id, b + k + 1, b + k + 5, b + k + 4); } }
    geom(v, id);
}
static void radial(float cx, float cy, float rad, Col c, float op) {   // soft glow orb
    const int seg = 32, rings = 5;
    static std::vector<SDL_Vertex> v; static std::vector<int> id; v.clear(); id.clear();
    Col cc = c; cc.a = op; v.push_back(vtx(cx, cy, cc));
    for (int r = 1; r <= rings; r++) {
        float f = r / (float)rings; Col rc = c; rc.a = op * (1 - f) * (1 - f);
        for (int i = 0; i < seg; i++) { float a = 2 * PI * i / seg; v.push_back(vtx(cx + std::cos(a) * rad * f, cy + std::sin(a) * rad * f, rc)); }
    }
    for (int i = 0; i < seg; i++) tri(id, 0, 1 + i, 1 + (i + 1) % seg);
    for (int r = 1; r < rings; r++) {
        int b = 1 + (r - 1) * seg, nb = 1 + r * seg;
        for (int i = 0; i < seg; i++) { int j = (i + 1) % seg; tri(id, b + i, nb + i, nb + j); tri(id, b + i, nb + j, b + j); }
    }
    geom(v, id);
}


// ============================================================================
//  Reusable SHAPE system: define a silhouette once, then fill / stroke / glow /
//  clip every card layer to that same silhouette (any convex shape).
//  Fixed-size storage + template colour functions => zero heap allocations per call.
// ============================================================================
static auto solidFn(Col c) { return [c](float, float) { return c; }; }
static auto linG(float x0, float y0, float x1, float y1, Col c0, Col c1) {
    float dx = x1 - x0, dy = y1 - y0, L2 = std::max(1e-4f, dx * dx + dy * dy);
    return [=](float x, float y) { float t = clampf(((x - x0) * dx + (y - y0) * dy) / L2, 0, 1); return mixc(c0, c1, t); };
}
static void shapeFinish(Shape& s) {
    int n = s.cnt;
    s.bx0 = s.by0 = 1e9f; s.bx1 = s.by1 = -1e9f;
    for (int i = 0; i < n; i++) { const P2& q = s.p[i]; s.bx0 = std::min(s.bx0, q.x); s.bx1 = std::max(s.bx1, q.x); s.by0 = std::min(s.by0, q.y); s.by1 = std::max(s.by1, q.y); }
    for (int i = 0; i < n; i++) {
        const P2& c = s.p[i]; const P2& a = s.p[(i + n - 1) % n]; const P2& b = s.p[(i + 1) % n];
        float e1x = c.x - a.x, e1y = c.y - a.y, l1 = std::hypot(e1x, e1y), e2x = b.x - c.x, e2y = b.y - c.y, l2 = std::hypot(e2x, e2y), nx = 0, ny = 0;
        if (l1 > 1e-4f) { nx += e1y / l1; ny -= e1x / l1; }
        if (l2 > 1e-4f) { nx += e2y / l2; ny -= e2x / l2; }
        float L = std::hypot(nx, ny); if (L > 1e-5f) { nx /= L; ny /= L; }
        s.n[i] = {nx, ny};
    }
}
// rounded rect with an independent radius per corner (TL, TR, BR, BL)
static Shape shapeRRc(float x, float y, float w, float h, float rTL, float rTR, float rBR, float rBL) {
    float mr = std::min(w, h) / 2.f; rTL = clampf(rTL, 0, mr); rTR = clampf(rTR, 0, mr); rBR = clampf(rBR, 0, mr); rBL = clampf(rBL, 0, mr);
    const float cx[4] = {x + rTL, x + w - rTR, x + w - rBR, x + rBL}, cy[4] = {y + rTL, y + rTR, y + h - rBR, y + h - rBL};
    const float r[4] = {rTL, rTR, rBR, rBL}, a0[4] = {PI, 1.5f * PI, 0.f, .5f * PI};
    Shape s;
    for (int c = 0; c < 4; c++) {
        int N = r[c] < .5f ? 0 : std::max(2, std::min(8, (int)std::ceil(r[c] / 3.2f)));
        for (int i = 0; i <= N; i++) { float a = a0[c] + (N ? PI / 2 * i / N : 0.f); s.add({cx[c] + std::cos(a) * r[c], cy[c] + std::sin(a) * r[c]}); }
    }
    shapeFinish(s);
    s.ix0 = x + .3f * std::max(rTL, rBL); s.iy0 = y + .3f * std::max(rTL, rTR); s.ix1 = x + w - .3f * std::max(rTR, rBR); s.iy1 = y + h - .3f * std::max(rBL, rBR); s.hasInner = true;
    s.hx0 = x; s.hx1 = x + w; s.hy0 = y + std::max(rTL, rTR); s.hy1 = y + h - std::max(rBL, rBR);      // full-width band between the top and bottom corners
    s.vx0 = x + std::max(rTL, rBL); s.vx1 = x + w - std::max(rTR, rBR); s.vy0 = y; s.vy1 = y + h; s.hasBands = true;   // full-height band between left and right corners
    return s;
}
static std::unordered_map<uint64_t, Shape> gShapeCache;   // silhouettes are cached: static cards cost nothing per frame
static void shapeCacheTick() { if (gShapeCache.size() > 700) gShapeCache.clear(); }
static const Shape& shapeRR(float x, float y, float w, float h, float r) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h) || !std::isfinite(r)) {
        static const Shape kEmpty = shapeRRc(0, 0, 1, 1, 0, 0, 0, 0);
        return kEmpty;
    }
    uint64_t k = 1469598103934665603ULL; const float vals[5] = {x, y, w, h, r};
    for (float v : vals) { k ^= (uint64_t)(int64_t)std::llround(clampf(v, -1e6f, 1e6f) * 4.f); k *= 1099511628211ULL; }
    auto it = gShapeCache.find(k); if (it != gShapeCache.end()) return it->second;
    return gShapeCache.emplace(k, shapeRRc(x, y, w, h, r, r, r, r)).first->second;
}
static Shape shapeCut(float x, float y, float w, float h, float c) {   // chamfered-corner silhouette
    Shape s; const P2 pts[8] = {{x + c, y}, {x + w - c, y}, {x + w, y + c}, {x + w, y + h - c}, {x + w - c, y + h}, {x + c, y + h}, {x, y + h - c}, {x, y + c}};
    for (const P2& q : pts) s.add(q);
    shapeFinish(s); s.ix0 = x + .5f * c; s.iy0 = y + .5f * c; s.ix1 = x + w - .5f * c; s.iy1 = y + h - .5f * c; s.hasInner = true; return s;
}
static Shape rrRot(float cx, float cy, float w, float h, float r, float ang) {
    Shape s = shapeRRc(-w / 2, -h / 2, w, h, r, r, r, r); float c = std::cos(ang), sn = std::sin(ang);
    for (int i = 0; i < s.cnt; i++) { float x = s.p[i].x, y = s.p[i].y; s.p[i].x = cx + x * c - y * sn; s.p[i].y = cy + x * sn + y * c; }
    s.hasInner = false; s.hasBands = false; shapeFinish(s); return s;
}
static Shape shapeClipRect(const Shape& s, float x0, float y0, float x1, float y1) {
    P2 bufA[96], bufB[96]; P2* cur = bufA; P2* nx = bufB; int n = s.cnt;
    for (int i = 0; i < n; i++) cur[i] = s.p[i];
    auto clip = [&](int axis, float val, bool keepGE) {
        int m = 0;
        for (int i = 0; i < n && m < 90; i++) {
            P2 a = cur[i], b = cur[(i + 1) % n]; float av = axis ? a.y : a.x, bv = axis ? b.y : b.x;
            bool ai = keepGE ? av >= val : av <= val, bi = keepGE ? bv >= val : bv <= val;
            if (ai) nx[m++] = a;
            if (ai != bi) { float t = (val - av) / (bv - av); nx[m++] = {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t}; }
        }
        std::swap(cur, nx); n = m;
    };
    clip(0, x0, true); clip(0, x1, false); clip(1, y0, true); clip(1, y1, false);
    Shape r; for (int i = 0; i < n && i < 64; i++) r.add(cur[i]);
    if (r.cnt >= 3) shapeFinish(r);
    return r;
}
template <class F> static void shapeFill(const Shape& s, F&& cf, bool feather) {
    int n = s.cnt; if (n < 3) return;
    float cx = 0, cy = 0; for (int i = 0; i < n; i++) { cx += s.p[i].x; cy += s.p[i].y; } cx /= n; cy /= n;
    static std::vector<SDL_Vertex> v; static std::vector<int> id; v.clear(); id.clear(); float ins = feather ? .5f : 0.f;
    v.push_back(vtx(cx, cy, cf(cx, cy)));
    for (int i = 0; i < n; i++) { float px = s.p[i].x - s.n[i].x * ins, py = s.p[i].y - s.n[i].y * ins; v.push_back(vtx(px, py, cf(px, py))); }
    for (int i = 0; i < n; i++) tri(id, 0, 1 + i, 1 + (i + 1) % n);
    if (feather) {
        for (int i = 0; i < n; i++) { Col c = cf(s.p[i].x, s.p[i].y); c.a = 0; v.push_back(vtx(s.p[i].x + s.n[i].x * .5f, s.p[i].y + s.n[i].y * .5f, c)); }
        stripIdx(id, 1, 1 + n, n);
    }
    geom(v, id);
}
template <class F> static void shapeStroke(const Shape& s, float w, F&& cf) {   // border drawn inside the silhouette
    int n = s.cnt; if (n < 3) return; w = std::max(w, 1.f);
    const float off[4] = {.5f, -.5f, -(w - .5f), -(w + .5f)}, al[4] = {0, 1, 1, 0};
    static std::vector<SDL_Vertex> v; static std::vector<int> id; v.clear(); id.clear();
    for (int k = 0; k < 4; k++) for (int i = 0; i < n; i++) { float px = s.p[i].x + s.n[i].x * off[k], py = s.p[i].y + s.n[i].y * off[k]; Col c = cf(px, py); c.a *= al[k]; v.push_back(vtx(px, py, c)); }
    stripIdx(id, 0, n, n); stripIdx(id, n, 2 * n, n); stripIdx(id, 2 * n, 3 * n, n);
    geom(v, id);
}
static void shapeGlow(const Shape& s, float spread, Col c, float a, float dy = 0) {   // outside-only soft glow / shadow
    int n = s.cnt; if (n < 3 || a < .003f) return;
    static const float fo[4] = {0, .33f, .66f, 1}, fa[4] = {1, .42f, .1f, 0};
    static std::vector<SDL_Vertex> v; static std::vector<int> id; v.clear(); id.clear();
    for (int k = 0; k < 4; k++) for (int i = 0; i < n; i++) v.push_back(vtx(s.p[i].x + s.n[i].x * spread * fo[k], s.p[i].y + s.n[i].y * spread * fo[k] + dy * fo[k], A(c, a * fa[k])));
    stripIdx(id, 0, n, n); stripIdx(id, n, 2 * n, n); stripIdx(id, 2 * n, 3 * n, n);
    geom(v, id);
}
static void sFill(const Shape& s, Col c) { shapeFill(s, solidFn(c), true); }
static void sFillV(const Shape& s, Col t, Col b) { shapeFill(s, linG(0, s.by0, 0, s.by1, t, b), true); }
static void sStroke(const Shape& s, float w, Col c) { shapeStroke(s, w, solidFn(c)); }
static void sShadow(const Shape& s, float dx, float dy, Col c) {   // soft drop-shadow copy of a shape
    Shape t = s; for (int i = 0; i < t.cnt; i++) { t.p[i].x += dx; t.p[i].y += dy; }
    t.bx0 += dx; t.bx1 += dx; t.by0 += dy; t.by1 += dy; t.hasInner = false; t.hasBands = false; shapeFill(t, solidFn(c), true);
}
static void drawTexturedShape(SDL_Texture* tex, const Shape& s, float x0, float y0, float w, float h, float alpha) {
    int n = s.cnt; if (!tex || n < 3 || w < 1.f || h < 1.f || alpha < .003f) return;
    float cx = 0, cy = 0; for (int i = 0; i < n; i++) { cx += s.p[i].x; cy += s.p[i].y; } cx /= n; cy /= n;
    auto makeV = [&](float px, float py, float a) {
        SDL_Vertex vt; vt.position = {px, py};
        vt.color = {1.f, 1.f, 1.f, clampf(a, 0.f, 1.f)};
        vt.tex_coord = {clampf((px - x0) / w, 0.f, 1.f), clampf((py - y0) / h, 0.f, 1.f)};
        return vt;
    };
    static std::vector<SDL_Vertex> v; static std::vector<int> id; v.clear(); id.clear();
    v.push_back(makeV(cx, cy, alpha));
    for (int i = 0; i < n; i++) v.push_back(makeV(s.p[i].x - s.n[i].x * .5f, s.p[i].y - s.n[i].y * .5f, alpha));
    for (int i = 0; i < n; i++) tri(id, 0, 1 + i, 1 + (i + 1) % n);
    for (int i = 0; i < n; i++) v.push_back(makeV(s.p[i].x + s.n[i].x * .5f, s.p[i].y + s.n[i].y * .5f, 0.f));
    stripIdx(id, 1, 1 + n, n);
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    SDL_SetTextureColorMod(tex, 255, 255, 255);
    SDL_SetTextureAlphaMod(tex, 255);
    SDL_RenderGeometry(REN, tex, v.data(), (int)v.size(), id.data(), (int)id.size());
}

// ============================================================================
//  Embellishments: reel2-style glass cards (shadow, tint, gloss, hairline, gradient border, bottom strip)
//  Every layer is drawn through the card's own Shape, so nothing ever leaves the silhouette.
// ============================================================================
static void glowRR(float x, float y, float w, float h, float r, Col c, float spread, float k) {
    if (k <= .003f) return;
    const Shape& s = shapeRR(x, y, w, h, r); shapeGlow(s, spread, c, k * .62f, 0);
}
static void shadow(float x, float y, float w, float h, float r, float a) { const Shape& s = shapeRR(x, y, w, h, r); shapeGlow(s, 18 * SC, hx(0x000000), a * .8f, 6 * SC); }
static void hLine4(float x0, float x1, float y, float hgt, const Col c[4]) {
    SDL_Vertex v[8]; static const int id[18] = {0, 1, 2, 1, 3, 2, 2, 3, 4, 3, 5, 4, 4, 5, 6, 5, 7, 6}; float xs[4] = {x0, lerpf(x0, x1, .33f), lerpf(x0, x1, .66f), x1};
    for (int k = 0; k < 4; k++) { v[2 * k] = vtx(xs[k], y, c[k]); v[2 * k + 1] = vtx(xs[k], y + hgt, c[k]); }
    geomRaw(v, 8, id, 18);
}
static void sheenShape(const Shape& s, float p, float a) {
    if (p <= 0 || p >= 1 || a <= .003f) return;
    const Shape* old = gClip; gClip = &s;
    float x = s.bx0, y = s.by0, w = s.bx1 - s.bx0, h = s.by1 - s.by0, bw = w * .22f, sk = h * .45f, cx = lerpf(x - bw - sk, x + w + bw, p);
    Col z = hx(0xFFFFFF, 0), m = hx(0xFFFFFF, a);
    SDL_Vertex v[6] = {vtx(cx - bw + sk, y, z), vtx(cx + sk, y, m), vtx(cx + bw + sk, y, z), vtx(cx - bw, y + h, z), vtx(cx, y + h, m), vtx(cx + bw, y + h, z)};
    static const int id[12] = {0, 1, 4, 0, 4, 3, 1, 2, 5, 1, 5, 4}; geomRaw(v, 6, id, 12);
    gClip = old;
}
static void sheen(float x, float y, float w, float h, float p, float a) { const Shape& s = shapeRR(x, y, w, h, 0); sheenShape(s, p, a); }
static float sheenPhase(float t, float off) { float p = std::fmod(t / 6.f + off, 1.f); return p < .3f ? p / .3f : 0.f; }

struct CardStyle {
    Col top, bot, border, hot, ambient; Col strip = hx(0, 0);
    float ambK = 0, bw = 1.2f, gloss = .07f; bool flatBorder = false, hairline = true;
};
static void drawCardLive(const Shape& sh, const CardStyle& st, float hv, float sheenP) {
    float s = SC, x = sh.bx0, y = sh.by0, w = sh.bx1 - sh.bx0, h = sh.by1 - sh.by0;
    shapeGlow(sh, 22 * s, hx(0x000000), .40f, 6 * s);                                  // soft shadow (outside only)
    float amb = st.ambK * .55f + hv * .20f; if (amb > .003f) shapeGlow(sh, 16 * s, st.ambient, amb);
    shapeFill(sh, linG(x, y, x + w, y + h, st.top, st.bot), true);                      // tinted glass base
    if (st.gloss > 0) {                                                                 // top gloss, clipped to silhouette
        float gh = std::min(h * .5f, 96 * s); Shape g = shapeClipRect(sh, x - 2, y - 2, x + w + 2, y + gh);
        if (g.cnt >= 3) shapeFill(g, linG(0, y, 0, y + gh, hx(0xFFFFFF, st.gloss), hx(0xFFFFFF, 0)), false);
    }
    const Shape* old = gClip; gClip = &sh;
    if (st.hairline) { Col hc[4] = {hx(0x00F2FE, 0), hx(0x00F2FE, .5f), hx(0xFF2A85, .5f), hx(0xFF2A85, 0)}; hLine4(x + w * .12f, x + w * .88f, y + .5f, 1.f, hc); }
    if (st.strip.a > .01f) { Col sc[4] = {A(st.strip, 0), st.strip, st.strip, A(st.strip, 0)}; hLine4(x, x + w, y + h - 3.2f * s, 3.2f * s, sc); }   // bottom colour strip follows the shape
    gClip = old;
    sheenShape(sh, sheenP, .22f);
    Col bc = mixc(st.border, st.hot, hv);
    if (st.flatBorder) shapeStroke(sh, st.bw * s, solidFn(bc));
    else shapeStroke(sh, st.bw * s, [=](float, float py) { float t = clampf((py - y) / h, 0, 1); Col c = bc; c.a = clampf(bc.a * lerpf(1.6f, .5f, t), 0, 1); return c; });
}
// ---- static card cache ----------------------------------------------------------------------------------------------
// A card at rest (no hover, no sheen) is identical every frame, so its shadow + glass + gloss + border are rendered ONCE
// into a texture and blitted with a single draw call (instead of ~600 triangles per card per frame). Hovered / animating
// cards still use the live path, so interaction looks exactly the same.
struct CardTex { SDL_Texture* t = nullptr; int pad = 0, w = 0, h = 0; bool premul = false; uint64_t lastUsed = 0; size_t bytes = 0; };
static std::unordered_map<uint64_t, CardTex> gCardCache; static float gCardCacheSC = 0; static bool gCardCacheOK = true;
static size_t gCardCacheBytes = 0;
static constexpr size_t kMaxCardCacheEntries = 128;
static constexpr size_t kMaxCardCacheBytes = 24u * 1024u * 1024u;
static void hashF(uint64_t& k, float v) { k ^= (uint32_t)(int32_t)std::lround(clampf(std::isfinite(v) ? v : 0.f, -1e6f, 1e6f) * 8.f); k *= 1099511628211ULL; }
static void hashC(uint64_t& k, const Col& c) { hashF(k, c.r); hashF(k, c.g); hashF(k, c.b); hashF(k, c.a * 100.f); }
static void shapeShift(Shape& s, float dx, float dy) {
    for (int i = 0; i < s.cnt; i++) { s.p[i].x += dx; s.p[i].y += dy; }
    s.bx0 += dx; s.bx1 += dx; s.by0 += dy; s.by1 += dy; s.ix0 += dx; s.ix1 += dx; s.iy0 += dy; s.iy1 += dy;
    s.hx0 += dx; s.hx1 += dx; s.hy0 += dy; s.hy1 += dy; s.vx0 += dx; s.vx1 += dx; s.vy0 += dy; s.vy1 += dy;
}
static void cardCacheClear() { for (auto& p : gCardCache) if (p.second.t) SDL_DestroyTexture(p.second.t); gCardCache.clear(); gCardCacheBytes = 0; }
static void cardCacheEvictOldest(size_t maxEntries, size_t maxBytes) {
    if (gCardCache.size() <= maxEntries && gCardCacheBytes <= maxBytes) return;
    std::vector<std::pair<uint64_t, uint64_t>> age;
    age.reserve(gCardCache.size());
    for (const auto& p : gCardCache) age.push_back({p.second.lastUsed, p.first});
    std::sort(age.begin(), age.end());
    size_t targetEntries = (maxEntries * 3) / 4;
    size_t targetBytes = (maxBytes * 3) / 4;
    for (const auto& e : age) {
        if (gCardCache.size() <= targetEntries && gCardCacheBytes <= targetBytes) break;
        auto it = gCardCache.find(e.second);
        if (it != gCardCache.end()) {
            if (it->second.t) SDL_DestroyTexture(it->second.t);
            gCardCacheBytes = (it->second.bytes <= gCardCacheBytes) ? (gCardCacheBytes - it->second.bytes) : 0;
            gCardCache.erase(it);
        }
    }
}
static void drawCard(const Shape& sh, const CardStyle& st, float hv, float sheenP) {
    if (gA < .003f) return;
    if (!gCardCacheOK || hv > .004f || sheenP > 0.f || gClip) { drawCardLive(sh, st, hv, sheenP); return; }
    if (gCardCacheSC != SC) { cardCacheClear(); gCardCacheSC = SC; }
    // Key by shape coordinates relative to (bx0, by0) so scrolling hits the cache instead of re-rasterising.
    const float sw = sh.bx1 - sh.bx0, shh = sh.by1 - sh.by0;
    uint64_t k = 1469598103934665603ULL; hashF(k, (float)sh.cnt); hashF(k, sw); hashF(k, shh);
    for (int i = 0; i < sh.cnt; i++) { hashF(k, sh.p[i].x - sh.bx0); hashF(k, sh.p[i].y - sh.by0); }
    hashC(k, st.top); hashC(k, st.bot); hashC(k, st.border); hashC(k, st.hot); hashC(k, st.ambient); hashC(k, st.strip);
    hashF(k, st.ambK * 100.f); hashF(k, st.bw * 100.f); hashF(k, st.gloss * 1000.f); k ^= (st.flatBorder ? 1u : 0u) | (st.hairline ? 2u : 0u); k *= 1099511628211ULL;
    auto it = gCardCache.find(k);
    if (it == gCardCache.end()) {
        CardTex ct; ct.pad = (int)std::ceil(32.f * SC);
        ct.w = (int)std::ceil(sw) + 2 * ct.pad; ct.h = (int)std::ceil(shh) + 2 * ct.pad;
        ct.lastUsed = gFrameNo;
        if (ct.w <= 0 || ct.h <= 0 || ct.w > 4096 || ct.h > 4096) { drawCardLive(sh, st, hv, sheenP); return; }
        ct.bytes = (size_t)ct.w * (size_t)ct.h * 4u;
        if (ct.bytes > kMaxCardCacheBytes / 2) { drawCardLive(sh, st, hv, sheenP); return; }
        cardCacheEvictOldest(kMaxCardCacheEntries, kMaxCardCacheBytes - ct.bytes);
        if (!(ct.t = SDL_CreateTexture(REN, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, ct.w, ct.h))) {
            gCardCacheOK = false;
            drawCardLive(sh, st, hv, sheenP);
            return;
        }
        ct.premul = SDL_SetTextureBlendMode(ct.t, SDL_ComposeCustomBlendMode(SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD, SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD));
        if (!ct.premul) SDL_SetTextureBlendMode(ct.t, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(ct.t, SDL_SCALEMODE_NEAREST);
        flushGeom();
        SDL_Rect prevClip{}; bool hadClip = SDL_RenderClipEnabled(REN);
        if (hadClip) SDL_GetRenderClipRect(REN, &prevClip);
        if (!SDL_SetRenderTarget(REN, ct.t)) {
            SDL_DestroyTexture(ct.t);
            gCardCacheOK = false;
            drawCardLive(sh, st, hv, sheenP);
            return;
        }
        SDL_SetRenderClipRect(REN, nullptr);
        SDL_SetRenderDrawColor(REN, 0, 0, 0, 0); SDL_RenderClear(REN);
        Shape ts = sh; shapeShift(ts, (float)ct.pad - sh.bx0, (float)ct.pad - sh.by0); float oldA = gA; gA = 1.f;
        drawCardLive(ts, st, 0.f, 0.f); flushGeom(); gA = oldA; SDL_SetRenderTarget(REN, nullptr);
        if (hadClip) SDL_SetRenderClipRect(REN, &prevClip);
        gCardCacheBytes += ct.bytes;
        it = gCardCache.emplace(k, ct).first;
    }
    CardTex& c = it->second; c.lastUsed = gFrameNo;
    flushGeom(); Uint8 a = (Uint8)(clampf(gA, 0, 1) * 255.f + .5f);
    SDL_SetTextureAlphaMod(c.t, a); SDL_SetTextureColorMod(c.t, c.premul ? a : 255, c.premul ? a : 255, c.premul ? a : 255);
    SDL_FRect d{std::roundf(sh.bx0 - (float)c.pad), std::roundf(sh.by0 - (float)c.pad), (float)c.w, (float)c.h};
    SDL_RenderTexture(REN, c.t, nullptr, &d);
}
[[maybe_unused]] static void fancyCard(float x, float y, float w, float h, float r, Col top, Col bot, Col border, Col glow, float glowK, float sheenP) {
    const Shape& sh = shapeRR(x, y, w, h, r); CardStyle st; st.top = top; st.bot = bot; st.border = border; st.hot = mixc(border, WHITE, .4f);
    st.ambient = glow; st.ambK = glowK; st.strip = A(mixc(border, WHITE, .25f), .55f); drawCard(sh, st, 0, sheenP);
}
static void gcard(float x, float y, float w, float h, float r, Col top, Col bot, Col border, float bw) {
    const Shape& sh = shapeRR(x, y, w, h, r); CardStyle st; st.top = top; st.bot = bot; st.border = border; st.hot = mixc(border, WHITE, .4f); st.ambient = border; st.bw = bw; drawCard(sh, st, 0, 0);
}
static void clipOn(float x, float y, float w, float h) { flushGeom(); SDL_Rect cr{(int)std::ceil(x), (int)std::ceil(y), std::max(1, (int)(w - 1)), std::max(1, (int)(h - 1))}; SDL_SetRenderClipRect(REN, &cr); }
static void clipOff() { flushGeom(); SDL_SetRenderClipRect(REN, nullptr); }

static void catmullInto(const P2* p, int n, int sub, std::vector<P2>& out) {
    out.clear();
    for (int i = 0; i + 1 < n; i++) {
        P2 p0 = p[std::max(i - 1, 0)], p1 = p[i], p2 = p[i + 1], p3 = p[std::min(i + 2, n - 1)];
        for (int k = 0; k < sub; k++) {
            float u = (float)k / sub, u2 = u * u, u3 = u2 * u;
            out.push_back({.5f * ((2 * p1.x) + (-p0.x + p2.x) * u + (2 * p0.x - 5 * p1.x + 4 * p2.x - p3.x) * u2 + (-p0.x + 3 * p1.x - 3 * p2.x + p3.x) * u3),
                           .5f * ((2 * p1.y) + (-p0.y + p2.y) * u + (2 * p0.y - 5 * p1.y + 4 * p2.y - p3.y) * u2 + (-p0.y + 3 * p1.y - 3 * p2.y + p3.y) * u3)});
        }
    }
    if (n) out.push_back(p[n - 1]);
}

// ============================================================================
//  Animated art: mode tiles, race / online cards, hero icons
// ============================================================================
static void boltPoly(float cx, float cy, float u, Col c) {
    auto B = [&](float x, float y) { return P2{cx + x * u, cy + y * u}; };
    const P2 p1[3] = {B(.2f, -1), B(-.5f, .1f), B(-.05f, .1f)};
    const P2 p2[3] = {B(.2f, -1), B(-.05f, .1f), B(.05f, -.2f)};
    const P2 p3[3] = {B(.05f, -.2f), B(-.05f, .1f), B(-.2f, 1)};
    const P2 p4[3] = {B(.05f, -.2f), B(-.2f, 1), B(.5f, -.2f)};
    fillPolyArr(p1, 3, c); fillPolyArr(p2, 3, c); fillPolyArr(p3, 3, c); fillPolyArr(p4, 3, c);
}
static void flameShape(float cx, float cy, float u, float t) {
    float f1 = .5f + .5f * std::sin(t * 9.f), f2 = .5f + .5f * std::sin(t * 13.f + 1.f), sw = std::sin(t * 6.f) * .12f, k = 1 + .07f * f1;
    auto Q = [&](float x, float y) { return P2{cx + x * u, cy + y * u}; };
    radial(cx, cy + .2f * u, u * 2.4f, hx(0xFB923C), .30f + .18f * f1);
    circle(cx, cy + .3f * u, .62f * u * k, hx(0xFFE08A));
    const P2 t1[3] = {Q(-.52f, .05f), Q(sw + .05f, -1.05f - .12f * f2), Q(.56f, .05f)};
    fillPolyArr(t1, 3, hx(0xFFE08A));
    circle(cx, cy + .45f * u, .38f * u * k, hx(0xFFF3C4));
    const P2 t2[3] = {Q(-.3f, .2f), Q(sw * .6f, -.55f - .1f * f1), Q(.32f, .2f)};
    fillPolyArr(t2, 3, hx(0xFFF3C4));
    circle(cx, cy + .55f * u, .2f * u, WHITE);
    for (int i = 0; i < 2; i++) { float ph = std::fmod(t * 1.1f + i * .5f, 1.f); circle(cx + (i ? .4f : -.35f) * u + std::sin(t * 4 + i) * .15f * u, cy - (.5f + ph * 1.1f) * u, std::max(.6f, 1.2f * SC * (1 - ph)), A(hx(0xFFE08A), 1 - ph)); }
}
// streak icon changes with the streak length
static void streakIcon(int n, float cx, float cy, float u, float t) {
    if (n <= 0) {   // sleeping ember
        circle(cx, cy + .5f * u, .55f * u, hx(0x7F1D1D)); circle(cx, cy + .5f * u, .3f * u * (.8f + .2f * std::sin(t * 2)), A(hx(0xFB923C), .9f));
        float ph = std::fmod(t * .5f, 1.f); text("z", cx + .8f * u, cy - (.2f + ph) * u, u * .9f, A(WHITE, 1 - ph), 0, 1); return;
    }
    flameShape(cx, cy, u * (n < 3 ? .72f : 1.f), t);
    if (n >= 7) for (int i = 0; i < 3; i++) { float a = t * 1.8f + i * 2.094f, px = cx + std::cos(a) * u * 1.55f, py = cy + std::sin(a) * u * 1.1f; radial(px, py, u * .5f, hx(0xFFF3C4), .5f); circle(px, py, .13f * u, WHITE); }
    if (n >= 14) for (int i = 0; i < 8; i++) { float a = t * .6f + i * PI / 4; line(cx + std::cos(a) * 1.5f * u, cy + std::sin(a) * 1.5f * u, cx + std::cos(a) * 1.9f * u, cy + std::sin(a) * 1.9f * u, .16f * u, A(hx(0xFFE08A), .8f), false); }
    if (n >= 30) {   // crown
        Col g = hx(0xFDE047); float by = cy - 1.45f * u;
        fillRR(cx - .6f * u, by, 1.2f * u, .3f * u, .08f * u, g);
        for (int i = -1; i <= 1; i++) {
            const P2 cp[3] = {{cx + (i * .45f - .2f) * u, by + .02f * u}, {cx + i * .45f * u, by - .55f * u}, {cx + (i * .45f + .2f) * u, by + .02f * u}};
            fillPolyArr(cp, 3, g);
        }
    }
}
[[maybe_unused]] static void clockBig(float cx, float cy, float u, float t) {
    radial(cx, cy, u * 2.6f, hx(0xBEF264), .22f + .1f * std::sin(t * 2));
    circle(cx, cy, u, A(WHITE, .16f)); ringC(cx, cy, u, std::max(1.5f, .13f * u), A(WHITE, .95f));
    float sa = t * 1.3f; annulus(cx, cy, u * .74f, u * .9f, sa, sa + 1.7f, [&](float a) { return A(hx(0xF7FEE7), (a - sa) / 1.7f * .85f); });
    float as = t * 2.4f - PI / 2; int lit = ((int)std::floor((as + PI / 2) / (PI / 6)) % 12 + 12) % 12;
    for (int i = 0; i < 12; i++) { float a = i * PI / 6 - PI / 2; line(cx + std::cos(a) * .6f * u, cy + std::sin(a) * .6f * u, cx + std::cos(a) * (i % 3 == 0 ? .5f : .54f) * u, cy + std::sin(a) * (i % 3 == 0 ? .5f : .54f) * u, i == lit ? .1f * u : .06f * u, i == lit ? WHITE : A(WHITE, .6f), false); }
    float ah = t * .05f - PI / 2, am = t * .6f - PI / 2; float lw = std::max(1.6f, .09f * u);
    line(cx, cy, cx + std::cos(ah) * .34f * u, cy + std::sin(ah) * .34f * u, lw * 1.3f, WHITE); line(cx, cy, cx + std::cos(am) * .5f * u, cy + std::sin(am) * .5f * u, lw, WHITE);
    line(cx, cy, cx + std::cos(as) * .62f * u, cy + std::sin(as) * .62f * u, lw * .7f, hx(0xFDE047)); circle(cx, cy, .1f * u, hx(0xFDE047));
    float oa = t * .9f; float px = cx + std::cos(oa) * u * 1.4f, py = cy + std::sin(oa) * u * 1.4f; radial(px, py, u * .6f, WHITE, .4f); circle(px, py, .1f * u, WHITE);
}
static void trendIcon(float x, float y, float w, float h, float t, Col tc = WHITE) {   // AVG WPM
    const float base[5] = {.3f, .46f, .62f, .8f, 1.f}; float bw = w / 6.6f, gp = bw * .4f; P2 tops[5];
    for (int i = 0; i < 5; i++) {
        float hh = h * base[i] * (.9f + .1f * std::sin(t * 2.2f + i * .8f)), bx = x + i * (bw + gp), by = y + h - hh;
        fillRRGrad(bx, by, bw, hh, bw * .3f, A(tc, .55f + .08f * i), A(tc, .16f)); tops[i] = {bx + bw / 2, by - h * .12f};
    }
    static std::vector<P2> sm;
    catmullInto(tops, 5, 8, sm);
    polyline(sm, 7 * SC, A(tc, .12f)); polyline(sm, 2.4f * SC, tc);
    float ang = std::atan2(tops[4].y - tops[3].y, tops[4].x - tops[3].x), hl = 7 * SC;
    line(tops[4].x, tops[4].y, tops[4].x + std::cos(ang + 2.55f) * hl, tops[4].y + std::sin(ang + 2.55f) * hl, 2.4f * SC, tc);
    line(tops[4].x, tops[4].y, tops[4].x + std::cos(ang - 2.55f) * hl, tops[4].y + std::sin(ang - 2.55f) * hl, 2.4f * SC, tc);
    float pp = std::fmod(t * .9f, 1.f); ringC(tops[4].x, tops[4].y, (3 + 10 * pp) * SC, 1.3f * SC, A(tc, .7f * (1 - pp)));
    float d = std::fmod(t * .5f, 1.f) * (float)(sm.size() - 1); int i0 = std::min((int)d, (int)sm.size() - 2); float f = d - i0;
    P2 q{lerpf(sm[i0].x, sm[i0 + 1].x, f), lerpf(sm[i0].y, sm[i0 + 1].y, f)}; radial(q.x, q.y, 7 * SC, tc, .6f); circle(q.x, q.y, 1.8f * SC, tc);
}
static void keysIcon(float x, float y, float w, float h, float t) {   // KEYSTROKES
    const char* L[6] = {"A", "S", "D", "J", "K", "L"}; float gp = 3 * SC, kw = (w - 2 * gp) / 3, kh = (h - gp) / 2;
    for (int r = 0; r < 2; r++) for (int c = 0; c < 3; c++) {
        int idx = r * 3 + c; float press = std::max(0.f, std::sin(t * 4.2f - idx * .9f)), dip = 2.2f * SC * press;
        float kx = x + c * (kw + gp), ky = y + r * (kh + gp);
        fillRR(kx, ky + 2.4f * SC, kw, kh - 1.f, 5 * SC, hx(0x26101B, .9f));
        glowRR(kx, ky + dip, kw, kh - 2.4f * SC, 4 * SC, hx(0xF87171), 6 * SC, .22f * press);
        fillRRGrad(kx, ky + dip, kw, kh - 2.4f * SC, 4 * SC, mixc(hx(0xE6BCC4), WHITE, press * .5f), mixc(hx(0xC78C99), WHITE, press * .3f));
        text(L[idx], kx + kw / 2, ky + dip + (kh - 2.4f * SC) / 2, std::min(FS(9), kh * .6f), hx(0x6B2D3D), 1, 1);
    }
}

// ============================================================================
//  v4 art: illustrated mode tiles (animate ONLY when active), minimal action cards, hero badges
// ============================================================================
static void sparkle(float cx, float cy, float r, Col c) {
    const P2 p1[4] = {{cx, cy - r}, {cx + r * .28f, cy}, {cx, cy + r}, {cx - r * .28f, cy}};
    const P2 p2[4] = {{cx - r, cy}, {cx, cy - r * .28f}, {cx + r, cy}, {cx, cy + r * .28f}};
    fillPolyArr(p1, 4, c);
    fillPolyArr(p2, 4, c);
}
struct Rot { float cx, cy, c, s; P2 at(float lx, float ly) const { return {cx + lx * c - ly * s, cy + lx * s + ly * c}; } };
static Rot mkRot(float cx, float cy, float a) { return {cx, cy, std::cos(a), std::sin(a)}; }

// One tile per training mode. `tt` is that tile's own clock: it only advances while the mode is hovered/clicked,
// so at rest every illustration is a perfectly still pose.
struct ModeArtTex { SDL_Texture* t = nullptr; int pad = 0, w = 0, h = 0; float tw = 0.f, th = 0.f, sc = 0.f; bool premul = false; };
static ModeArtTex gModeArtCache[6];
static void modeArtCacheClear() {
    for (auto& c : gModeArtCache) {
        if (c.t) SDL_DestroyTexture(c.t);
        c = ModeArtTex{};
    }
}
static void modeArtLive(int kind, float x, float y, float w, float h, float tt, float act) {
    static const uint32_t TOP[6] = {0x4FD3EE, 0x3FCB93, 0xF8B53E, 0xF05468, 0x6D74E4, 0xB56FEA};
    static const uint32_t BOT[6] = {0x1C86B1, 0x137A58, 0xC77A14, 0xA8203E, 0x30378F, 0x6A2FB8};
    const float s = SC; const Shape& tile = shapeRR(x, y, w, h, 12 * s);
    shapeGlow(tile, 12 * s, hx(TOP[kind]), .22f + .30f * std::min(act, 1.f), 3 * s);
    sFillV(tile, hx(TOP[kind]), hx(BOT[kind]));
    const Shape* old = gClip; gClip = &tile;
    const float tx0 = x, ty0 = y, tw0 = w;   // tile rect; the artwork is re-centred and scaled down to 90% inside it
    { float cxT = x + w * .5f, cyT = y + h * .5f; h *= .9f; x = cxT - .85f * h; y = cyT - .5f * h; }
    auto X = [&](float u) { return x + u * h; }; auto Y = [&](float v) { return y + v * h; };
    switch (kind) {
    case 0: {   // Instant Sprint: speed lines + keyboard + bolt
        for (int i = 0; i < 4; i++) { float v = .27f + .15f * i, L = (.46f - .05f * i) * (1 + .22f * std::sin(tt * 9 + i * 1.7f)), th = .02f; const P2 sp[3] = {{X(.05f), Y(v - th)}, {X(.05f + L), Y(v)}, {X(.05f), Y(v + th)}}; fillPolyArr(sp, 3, A(WHITE, .85f)); }
        Rot R = mkRot(X(.98f), Y(.5f), -.14f); Shape kb = rrRot(R.cx, R.cy, .92f * h, .56f * h, .07f * h, -.14f);
        sShadow(kb, 0, .035f * h, A(hx(0x0B3550), .35f)); sFillV(kb, A(hx(0xEAF9FF), .45f), A(hx(0xBFEBFF), .2f)); sStroke(kb, 1.8f * s, A(WHITE, .9f));
        int hi = tt > .001f ? (int)(tt * 7.f) % 21 : -1;
        for (int r = 0; r < 3; r++) for (int c = 0; c < 7; c++) { P2 q = R.at((-.36f + c * .12f) * h, (-.17f + r * .17f) * h); sFill(rrRot(q.x, q.y, .095f * h, .1f * h, .025f * h, -.14f), (r * 7 + c) == hi ? hx(0xFFE066) : A(WHITE, .96f)); }
        float pu = std::sin(tt * 7.f), bs = .52f * h * (1 + .07f * pu);
        radial(X(1.22f), Y(.5f), h * .8f, hx(0xFFD23F), .22f + .12f * pu);
        boltPoly(X(1.22f) + .015f * h, Y(.5f) + .02f * h, bs * 1.08f, hx(0xF59E0B)); boltPoly(X(1.22f), Y(.5f), bs, hx(0xFFD23F)); boltPoly(X(1.2f), Y(.47f), bs * .55f, A(hx(0xFFF3A0), .8f));
        break; }
    case 1: {   // Typing Test: stopwatch + keyboard
        float cx = X(.58f), cy = Y(.56f), Rr = .31f * h;
        sFill(rrRot(cx, cy - Rr - .04f * h, .12f * h, .08f * h, .02f * h, 0), hx(0xE6FFF4));
        sFill(rrRot(cx - Rr * .78f, cy - Rr * .78f, .1f * h, .05f * h, .02f * h, -.78f), hx(0xE6FFF4)); sFill(rrRot(cx + Rr * .78f, cy - Rr * .78f, .1f * h, .05f * h, .02f * h, .78f), hx(0xE6FFF4));
        circle(cx, cy, Rr, hx(0xDDF7EB)); circle(cx, cy, Rr * .88f, hx(0x0F6B4D));
        for (int i = 0; i < 12; i++) { float a = i * PI / 6; line(cx + std::cos(a) * Rr * .72f, cy + std::sin(a) * Rr * .72f, cx + std::cos(a) * Rr * .8f, cy + std::sin(a) * Rr * .8f, 1.4f * s, A(WHITE, .8f), false); }
        annulus(cx, cy, Rr * .5f, Rr * .64f, -PI * .82f, -PI * .12f, [&](float a) { return mixc(hx(0x6EE7B7), hx(0xFDE047), clampf((a + PI * .82f) / (PI * .7f), 0, 1)); });
        float na = -PI * .38f + tt * 2.6f; line(cx, cy, cx + std::cos(na) * Rr * .62f, cy + std::sin(na) * Rr * .62f, 2.4f * s, WHITE); circle(cx, cy, Rr * .09f, WHITE);
        Shape kb = rrRot(X(1.3f), Y(.64f), .68f * h, .4f * h, .05f * h, 0); sFillV(kb, A(WHITE, .2f), A(WHITE, .1f)); sStroke(kb, 1.6f * s, A(WHITE, .85f));
        int hi = tt > .001f ? (int)(tt * 6.f) % 15 : -1;
        for (int r = 0; r < 3; r++) for (int c = 0; c < 5; c++) sFill(rrRot(X(1.3f) + (-.26f + c * .13f) * h, Y(.64f) + (-.11f + r * .11f) * h, .09f * h, .075f * h, .02f * h, 0), (r * 5 + c) == hi ? hx(0xFDE047) : A(WHITE, .92f));
        break; }
    case 2: {   // Learn Typing: keys + pointing hand
        for (int c = 0; c < 5; c++) sFill(rrRot(X(.34f + c * .255f), Y(.2f), .2f * h, .15f * h, .04f * h, 0), A(hx(0xFFE2A8), .45f));
        const char* L = "ASDJKL"; int act2 = tt > .001f ? (int)(tt * 3.2f) % 6 : -1;
        for (int c = 0; c < 6; c++) {
            float kx = X(.30f + c * .22f), ky = Y(.5f) + (c == act2 ? .03f * h : 0.f); Shape k = rrRot(kx, ky, .19f * h, .19f * h, .04f * h, 0);
            if (c == act2) shapeGlow(k, 6 * s, hx(0xFFF3C4), .7f);
            sShadow(k, 0, .03f * h, A(hx(0x7A4300), .45f)); sFillV(k, hx(c == act2 ? 0xFFE9A8 : 0xFFD27A), hx(0xE58A12)); sStroke(k, 1.3f * s, A(hx(0x9A5200), .6f));
            text(std::string(1, L[c]), kx, ky, h * .13f, WHITE, 1, 1);
        }
        float bob = std::sin(tt * 6.f) * .02f * h; Col skinT = hx(0xFFE4CC), skinB = hx(0xF2BE92), skinD = A(hx(0xC98B5E), .5f);
        Shape thumb = rrRot(X(.70f), Y(1.04f), .085f * h, .27f * h, .042f * h, .75f), palm = rrRot(X(.98f), Y(1.16f), .36f * h, .34f * h, .11f * h, 0.f);
        Shape pinky = rrRot(X(1.15f), Y(1.04f), .065f * h, .13f * h, .032f * h, .05f), ring = rrRot(X(1.07f), Y(1.0f), .075f * h, .16f * h, .037f * h, .03f);
        Shape mid = rrRot(X(1.0f), Y(.86f) + bob * .8f, .08f * h, .36f * h, .04f * h, 0.f), idx = rrRot(X(.90f), Y(.80f) + bob, .085f * h, .44f * h, .042f * h, -.03f);
        for (const Shape* p : {&thumb, &palm, &pinky, &ring, &mid, &idx}) { sFillV(*p, skinT, skinB); sStroke(*p, 1.1f * s, skinD); }
        break; }
    case 3: {   // Practice for Exam: clipboard + stopwatch
        float scx = X(1.3f), scy = Y(.6f), sR = .24f * h; sFill(rrRot(scx, scy - sR - .03f * h, .09f * h, .06f * h, .015f * h, 0), hx(0xFFC9D0));
        circle(scx, scy, sR, hx(0xFF9FB0)); circle(scx, scy, sR * .82f, hx(0xFFF1F3));
        for (int i = 0; i < 12; i++) { float a = i * PI / 6; line(scx + std::cos(a) * sR * .62f, scy + std::sin(a) * sR * .62f, scx + std::cos(a) * sR * .74f, scy + std::sin(a) * sR * .74f, 1.2f * s, hx(0xB4455A), false); }
        float ha = -.9f + tt * 3.f; line(scx, scy, scx + std::cos(ha) * sR * .62f, scy + std::sin(ha) * sR * .62f, 2.f * s, hx(0xD62048)); circle(scx, scy, sR * .09f, hx(0xD62048));
        float cb = -.08f; Rot R = mkRot(X(.66f), Y(.6f), cb);
        Shape board = rrRot(X(.66f), Y(.56f), .7f * h, .9f * h, .06f * h, cb); sShadow(board, 0, .035f * h, A(hx(0x400010), .4f)); sFillV(board, hx(0x7A3A44), hx(0x4A1F28)); sStroke(board, 1.2f * s, A(WHITE, .25f));
        sFill(rrRot(R.cx, R.cy, .6f * h, .76f * h, .03f * h, cb), hx(0xFAFAFB));
        for (int j = 0; j < 3; j++) {
            float ly = (-.22f + .2f * j) * h, pop = 1.f + .3f * std::max(0.f, std::sin(tt * 4.f - j * 1.3f)), k = .05f * h * pop;
            P2 a = R.at(-.2f * h - k * .8f, ly), b = R.at(-.2f * h, ly + k * .8f), c2 = R.at(-.2f * h + k * 1.6f, ly - k * 1.1f);
            line(a.x, a.y, b.x, b.y, 2.f * s, hx(0x16A34A)); line(b.x, b.y, c2.x, c2.y, 2.f * s, hx(0x16A34A));
            P2 g0 = R.at(-.06f * h, ly), g1 = R.at(.2f * h, ly); line(g0.x, g0.y, g1.x, g1.y, 1.8f * s, A(hx(0x94A3B8), .8f), false);
        }
        P2 bq = R.at(-.2f * h, .26f * h); sStroke(rrRot(bq.x, bq.y, .06f * h, .06f * h, .012f * h, cb), 1.2f * s, hx(0x94A3B8));
        P2 ap = R.at(.1f * h, .26f * h); text("A+", ap.x, ap.y, h * .15f, hx(0xE11D48), 0, 1);
        sFill(rrRot(R.at(0, -.4f * h).x, R.at(0, -.4f * h).y, .26f * h, .1f * h, .03f * h, cb), hx(0xCBD5E1)); P2 hp = R.at(0, -.4f * h); circle(hp.x, hp.y, .018f * h, hx(0x64748B));
        break; }
    case 4: {   // Custom Typing Test: open book + pencil + gear
        Shape lp = rrRot(X(.62f), Y(.56f), .62f * h, .74f * h, .04f * h, -.05f), rp = rrRot(X(1.1f), Y(.56f), .62f * h, .74f * h, .04f * h, .05f);
        sShadow(lp, 0, .035f * h, A(hx(0x1A1F70), .4f)); sShadow(rp, 0, .035f * h, A(hx(0x1A1F70), .4f)); sFillV(lp, WHITE, hx(0xDDE0FF)); sFillV(rp, WHITE, hx(0xDDE0FF)); sStroke(lp, 1.2f * s, A(hx(0x2B3190), .35f)); sStroke(rp, 1.2f * s, A(hx(0x2B3190), .35f));
        line(X(.86f), Y(.2f), X(.86f), Y(.92f), 1.6f * s, A(hx(0x6A6FE0), .45f), false);
        Col rb = hx(0x3B6FE0);
        const P2 r1[4] = {{X(.42f), Y(.17f)}, {X(.46f), Y(.17f)}, {X(.46f), Y(.31f)}, {X(.42f), Y(.36f)}};
        const P2 r2[4] = {{X(.46f), Y(.17f)}, {X(.5f), Y(.17f)}, {X(.5f), Y(.36f)}, {X(.46f), Y(.31f)}};
        fillPolyArr(r1, 4, rb); fillPolyArr(r2, 4, rb);
        float ox = std::sin(tt * 4.f) * .03f * h, oy = std::cos(tt * 6.f) * .015f * h; Rot pr = mkRot(X(.64f) + ox, Y(.54f) + oy, .75f);
        line(X(.44f), Y(.72f), X(.44f + .1f + .04f * std::sin(tt * 4.f)), Y(.72f), 1.8f * s, A(hx(0x4F5FE0), .8f), false);
        sFill(rrRot(pr.cx, pr.cy, .09f * h, .4f * h, .02f * h, .75f), hx(0x4F5FE0));
        { const P2 triP[3] = {pr.at(-.045f * h, .2f * h), pr.at(.045f * h, .2f * h), pr.at(0, .31f * h)}; fillPolyArr(triP, 3, hx(0xF8E1C0)); P2 e = pr.at(0, -.2f * h); sFill(rrRot(e.x, e.y, .09f * h, .05f * h, .015f * h, .75f), hx(0xF9A8C0)); }
        float gx = X(1.12f), gy = Y(.55f), gR = .17f * h, rot = tt * 1.2f;
        for (int i = 0; i < 8; i++) { float a = rot + i * PI / 4; sFill(rrRot(gx + std::cos(a) * gR * .95f, gy + std::sin(a) * gR * .95f, .08f * h, .1f * h, .02f * h, a + PI / 2), hx(0x353AA5)); }
        circle(gx, gy, gR * .88f, hx(0x353AA5)); circle(gx, gy, gR * .46f, hx(0xEEF0FF)); circle(gx, gy, gR * .24f, hx(0x353AA5));
        break; }
    case 5: {   // Typing Game: lavender gamepad + floating keycaps + sparkles
        float cx = X(.85f), cy = Y(.64f); Col b0 = hx(0xE3D6FF), b1 = hx(0xA487EE), dk = hx(0x5B3FA8), dk2 = hx(0x3E2A7E), sh0 = A(hx(0x2A0F66), .4f), rim = A(hx(0x6B3FC8), .45f);
        Shape gl = rrRot(cx - .37f * h, cy + .22f * h, .27f * h, .36f * h, .12f * h, .28f), gr = rrRot(cx + .37f * h, cy + .22f * h, .27f * h, .36f * h, .12f * h, -.28f);
        sShadow(gl, 0, .03f * h, sh0); sShadow(gr, 0, .03f * h, sh0); sFillV(gl, b0, b1); sFillV(gr, b0, b1); sStroke(gl, 1.2f * s, rim); sStroke(gr, 1.2f * s, rim);
        Shape body = rrRot(cx, cy, 1.0f * h, .5f * h, .23f * h, 0); sShadow(body, 0, .04f * h, sh0); sFillV(body, b0, b1); sStroke(body, 1.4f * s, rim);
        sFill(rrRot(cx, cy - .17f * h, .78f * h, .05f * h, .025f * h, 0), A(WHITE, .35f));
        float dx0 = cx - .31f * h, dy0 = cy - .01f * h;   // D-pad
        sFill(rrRot(dx0, dy0, .17f * h, .055f * h, .015f * h, 0), dk); sFill(rrRot(dx0, dy0, .055f * h, .17f * h, .015f * h, 0), dk);
        const uint32_t bc[4] = {0x34D399, 0xFBBF24, 0xF43F5E, 0x60A5FA}; const float bdx[4] = {0, .07f, 0, -.07f}, bdy[4] = {-.07f, 0, .07f, 0};
        for (int i = 0; i < 4; i++) { float bxp = cx + .31f * h + bdx[i] * h, byp = cy - .01f * h + bdy[i] * h; circle(bxp, byp, .036f * h, hx(bc[i])); circle(bxp - .01f * h, byp - .01f * h, .012f * h, A(WHITE, .5f)); }
        for (int i = 0; i < 2; i++) { float sxp = cx + (i ? .13f : -.13f) * h, syp = cy + .12f * h; circle(sxp, syp, .075f * h, dk); circle(sxp, syp, .05f * h, dk2); circle(sxp - .012f * h, syp - .012f * h, .018f * h, A(WHITE, .35f)); }
        sFill(rrRot(cx, cy - .08f * h, .22f * h, .06f * h, .02f * h, 0), dk);
        const char* KL = "SADLB"; const float kx[5] = {.85f, .42f, 1.28f, 1.5f, .28f}, ky[5] = {.13f, .3f, .26f, .58f, .8f}, ka[5] = {0, -.35f, .35f, .5f, -.4f};
        for (int i = 0; i < 5; i++) {
            float bobv = std::sin(tt * 3.f + i * 1.3f) * .02f * h; Shape k = rrRot(X(kx[i]), Y(ky[i]) + bobv, .2f * h, .2f * h, .045f * h, ka[i]);
            sShadow(k, 0, .03f * h, sh0); sFillV(k, WHITE, hx(0xD7C8FF)); sStroke(k, 1.2f * s, A(hx(0x6B3FC8), .35f)); text(std::string(1, KL[i]), X(kx[i]), Y(ky[i]) + bobv, h * .13f, hx(0x6B2FB8), 1, 1);
        }
        const float sxs[3] = {1.38f, .2f, .92f}, sys[3] = {.16f, .5f, .94f};
        for (int i = 0; i < 3; i++) sparkle(X(sxs[i]), Y(sys[i]), (.07f + .02f * std::sin(tt * 5.f + i)) * h * 1.3f, hx(0xFFD23F));
        break; }
    }
    gClip = old;
    shapeStroke(tile, 2.6f * s, solidFn(A(mixc(hx(BOT[kind]), hx(0x0B1020), .5f), .9f)));   // darker bezel rim
    gClip = &tile; fillRect(tx0 + 8 * s, ty0 + 3.2f * s, tw0 - 16 * s, 1.2f * s, A(WHITE, .3f)); gClip = old;
}
static void modeArt(int kind, float x, float y, float w, float h, float tt, float act) {
    if (kind < 0 || kind >= 6 || gA < .003f) return;
    if (!gCardCacheOK || tt > .001f || act > .001f || gClip) { modeArtLive(kind, x, y, w, h, tt, act); return; }
    ModeArtTex& c = gModeArtCache[kind];
    int pad = (int)std::ceil(18.f * SC);
    int cw = (int)std::ceil(w) + 2 * pad, ch = (int)std::ceil(h) + 2 * pad;
    if (cw <= 0 || ch <= 0 || cw > 2048 || ch > 2048) { modeArtLive(kind, x, y, w, h, tt, act); return; }
    if (!c.t || c.w != cw || c.h != ch || c.sc != SC || std::fabs(c.tw - w) > 0.2f || std::fabs(c.th - h) > 0.2f) {
        if (c.t) { SDL_DestroyTexture(c.t); c.t = nullptr; }
        c.t = SDL_CreateTexture(REN, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, cw, ch);
        if (!c.t) { modeArtLive(kind, x, y, w, h, tt, act); return; }
        c.premul = SDL_SetTextureBlendMode(c.t, SDL_ComposeCustomBlendMode(SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD, SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD));
        if (!c.premul) SDL_SetTextureBlendMode(c.t, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(c.t, SDL_SCALEMODE_NEAREST);
        flushGeom();
        SDL_Rect prevClip{}; bool hadClip = SDL_RenderClipEnabled(REN);
        if (hadClip) SDL_GetRenderClipRect(REN, &prevClip);
        if (!SDL_SetRenderTarget(REN, c.t)) {
            SDL_DestroyTexture(c.t); c.t = nullptr;
            if (hadClip) SDL_SetRenderClipRect(REN, &prevClip);
            modeArtLive(kind, x, y, w, h, tt, act);
            return;
        }
        SDL_SetRenderClipRect(REN, nullptr);
        SDL_SetRenderDrawColor(REN, 0, 0, 0, 0); SDL_RenderClear(REN);
        float oldA = gA; gA = 1.f;
        modeArtLive(kind, (float)pad, (float)pad, w, h, 0.f, 0.f);
        flushGeom();
        gA = oldA;
        SDL_SetRenderTarget(REN, nullptr);
        if (hadClip) SDL_SetRenderClipRect(REN, &prevClip);
        c.pad = pad; c.w = cw; c.h = ch; c.tw = w; c.th = h; c.sc = SC;
    }
    flushGeom();
    Uint8 a = (Uint8)(clampf(gA, 0, 1) * 255.f + .5f);
    SDL_SetTextureAlphaMod(c.t, a);
    SDL_SetTextureColorMod(c.t, c.premul ? a : 255, c.premul ? a : 255, c.premul ? a : 255);
    SDL_FRect d{std::roundf(x - (float)c.pad), std::roundf(y - (float)c.pad), (float)c.w, (float)c.h};
    SDL_RenderTexture(REN, c.t, nullptr, &d);
}

// ---- minimal action cards (animate only when hovered / clicked) ----
static void createCard(float x, float y, float w, float h, float tt, float hv, float act) {
    const float s = SC; const Shape& sh = shapeRR(x, y, w, h, 14 * s); CardStyle st;
    st.top = hx(0x473007, .96f); st.bot = hx(0x181003, .98f); st.border = hx(0xFACC15, .74f); st.hot = hx(0xFEF08A, .95f); st.ambient = hx(0xFACC15); st.ambK = .12f * hv; st.bw = 1.5f; st.gloss = .06f; st.hairline = false;
    drawCard(sh, st, hv, hv > .02f ? std::fmod(gT * 1.2f, 1.f) : 0.f);
    const Shape* old = gClip; gClip = &sh;
    float cx = x + w / 2, cy = y + h * .34f, R = std::min(w * .17f, h * .23f); Col dk = hx(0xFDE68A);
    if (act > .02f) for (int k = 0; k < 2; k++) { float p = std::fmod(tt * .8f + k * .5f, 1.f); ringC(cx, cy, R * (1.05f + .9f * p), 1.3f * s, A(dk, .35f * (1 - p) * std::min(act, 1.f))); }
    circle(cx, cy, R, A(hx(0x38BDF8), .30f)); ringC(cx, cy, R, 2.2f * s, hx(0x7DD3FC));
    float rx = R * (.45f + .3f * (.5f + .5f * std::sin(tt * 2.2f - 1.5708f)));
    static std::vector<P2> e; e.clear(); for (int i = 0; i <= 28; i++) { float a = i * 2 * PI / 28; e.push_back({cx + rx * std::cos(a), cy + R * std::sin(a)}); }
    polyline(e, 1.4f * s, A(hx(0xA7F3D0), .9f)); line(cx - R, cy, cx + R, cy, 1.4f * s, A(hx(0xFDE68A), .9f), false);
    for (float lat : {-.5f, .5f}) { float hw = std::sqrt(1 - lat * lat) * R; line(cx - hw, cy + lat * R, cx + hw, cy + lat * R, 1.2f * s, A(hx(0xFDBA74), .8f), false); }
    float br = R * .46f, bx = cx + R * .84f, by = cy + R * .8f, ang = 0.0f;
    circle(bx, by, br + 2.4f * s, hx(0xFACC15)); circle(bx, by, br, hx(0x22C55E));
    for (int k = 0; k < 2; k++) { float a = ang + k * PI / 2; line(bx - std::cos(a) * br * .55f, by - std::sin(a) * br * .55f, bx + std::cos(a) * br * .55f, by + std::sin(a) * br * .55f, 2.2f * s, WHITE); }
    gClip = old;
    text("Online Test", x + w / 2, y + h - 24 * s, FS(15.f), hx(0xFEF3C7), 0, 1, w - 10 * s);
}
static void miniFlag(float px, float py, float cs, float tt) {
    for (int c = 0; c < 3; c++) for (int r = 0; r < 2; r++) {
        float w0 = 1.6f * SC * std::sin(tt * 6.f + c * .9f) * (c + 1) / 3.f, w1 = 1.6f * SC * std::sin(tt * 6.f + (c + 1) * .9f) * (c + 2) / 3.f; Col col = ((c + r) % 2) ? hx(0x111827) : WHITE;
        const P2 q[4] = {{px + c * cs, py + r * cs + w0}, {px + (c + 1) * cs, py + r * cs + w1}, {px + (c + 1) * cs, py + (r + 1) * cs + w1}, {px + c * cs, py + (r + 1) * cs + w0}};
        fillPolyArr(q, 4, col);
    }
}
static void raceCard(float x, float y, float w, float h, float tt, float hv, float act) {
    (void)act; const float s = SC; const Shape& sh = shapeRR(x, y, w, h, 14 * s); CardStyle st;
    st.top = hx(0x4B1620, .96f); st.bot = hx(0x19070B, .98f); st.border = hx(0xFB7185, .74f); st.hot = hx(0xFDBA74, .95f); st.ambient = hx(0xFB7185); st.ambK = .12f * hv; st.bw = 1.5f; st.gloss = .06f; st.hairline = false;
    drawCard(sh, st, hv, hv > .02f ? std::fmod(gT * 1.2f + .5f, 1.f) : 0.f);
    const Shape* old = gClip; gClip = &sh;
    float ry = y + h * .48f, rx0 = x + 12 * s, rx1 = x + w - 12 * s; float flagX = x + w - 24 * s;
    fillRR(rx0, ry, rx1 - rx0, 5 * s, 2.5f * s, A(hx(0xCBD5E1), .65f));
    float off = std::fmod(tt * 40.f * s, 12 * s);
    for (float dx = -off; dx < rx1 - rx0 - 8 * s; dx += 12 * s) { float a = rx0 + 4 * s + std::max(dx, 0.f), b = rx0 + 4 * s + dx + 6 * s; if (b > a && b < rx1 - 4 * s) line(a, ry + 2.5f * s, b, ry + 2.5f * s, 1.1f * s, hx(0xFDE047, .9f), false); }
    float p = std::fmod(tt * .34f, 1.f), carW = 24 * s, carH = 9.5f * s, cx = lerpf(rx0 + 2 * s, flagX - carW - 6 * s, p), al = p > .88f ? (1 - p) / .12f : 1.f, cy = ry - carH + 3 * s;
    fillRRGrad(cx, cy + 3 * s, carW, carH - 3 * s, 4 * s, A(hx(0xFB7185), al), A(hx(0xE11D48), al)); fillRRGrad(cx + carW * .22f, cy, carW * .5f, carH * .55f, 3.5f * s, A(hx(0xFDA4AF), al), A(hx(0xFB7185), al));
    fillRR(cx + carW * .3f, cy + 1.6f * s, carW * .34f, carH * .32f, 1.6f * s, A(hx(0x7DD3FC), .95f * al));
    for (int k = 0; k < 2; k++) { float wx = cx + carW * (k ? .76f : .24f), wy = cy + carH + .5f * s; circle(wx, wy, 2.7f * s, A(hx(0x111827), al)); float a = tt * 16.f; line(wx - std::cos(a) * 2 * s, wy - std::sin(a) * 2 * s, wx + std::cos(a) * 2 * s, wy + std::sin(a) * 2 * s, 1.f * s, A(WHITE, .8f * al), false); }
    line(flagX, ry + 5 * s, flagX, ry - 21 * s, 1.6f * s, hx(0xFFF7ED)); miniFlag(flagX, ry - 21 * s, 4.4f * s, tt);
    gClip = old;
    text("Typing Race", x + w / 2, y + h - 35 * s, FS(15.f), WHITE, 0, 1, w - 10 * s); text("Arena", x + w / 2, y + h - 14 * s, FS(15.f), WHITE, 0, 1, w - 10 * s);
}

// ---- calm glass cards + minimal outline icons (target dashboard look) ----
static void tintCard(float x, float y, float w, float h, float r, Col top, Col bot, Col border) {
    const Shape& sh = shapeRR(x, y, w, h, r); CardStyle st;
    st.top = top; st.bot = bot; st.border = border; st.hot = border; st.ambient = hx(0, 0); st.ambK = 0.f; st.gloss = .05f; st.hairline = false;
    drawCard(sh, st, 0.f, 0.0f);
}
static void statGlass(float x, float y, float w, float h, float r, float hvv) {   // STREAK / TOTAL HOURS / TESTS base
    const Shape& sh = shapeRR(x, y, w, h, r); CardStyle st;
    st.top = hx(0x121B32, .95f); st.bot = hx(0x090F1E, .97f); st.border = hx(0x526EA6, .52f); st.hot = hx(0x93C5FD, .72f);
    st.ambient = hx(0, 0); st.ambK = 0.f; st.bw = 1.35f; st.gloss = .06f; st.hairline = false;
    drawCard(sh, st, hvv, 0.f);
}
static void iconFlame(float cx, float cy, float u, Col c) {
    static std::vector<P2> outerN, innerN, tmp; static bool init = false;   // symmetric teardrop built once, transformed into a reused scratch buffer
    if (!init) {
        init = true; const int N = 20;
        auto build = [&](std::vector<P2>& out, float k, float oy) {
            auto hw = [&](float v) { return .62f * std::sin(PI * std::pow(v, 1.5f)); };
            out.clear();
            for (int i = 0; i <= N; i++) { float v = (float)i / N; out.push_back({hw(v) * k, (-1.f + 2.f * v) * k + oy}); }
            for (int i = N - 1; i >= 1; i--) { float v = (float)i / N; out.push_back({-hw(v) * k, (-1.f + 2.f * v) * k + oy}); }
        };
        build(outerN, 1.f, 0.f); build(innerN, .5f, .42f);
    }
    tmp.clear(); for (const P2& q : outerN) tmp.push_back({cx + q.x * u, cy + q.y * u});
    fillPoly(tmp, A(c, .22f)); tmp.push_back(tmp.front()); polyline(tmp, 1.8f * SC, c);
    tmp.clear(); for (const P2& q : innerN) tmp.push_back({cx + q.x * u, cy + q.y * u});
    fillPoly(tmp, hx(0xFDE68A));
}
static void iconClock(float cx, float cy, float u, Col c) {
    const float s = SC; ringC(cx, cy, u, 1.8f * s, c);
    line(cx, cy, cx, cy - u * .55f, 1.6f * s, c); line(cx, cy, cx + u * .42f, cy + u * .26f, 1.6f * s, c);
}
static void iconChecklist(float cx, float cy, float u, Col c) {
    const float s = SC;
    for (int i = 0; i < 3; i++) {
        float ry = cy + (i - 1) * u * .72f, bx = cx - u * .95f;
        strokeRR(bx, ry - u * .17f, u * .34f, u * .34f, 1.6f * s, 1.3f * s, c);
        line(cx - u * .38f, ry, cx + u, ry, 1.5f * s, c);
    }
}

// ---- hero badges (streak / hours): large, redesigned ----
[[maybe_unused]] static void streakBadge(int n, float cx, float cy, float R, float t) {
    const float s = SC; radial(cx, cy, R * 2.3f, hx(0xFB7185), .32f);
    circle(cx, cy, R, A(hx(0x3B0213), .35f)); ringC(cx, cy, R, 2.4f * s, A(WHITE, .28f));
    int target = n < 7 ? 7 : n < 14 ? 14 : n < 30 ? 30 : 100; float frac = clampf((float)n / target, 0, 1);
    if (frac > .01f) {
        annulus(cx, cy, R - 1.3f * s, R + 1.3f * s, -PI / 2, -PI / 2 + frac * 2 * PI, [&](float a) { return mixc(hx(0xFDE68A), WHITE, clampf((a + PI / 2) / std::max(frac * 2 * PI, .01f), 0, 1)); });
        float ea = -PI / 2 + frac * 2 * PI; radial(cx + std::cos(ea) * R, cy + std::sin(ea) * R, R * .35f, WHITE, .55f); circle(cx + std::cos(ea) * R, cy + std::sin(ea) * R, 2.4f * s, WHITE);
    }
    streakIcon(n, cx, cy + R * .06f, R * .52f, t);
}
[[maybe_unused]] static void hoursDial(float cx, float cy, float R, float t, float frac) {
    const float s = SC; radial(cx, cy, R * 2.4f, hx(0xBEF264), .26f + .08f * std::sin(t * 2));
    circle(cx, cy, R, A(hx(0x1A2E05), .38f)); ringC(cx, cy, R, 2.4f * s, A(WHITE, .25f));
    annulus(cx, cy, R - 1.5f * s, R + 1.5f * s, -PI / 2, -PI / 2 + frac * 2 * PI, [&](float a) { return mixc(hx(0xECFCCB), WHITE, clampf((a + PI / 2) / (frac * 2 * PI), 0, 1)); });
    for (int i = 0; i < 60; i++) { float a = i * PI / 30 - PI / 2, maj = i % 5 == 0; line(cx + std::cos(a) * R * (maj ? .72f : .8f), cy + std::sin(a) * R * (maj ? .72f : .8f), cx + std::cos(a) * R * .88f, cy + std::sin(a) * R * .88f, maj ? 1.5f * s : 1.f * s, A(WHITE, maj ? .85f : .4f), false); }
    float sa = t * 1.3f; annulus(cx, cy, R * .3f, R * .66f, sa, sa + 1.4f, [&](float a) { return A(hx(0xF7FEE7), (a - sa) / 1.4f * .28f); });
    float as = t * 2.4f - PI / 2, am = t * .4f - PI / 2, ah = t * .035f - PI / 2, lw = std::max(1.6f, .06f * R);
    line(cx, cy, cx + std::cos(ah) * R * .34f, cy + std::sin(ah) * R * .34f, lw * 1.5f, WHITE); line(cx, cy, cx + std::cos(am) * R * .52f, cy + std::sin(am) * R * .52f, lw * 1.1f, WHITE);
    line(cx, cy, cx + std::cos(as) * R * .66f, cy + std::sin(as) * R * .66f, lw * .75f, hx(0xFDE047)); circle(cx, cy, R * .08f, hx(0xFDE047));
    float oa = t * .9f; float px = cx + std::cos(oa) * R * 1.22f, py = cy + std::sin(oa) * R * 1.22f; radial(px, py, R * .5f, WHITE, .4f); circle(px, py, 2.2f * s, WHITE);
}


// ============================================================================
//  Unified Live Telemetry & Keymap Deck Adapters (zero hard-coded fake data)
// ============================================================================
static const float WIDE_FLEX[4] = {1.f, 1.35f, 1.65f, 1.95f};
struct Stats { float wpm = 0, peak = 0, ks = 0, kpm = 0, clean = 0, acc = 0, gross = 0, cons = 0, err = 0; };
static const char* SUBTITLE[2] = {"English typing velocity, rhythm & keymap diagnostics", "Hindi typing velocity, rhythm & keymap diagnostics"};
static const float CURVE_X[8] = {0, 85, 170, 255, 340, 425, 510, 600};

static std::vector<TypingBackend::PracticeDay> DAYS;
static const char* MONTHS[12] = {"JAN","FEB","MAR","APR","MAY","JUN","JUL","AUG","SEP","OCT","NOV","DEC"};
static void buildLayouts() {
    TypingBackend::loadAllPersistent();
}
static void buildCalendar() {
    DAYS = TypingBackend::buildCalendar50();
}
static int trailingStreak() {
    int s = 0;
    for (int i = (int)DAYS.size() - 1; i >= 0 && DAYS[i].done; i--) s++;
    return s;
}

// ============================================================================
//  UI state
// ============================================================================
enum {
    ID_PROFILE = 95, ID_PROFILE_BTN = 96,
    ID_MODE = 100, ID_SOLID = 120, ID_LANG = 130, ID_RANGE = 140, ID_SHIFTBTN = 150, ID_VIEWALL = 160, ID_HOURS = 161,
    ID_TESTS = 162, ID_RECALL = 163, ID_REVIEW = 170, ID_NAV_TAB = 180, ID_BAR = 200,
    ID_CALCLOSE = 250, ID_CALBLOCK = 251, ID_CAL_BACKDROP = 252, ID_CAL = 300, ID_KEY = 1000
};
struct Hit { SDL_FRect r; int id; };
static std::vector<Hit> hits;
static float gHitClipTop = -1e9f, gHitClipBot = 1e9f;
static void addHit(int id, float x, float y, float w, float h) {
    float y0 = std::max(y, gHitClipTop), y1 = std::min(y + h, gHitClipBot);
    if (y1 <= y0 || w <= 0.f) return;
    hits.push_back({{x, y0, w, y1 - y0}, id});
}
static int topHit(float mx, float my) {
    for (int i = (int)hits.size() - 1; i >= 0; --i) { const SDL_FRect& r = hits[i].r; if (mx >= r.x && mx < r.x + r.w && my >= r.y && my < r.y + r.h) return hits[i].id; }
    return -1;
}
static float mx = -9999, my = -9999; static bool mouseDown = false;
static int hoverId = -1, prevHover = -1, pressedId = -1;
static std::unordered_map<int, float> hovA;
// Drop any half-finished touch/drag when an Android display-mode transition
// gates input; the matching finger-up may be discarded while we wait for the
// new orientation, so stale pressed/drag state must not leak into the next screen.
static void resetHudPointerState() {
    mx = my = -9999.f;
    mouseDown = false;
    hoverId = prevHover = pressedId = -1;
    gPhoneDragging = false;
    gPhoneDragMoved = false;
    gPhoneDragVel = 0.f;
    gPhoneLastMoveNs = 0;
    for (float& v : gPhoneScrollVel) v = 0.f;
}
static float hv(int id) { return hovA[id]; }

static int  lang = 0, range = 0;
static bool shiftOn = false, calOpenT = false;
static float langPos = 0, rangePos = 0, shiftAnim = 0, calOpen = 0;
static Stats cur;
static float curY[8] = {88,88,88,88,88,88,88,88};
static float accCurveY[8] = {88,88,88,88,88,88,88,88};
static TypingBackend::HomeStats gLiveHS;
static bool  gLiveHSDirty = true, gWasFullscreen = false;
static int   gLiveHSLang = -1, gLiveHSRange = -1;
static size_t gLiveHSRecCount = (size_t)-1;
static float gLiveHSTimer = 0.f;
static float barAnimClock = 0, curveClock = 0;
static int   inspId = ID_KEY + 2 * 20 + 4;
static float iAcc = 0, iWpm = 0, iErr = 0;
struct ModeDef { const char* title; const char* sub; uint32_t titleCol; uint32_t glow; };
static const ModeDef MODES[6] = {
    {"Instant Sprint", "Jump straight into fast typing", 0x0E7490, 0x38D6F5}, {"Typing Test", "Standard speed benchmark", 0x047857, 0x34D399},
    {"Learn Typing", "Row-wise muscle memory", 0xB45309, 0xFBBF24},           {"Practice for Exam", "Strict exam simulation", 0xBE123C, 0xFB7185},
    {"Custom Typing Test", "Practice your own text", 0x4338CA, 0x818CF8},    {"Typing Game", "Reflex & burst arcade", 0x7E22CE, 0xC084FC}};
static float modeAct[6] = {}, modeT[6] = {}, modeClick[6] = {}, dualAct[2] = {}, dualT[2] = {}, dualClick[2] = {};   // icons animate only when active
static SDL_Texture* gamePanelTex = nullptr; static int gamePanelW = 0, gamePanelH = 0;
static SDL_FRect gamePanelRect{0, 0, 0, 0};
static SDL_Texture* midPanelTex = nullptr; static int midPanelW = 0, midPanelH = 0;
static SDL_FRect midPanelRect{0, 0, 0, 0};
static SDL_Texture* rightPanelTex = nullptr; static int rightPanelW = 0, rightPanelH = 0;
static SDL_FRect rightPanelRect{0, 0, 0, 0};
static bool gReviewEmbedded = false, gReviewPtrCaptured = false;
static int gReviewPx = 0, gReviewPy = 0, gReviewPw = 0, gReviewPh = 0;
// Compute the embedded Review panel pixel rect inside the unified mid+right game panel area.
static void hudReviewPanelGeom(int fw, int fh, int& px, int& py, int& pw, int& ph) {
    float w = std::max(1, fw), h = std::max(1, fh);
    float s = clampf(std::min(w / 1280.f, h / 720.f), 0.45f, 4.f);
    float padX = 20 * s, padY = 14 * s, gap = 18 * s;
    float fr = (w - 2 * padX - 2 * gap) / 3.f;
    const bool compactW = (w < 1200.f);
    float w1 = fr * .72f, w2 = fr * (compactW ? 1.29f : 1.33f), w3 = fr * (compactW ? .99f : .95f);
    float x1 = padX, x2 = x1 + w1 + gap, x3 = x2 + w2 + gap, y0 = padY, Hc = h - 2 * padY;
    float gx = x2, gy = y0, gw = (x3 + w3) - x2, gh = Hc;
    px = (int)std::lround(gx + 2 * s);
    py = (int)std::lround(gy + 2 * s);
    pw = std::max(64, (int)std::lround(gw - 4 * s));
    ph = std::max(64, (int)std::lround(gh - 4 * s));
}
static void closeEmbeddedReview() {
    if (gReviewEmbedded && ReviewPage::Embed::isOpen()) ReviewPage::Embed::close();
    gReviewEmbedded = false;
    gReviewPtrCaptured = false;
}
static bool gamePanelOpen() { return TypingArcade::Embed::isOpen() || LearnTyping::Embed::isOpen() || TestHistoryPage::Embed::isOpen() || CustomTypingConfig::isOpen(); }
static void closeActivePanel() {
    if (TypingArcade::Embed::isOpen()) TypingArcade::Embed::close();
    if (LearnTyping::Embed::isOpen()) LearnTyping::Embed::close();
    if (TestHistoryPage::Embed::isOpen()) TestHistoryPage::Embed::close();
    if (ProfilePage::Embed::isOpen()) ProfilePage::Embed::close();
    if (ExamConfig::Embed::isOpen()) ExamConfig::Embed::close();
    if (TypingTestSetup::isOpen()) TypingTestSetup::close();
    if (CustomTypingConfig::isOpen()) CustomTypingConfig::close();
    if (OnlineTestHub::isFullscreenOpen()) OnlineTestHub::close();
    closeEmbeddedReview();
}

template <typename DrawFn>
static void drawRoundedTargetPanel(SDL_Texture*& tex, int& tw, int& th, const SDL_FRect& rect,
                                   Col border, float s, DrawFn drawFn, float slideX = 0.f, float slideA = 1.f) {
    float gx = rect.x + slideX, gy = rect.y, gw = rect.w, gh = rect.h;
    float r = 16 * s, inset = 2 * s;
    const float prevA = gA;
    gA = prevA * slideA;
    const Shape& outerSh = shapeRR(gx, gy, gw, gh, r);
    shapeGlow(outerSh, 22 * s, hx(0x000000), .52f, 6 * s);
    flushGeom();
    int pw = std::max(64, (int)std::lround(gw - 2 * inset));
    int ph = std::max(64, (int)std::lround(gh - 2 * inset));
    if (!tex || tw != pw || th != ph) {
        if (tex) SDL_DestroyTexture(tex);
        tex = SDL_CreateTexture(REN, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, pw, ph);
        tw = pw; th = ph;
        if (tex) SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    }
    if (!tex) { gA = prevA; return; }
    if (!SDL_SetRenderTarget(REN, tex)) { gA = prevA; return; }
    SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
    SDL_SetRenderClipRect(REN, nullptr);
    SDL_SetRenderScale(REN, 1.f, 1.f);
    SDL_SetRenderDrawColor(REN, 8, 10, 28, 255);
    SDL_RenderClear(REN);
    bool keepOpen = drawFn(pw, ph);
    SDL_SetRenderTarget(REN, nullptr);
    SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
    SDL_SetRenderClipRect(REN, nullptr);
    SDL_SetRenderScale(REN, 1.f, 1.f);
    if (keepOpen) {
        float ix = std::round(gx + inset), iy = std::round(gy + inset);
        float iw = (float)pw, ih = (float)ph;
        const Shape& innerSh = shapeRR(ix, iy, iw, ih, std::max(2.f, r - inset));
        drawTexturedShape(tex, innerSh, ix, iy, iw, ih, gA);
        sStroke(outerSh, 1.6f * s, border);
        flushGeom();
    }
    gA = prevA;
}
static void showToast(const std::string&) {}   // transient HUD toast overlays are intentionally disabled
static void resetInspect() { inspId = ID_KEY + 2 * 20 + 4; }

static void openEmbeddedReview(const TypingBackend::SessionResult& sr) {
    int fw = 1280, fh = 720;
    SDL_GetRenderOutputSize(REN, &fw, &fh);
    int px = 0, py = 0, pw = 0, ph = 0;
    hudReviewPanelGeom(fw, fh, px, py, pw, ph);
    ReviewPage::Embed::open(WIN, REN, pw, ph, sr, true, true, px, py);
    gReviewEmbedded = true;
    gReviewPtrCaptured = false;
    gReviewPx = px; gReviewPy = py; gReviewPw = pw; gReviewPh = ph;
}

static void openReviewById(uint64_t sid) {
    const TypingBackend::SessionResult* sr = TypingBackend::findSessionById(sid);
    if (!sr) {
        showToast("Session details unavailable");
        return;
    }
    closeActivePanel();
    calOpenT = false;
    if (isPhoneUi()) {
        int fw = 1280, fh = 720;
        SDL_GetRenderOutputSize(REN, &fw, &fh);
        ReviewPage::Embed::open(WIN, REN, fw, fh, *sr, true, false);
        gReviewEmbedded = false;
        gReviewPtrCaptured = false;
    } else {
        openEmbeddedReview(*sr);
    }
}

static void activate(int id) {
    if (id >= ID_NAV_TAB && id < ID_NAV_TAB + 3) {
        gPhoneTab = id - ID_NAV_TAB;
        gPhoneScrollVel[gPhoneTab] = 0.f;
        gPhoneDragging = false; gPhoneDragMoved = false;
        calOpenT = false;
        return;
    }
    if (id == ID_CAL_BACKDROP) {
        calOpenT = false;
        return;
    }
    if (gReviewEmbedded && ReviewPage::Embed::isOpen()) closeEmbeddedReview();
    const bool phone = isPhoneUi();
    if (id == ID_PROFILE || id == ID_PROFILE_BTN) {
        if (TypingArcade::Embed::isOpen()) TypingArcade::Embed::close();
        if (LearnTyping::Embed::isOpen()) LearnTyping::Embed::close();
        if (TestHistoryPage::Embed::isOpen()) TestHistoryPage::Embed::close();
        if (ExamConfig::Embed::isOpen()) ExamConfig::Embed::close();
        if (TypingTestSetup::isOpen()) TypingTestSetup::close();
        if (CustomTypingConfig::isOpen()) CustomTypingConfig::close();
        if (OnlineTestHub::isFullscreenOpen()) OnlineTestHub::close();
        if (!ProfilePage::Embed::isOpen()) {
            int mw = phone ? std::max(260, (int)std::lround(W)) : std::max(260, (int)std::lround(midPanelRect.w > 0 ? midPanelRect.w - 4 * SC : W * 0.42f));
            int mh = phone ? std::max(240, (int)std::lround(H)) : std::max(240, (int)std::lround(midPanelRect.h > 0 ? midPanelRect.h - 4 * SC : H - 28 * SC));
            int rw = phone ? mw : std::max(240, (int)std::lround(rightPanelRect.w > 0 ? rightPanelRect.w - 4 * SC : W * 0.30f));
            int rh = phone ? mh : std::max(240, (int)std::lround(rightPanelRect.h > 0 ? rightPanelRect.h - 4 * SC : H - 28 * SC));
            TypingBackend::HomeStats hs0 = TypingBackend::computeHomeStats(0, TypingBackend::TimeRange::ALL);
            TypingBackend::HomeStats hs1 = TypingBackend::computeHomeStats(1, TypingBackend::TimeRange::ALL);
            int pk = std::max((int)std::lround(hs0.peakWpm), (int)std::lround(hs1.peakWpm));
            int tcnt = (int)TypingBackend::allSavedSessions().size();
            int accAvg = tcnt > 0 ? (int)std::lround((hs0.testCount > 0 && hs1.testCount > 0) ? (hs0.avgAcc + hs1.avgAcc) * 0.5f : (hs0.testCount > 0 ? hs0.avgAcc : hs1.avgAcc)) : 0;
            ProfilePage::Embed::syncFromHud("", pk, accAvg, hs0.streakDays, tcnt);
            ProfilePage::Embed::open(WIN, REN, mw, mh, rw, rh);
            showToast("Profile opened");
        } else {
            ProfilePage::Embed::close();
            showToast("Returned to Home");
        }
    }
    else if (id == ID_MODE) {
        closeActivePanel();
        modeClick[0] = 1.5f;
        int fw = 1280, fh = 720;
        SDL_GetRenderOutputSize(REN, &fw, &fh);
        InstantSprint::Embed::open(WIN, REN, fw, fh, ProfilePage::Embed::userName());
        showToast("Instant Sprint opened");
    }
    else if (id == ID_MODE + 1) {
        modeClick[1] = 1.5f;
        if (TypingArcade::Embed::isOpen()) TypingArcade::Embed::close();
        if (LearnTyping::Embed::isOpen()) LearnTyping::Embed::close();
        if (TestHistoryPage::Embed::isOpen()) TestHistoryPage::Embed::close();
        if (ProfilePage::Embed::isOpen()) ProfilePage::Embed::close();
        if (ExamConfig::Embed::isOpen()) ExamConfig::Embed::close();
        if (CustomTypingConfig::isOpen()) CustomTypingConfig::close();
        if (OnlineTestHub::isFullscreenOpen()) OnlineTestHub::close();
        if (!TypingTestSetup::isConfigOpen()) {
            int eqW = 0, eqH = 0;
            if (phone) {
                eqW = std::max(260, (int)std::lround(W));
                eqH = std::max(240, (int)std::lround(H));
            } else {
                float totalRightW = (midPanelRect.w > 0 && rightPanelRect.w > 0)
                    ? ((rightPanelRect.x + rightPanelRect.w) - midPanelRect.x)
                    : (W * 0.72f);
                float gpx = 18.f * SC;
                eqW = std::max(260, (int)std::lround((totalRightW - gpx) * 0.5f - 4 * SC));
                eqH = std::max(240, (int)std::lround(midPanelRect.h > 0 ? midPanelRect.h - 4 * SC : H - 28 * SC));
            }
            TypingTestSetup::setSingleColumnMode(phone);
            TypingTestSetup::open(WIN, REN, eqW, eqH, eqW, eqH, ProfilePage::Embed::userName(), "typing-test");
            showToast("Typing Test setup opened");
        } else {
            TypingTestSetup::close();
            showToast("Returned to Home");
        }
    }
    else if (id == ID_MODE + 2) {
        modeClick[2] = 1.5f;
        if (TypingArcade::Embed::isOpen()) TypingArcade::Embed::close();
        if (TestHistoryPage::Embed::isOpen()) TestHistoryPage::Embed::close();
        if (ProfilePage::Embed::isOpen()) ProfilePage::Embed::close();
        if (ExamConfig::Embed::isOpen()) ExamConfig::Embed::close();
        if (TypingTestSetup::isOpen()) TypingTestSetup::close();
        if (CustomTypingConfig::isOpen()) CustomTypingConfig::close();
        if (OnlineTestHub::isFullscreenOpen()) OnlineTestHub::close();
        if (!LearnTyping::Embed::isOpen()) {
            int pw = phone ? std::max(280, (int)std::lround(W)) : std::max(320, (int)std::lround(gamePanelRect.w > 0 ? gamePanelRect.w : W * 0.68f));
            int ph = phone ? std::max(320, (int)std::lround(H)) : std::max(240, (int)std::lround(gamePanelRect.h > 0 ? gamePanelRect.h : H - 28 * SC));
            LearnTyping::Embed::open(WIN, REN, pw, ph, (int)W, (int)H, ProfilePage::Embed::userName());
            showToast("Learn Typing opened");
        } else if (!LearnTyping::Embed::inMenu()) {
            LearnTyping::Embed::close();
            int pw = phone ? std::max(280, (int)std::lround(W)) : std::max(320, (int)std::lround(gamePanelRect.w > 0 ? gamePanelRect.w : W * 0.68f));
            int ph = phone ? std::max(320, (int)std::lround(H)) : std::max(240, (int)std::lround(gamePanelRect.h > 0 ? gamePanelRect.h : H - 28 * SC));
            LearnTyping::Embed::open(WIN, REN, pw, ph, (int)W, (int)H, ProfilePage::Embed::userName());
        } else {
            LearnTyping::Embed::close();
            showToast("Returned to Home");
        }
    }
    else if (id == ID_MODE + 3) {
        modeClick[3] = 1.5f;
        if (TypingArcade::Embed::isOpen()) TypingArcade::Embed::close();
        if (LearnTyping::Embed::isOpen()) LearnTyping::Embed::close();
        if (TestHistoryPage::Embed::isOpen()) TestHistoryPage::Embed::close();
        if (ProfilePage::Embed::isOpen()) ProfilePage::Embed::close();
        if (TypingTestSetup::isConfigOpen()) TypingTestSetup::close();
        if (CustomTypingConfig::isOpen()) CustomTypingConfig::close();
        if (OnlineTestHub::isFullscreenOpen()) OnlineTestHub::close();
        if (!ExamConfig::Embed::isOpen()) {
            int eqW = 0, eqH = 0;
            if (phone) {
                eqW = std::max(260, (int)std::lround(W));
                eqH = std::max(240, (int)std::lround(H));
            } else {
                float totalRightW = (midPanelRect.w > 0 && rightPanelRect.w > 0)
                    ? ((rightPanelRect.x + rightPanelRect.w) - midPanelRect.x)
                    : (W * 0.72f);
                float gpx = 18.f * SC;
                eqW = std::max(260, (int)std::lround((totalRightW - gpx) * 0.5f - 4 * SC));
                eqH = std::max(240, (int)std::lround(midPanelRect.h > 0 ? midPanelRect.h - 4 * SC : H - 28 * SC));
            }
            TypingTestSetup::setSingleColumnMode(phone);
            ExamConfig::Embed::open(WIN, REN, eqW, eqH, ProfilePage::Embed::userName());
            showToast("Practice for Exam opened");
        } else {
            ExamConfig::Embed::close();
            showToast("Returned to Home");
        }
    }
    else if (id == ID_MODE + 4) {
        modeClick[4] = 1.5f;
        if (TypingArcade::Embed::isOpen()) TypingArcade::Embed::close();
        if (LearnTyping::Embed::isOpen()) LearnTyping::Embed::close();
        if (TestHistoryPage::Embed::isOpen()) TestHistoryPage::Embed::close();
        if (ProfilePage::Embed::isOpen()) ProfilePage::Embed::close();
        if (ExamConfig::Embed::isOpen()) ExamConfig::Embed::close();
        if (TypingTestSetup::isOpen()) TypingTestSetup::close();
        if (OnlineTestHub::isFullscreenOpen()) OnlineTestHub::close();
        if (!CustomTypingConfig::isOpen()) {
            int pw = phone ? std::max(260, (int)std::lround(W)) : std::max(320, (int)std::lround(gamePanelRect.w > 0 ? gamePanelRect.w - 4 * SC : W * 0.68f));
            int ph = phone ? std::max(240, (int)std::lround(H)) : std::max(240, (int)std::lround(gamePanelRect.h > 0 ? gamePanelRect.h - 4 * SC : H - 28 * SC));
            CustomTypingConfig::setSingleColumnMode(phone);
            CustomTypingConfig::open(WIN, REN, pw, ph);
            showToast("Custom Typing Test setup opened");
        } else {
            CustomTypingConfig::close();
            showToast("Returned to Home");
        }
    }
    else if (id == ID_MODE + 5) {
        modeClick[5] = 1.5f;
        if (LearnTyping::Embed::isOpen()) LearnTyping::Embed::close();
        if (TestHistoryPage::Embed::isOpen()) TestHistoryPage::Embed::close();
        if (ProfilePage::Embed::isOpen()) ProfilePage::Embed::close();
        if (ExamConfig::Embed::isOpen()) ExamConfig::Embed::close();
        if (TypingTestSetup::isOpen()) TypingTestSetup::close();
        if (CustomTypingConfig::isOpen()) CustomTypingConfig::close();
        if (OnlineTestHub::isFullscreenOpen()) OnlineTestHub::close();
        if (!TypingArcade::Embed::isOpen()) {
            int pw = phone ? std::max(280, (int)std::lround(W)) : std::max(320, (int)std::lround(gamePanelRect.w > 0 ? gamePanelRect.w : W * 0.68f));
            int ph = phone ? std::max(320, (int)std::lround(H)) : std::max(240, (int)std::lround(gamePanelRect.h > 0 ? gamePanelRect.h : H - 28 * SC));
            TypingArcade::Embed::open(REN, pw, ph, (int)W, (int)H, ProfilePage::Embed::userName());
            showToast("Typing Arcade opened");
        } else if (!TypingArcade::Embed::inHub()) {
            TypingArcade::Embed::close();
            int pw = phone ? std::max(280, (int)std::lround(W)) : std::max(320, (int)std::lround(gamePanelRect.w > 0 ? gamePanelRect.w : W * 0.68f));
            int ph = phone ? std::max(320, (int)std::lround(H)) : std::max(240, (int)std::lround(gamePanelRect.h > 0 ? gamePanelRect.h : H - 28 * SC));
            TypingArcade::Embed::open(REN, pw, ph, (int)W, (int)H, ProfilePage::Embed::userName());
        } else {
            TypingArcade::Embed::close();
            showToast("Returned to Home");
        }
    }
    else if (id >= ID_MODE && id < ID_MODE + 5) {
        closeActivePanel();
        modeClick[id - ID_MODE] = 1.5f; showToast(std::string("Launching ") + MODES[id - ID_MODE].title + "...");
    }
    else if (id == ID_SOLID) {
        closeActivePanel();
        dualClick[0] = 1.5f;
        int fw = 1280, fh = 720;
        SDL_GetRenderOutputSize(REN, &fw, &fh);
        OnlineTestHub::setPhoneMode(isPhoneDevice());
        OnlineTestHub::open(WIN, REN, fw, fh, ProfilePage::Embed::userName(), false, false);
        showToast("Online Typing Test opened");
    }
    else if (id == ID_SOLID + 1) {
        closeActivePanel();
        dualClick[1] = 1.5f;
        int fw = 1280, fh = 720;
        SDL_GetRenderOutputSize(REN, &fw, &fh);
        TypingRace::Embed::open(WIN, REN, fw, fh, ProfilePage::Embed::userName());
        showToast("Typing Race Arena opened");
    }
    else if (id == ID_LANG || id == ID_LANG + 1) {
        lang = id - ID_LANG;
        gLiveHSDirty = true;
        resetInspect();
        AppPrefs::update([](AppPrefs::State& p) { p.homeLang = lang; });
        showToast(lang == 0 ? "Language: English" : "Language: Hindi");
    }
    else if (id >= ID_RANGE && id < ID_RANGE + 3) {
        range = id - ID_RANGE;
        gLiveHSDirty = true;
        AppPrefs::update([](AppPrefs::State& p) { p.homeRange = range; });
        static const char* n[3] = {"7D", "30D", "ALL"};
        showToast(std::string("Telemetry range: ") + n[range]);
    }
    else if (id == ID_SHIFTBTN) { shiftOn = !shiftOn; resetInspect(); showToast(shiftOn ? "Shift active" : "Shift off"); }
    else if (id >= ID_KEY && id < ID_KEY + 100) {
        int row = (id - ID_KEY) / 20, col = (id - ID_KEY) % 20;
        const auto& rSpec = KeymapHeatmap::rowLayout(lang, shiftOn ? 1 : 0, row);
        if (col >= 0 && col < (int)rSpec.size()) {
            const auto& k = rSpec[(size_t)col];
            if (k.shift) { shiftOn = !shiftOn; resetInspect(); showToast(shiftOn ? "Shift active" : "Shift off"); }
            else {
                inspId = id;
                const auto& ks = KeymapHeatmap::persistentStat(lang, shiftOn ? 1 : 0, row, col);
                if (ks.hasData()) showToast(fmt("Key \"%s\": %d%% Acc | %lu hits | %lu err", k.label.c_str(), ks.acc(), (unsigned long)ks.hits, (unsigned long)ks.errors));
                else showToast(fmt("Key \"%s\": Untyped yet (%s%s)", k.label.c_str(), lang ? "HI" : "EN", shiftOn ? " + Shift" : ""));
            }
        }
    }
    else if (id == ID_VIEWALL) { DAYS = TypingBackend::buildCalendar50(); calOpenT = true; }
    else if (id == ID_CALCLOSE) calOpenT = false;
    else if (id == ID_HOURS) showToast(fmt("Total Practice Time: %.1f hours", gLiveHS.totalHours));
    else if (id == ID_TESTS || id == ID_RECALL) {
        if (TestHistoryPage::Embed::isOpen()) {
            TestHistoryPage::Embed::close();
            showToast("Returned to Home");
        } else {
            closeActivePanel();
            int pw = phone ? std::max(280, (int)std::lround(W)) : std::max(320, (int)std::lround(gamePanelRect.w > 0 ? gamePanelRect.w - 4 * SC : W * 0.68f));
            int ph = phone ? std::max(320, (int)std::lround(H)) : std::max(240, (int)std::lround(gamePanelRect.h > 0 ? gamePanelRect.h - 4 * SC : H - 28 * SC));
            TestHistoryPage::Embed::open(WIN, REN, pw, ph);
            showToast("All Test History opened");
        }
    }
    else if (id >= ID_REVIEW && id < ID_REVIEW + 10) {
        int ri = id - ID_REVIEW;
        const auto& recs = TestHistoryPage::Embed::records();
        if (ri >= 0 && ri < (int)recs.size()) {
            openReviewById(recs[(size_t)ri].sessionId);
        }
    }
    else if (id >= ID_CAL && id < ID_CAL + 100) {
        int di = id - ID_CAL;
        if (di >= 0 && di < (int)DAYS.size()) {
            showToast(DAYS[(size_t)di].done ? fmt("%02d %s %d: Active practice day", DAYS[di].day, MONTHS[DAYS[di].month], DAYS[di].year)
                                             : fmt("%02d %s %d: No activity recorded", DAYS[di].day, MONTHS[DAYS[di].month], DAYS[di].year));
        }
    }
}

static float segWidth(const std::vector<std::string>& n, float px) { float w = 4 * SC; for (auto& s : n) w += textW(s, px) + 18 * SC + 2 * SC; return w - 2 * SC; }
static void segDraw(float x, float y, const std::vector<std::string>& n, float pos, Col pill, int idBase, float px) {
    float s = SC, th = 24 * s, gw = segWidth(n, px);
    card(x, y, gw, th + 4 * s, (th + 4 * s) / 2, hx(0x131A2A, .92f), hx(0x334155, .9f), 1);
    static std::vector<SDL_FRect> rc; rc.clear(); float tx = x + 2 * s;
    for (auto& str : n) { float w = textW(str, px) + 18 * s; rc.push_back({tx, y + 2 * s, w, th}); tx += w + 2 * s; }
    int i0 = std::min((int)pos, (int)n.size() - 1), i1 = std::min(i0 + 1, (int)n.size() - 1); float f = pos - i0;
    float pxx = lerpf(rc[i0].x, rc[i1].x, f), pw = lerpf(rc[i0].w, rc[i1].w, f);
    fillRRGrad(pxx, y + 2 * s, pw, th, th / 2, mixc(pill, WHITE, .22f), pill); strokeRR(pxx, y + 2 * s, pw, th, th / 2, 1.f, A(WHITE, .4f));
    for (size_t i = 0; i < n.size(); i++) {
        float wgt = clampf(1.f - std::fabs(pos - (float)i), 0, 1);
        text(n[i], rc[i].x + rc[i].w / 2, rc[i].y + th / 2, px, mixc(hx(0xC8D2E6), WHITE, wgt), 0, 1);
        addHit(idBase + (int)i, rc[i].x, rc[i].y, rc[i].w, rc[i].h);
    }
}

static void heatCols(const KeymapHeatmap::KeySpec& k, const KeymapHeatmap::KeyStats& ks, Col& fill, Col& brd, Col& tc) {
    KeymapHeatmap::HeatPalette hp = KeymapHeatmap::heatColors(k.special, ks.hasData(), ks.acc());
    fill = hx(hp.fill);
    tc   = hx(hp.text);
    brd  = mixc(fill, WHITE, .10f);
}
// dark translucent glass panel (matches the target dashboard): blends with the aurora/grid background behind it
static void glassPanel(float x, float y, float w, float h, float r, Col ambient, float ambK) {
    const Shape& sh = shapeRR(x, y, w, h, r); CardStyle st;
    st.top = hx(0x111A30, .95f); st.bot = hx(0x090F1E, .97f); st.border = hx(0x526EA6, .52f); st.hot = hx(0x93C5FD, .70f);
    st.ambient = ambient; st.ambK = ambK; st.bw = 1.35f; st.gloss = .06f; st.hairline = false; drawCard(sh, st, 0, 0);
}

// ============================================================================
//  Background (matches e.html): #060510 base, 4 blurred aurora orbs drifting on a 14s ease-in-out alternate loop,
//  plus the optional faint 42px cyber grid (radially masked). The grid is built once and cached; the orbs are a
//  pre-baked gaussian mesh (the closed form of "radial-gradient + blur(125px)") re-used every frame.
// ============================================================================
static const bool kCyberGrid = false;  // target look: smooth gradient wash, no grid lines
static void drawBackground(float s, float t) {
    if (kCyberGrid) {
        static float gSC = -1, gWd = -1, gHt = -1; static std::vector<SDL_Vertex> gv; static std::vector<int> gi;
        if (gSC != s || gWd != W || gHt != H) {
            gSC = s; gWd = W; gHt = H; gv.clear(); gi.clear();
            float step = 42 * s, cxm = W / 2, cym = H / 2, rad = std::hypot(W, H) / 2; const int seg = 24;
            auto mask = [&](float px, float py) { float d = std::hypot(px - cxm, py - cym) / rad; return d <= .35f ? 1.f : d >= .88f ? 0.f : (.88f - d) / .53f; };
            auto quad = [&](P2 a, P2 b, P2 c, P2 d, float a0, float a1) {
                int base = (int)gv.size(); gv.push_back(vtx(a.x, a.y, hx(0xFFFFFF, .028f * a0))); gv.push_back(vtx(b.x, b.y, hx(0xFFFFFF, .028f * a0)));
                gv.push_back(vtx(c.x, c.y, hx(0xFFFFFF, .028f * a1))); gv.push_back(vtx(d.x, d.y, hx(0xFFFFFF, .028f * a1))); tri(gi, base, base + 1, base + 2); tri(gi, base, base + 2, base + 3);
            };
            for (float gx = 0; gx <= W; gx += step) for (int k = 0; k < seg; k++) { float ya = H * k / seg, yb = H * (k + 1) / seg; quad({gx, ya}, {gx + 1, ya}, {gx + 1, yb}, {gx, yb}, mask(gx, ya), mask(gx, yb)); }
            for (float gy = 0; gy <= H; gy += step) for (int k = 0; k < seg; k++) { float xa = W * k / seg, xb = W * (k + 1) / seg; quad({xa, gy}, {xa, gy + 1}, {xb, gy + 1}, {xb, gy}, mask(xa, gy), mask(xb, gy)); }
        }
        geomRaw(gv.data(), (int)gv.size(), gi.data(), (int)gi.size());   // one batched submission
    }
    static const int SEG = 32, NR = 6;                         // rings at 0.5, 1, ... 3 sigma
    static const float RK[NR] = {.5f, 1.f, 1.5f, 2.f, 2.5f, 3.f};
    static float cs[SEG], sn[SEG], RA[NR]; static std::vector<int> oidx; static bool init = false;
    if (!init) {
        init = true;
        for (int i = 0; i < SEG; i++) { cs[i] = std::cos(2 * PI * i / SEG); sn[i] = std::sin(2 * PI * i / SEG); }
        for (int r = 0; r < NR; r++) RA[r] = std::exp(-RK[r] * RK[r] / 2.f);
        for (int i = 0; i < SEG; i++) tri(oidx, 0, 1 + i, 1 + (i + 1) % SEG);
        for (int r = 0; r + 1 < NR; r++) for (int i = 0; i < SEG; i++) { int j = (i + 1) % SEG, a = 1 + r * SEG, b = 1 + (r + 1) * SEG; tri(oidx, a + i, b + i, b + j); tri(oidx, a + i, b + j, a + j); }
    }
    struct Orb { float cx, cy, size, op, delay; Col c; };
    // deep midnight space backdrop with restrained corner accents (keeps black point rich and non-hazy)
    const Orb orbs[5] = {{W * .16f, H * .28f, 760, .20f, 0, hx(0x5A1838)}, {W * .56f, H * .72f, 700, .16f, 6, hx(0x1E3A8A)},
                         {W * .90f, H * .84f, 780, .20f, 3, hx(0x0E7490)},
                         {W * .94f, H * .08f, 660, .18f, 9, hx(0x312E81)},
                         {W * .06f, H * .94f, 680, .18f, 4, hx(0x0F524B)}};
    static std::vector<SDL_Vertex> ov;
    for (const Orb& o : orbs) {
        float u = std::fmod((t + o.delay) / 14.f, 2.f); if (u > 1) u = 2 - u; u = u * u * (3 - 2 * u);     // ease-in-out alternate
        float r0 = .495f * o.size, sg0 = std::sqrt((.387f * r0) * (.387f * r0) + 125.f * 125.f);          // gradient cone (+) blur(125px) => gaussian
        float peak = o.op * r0 * r0 / (6.f * sg0 * sg0), sg = sg0 * s * (1 + .14f * u);
        float cx = o.cx + 45 * s * u, cy = o.cy - 30 * s * u;
        ov.clear(); ov.push_back(vtx(cx, cy, A(o.c, peak)));
        for (int r = 0; r < NR; r++) for (int i = 0; i < SEG; i++) ov.push_back(vtx(cx + cs[i] * sg * RK[r], cy + sn[i] * sg * RK[r], A(o.c, peak * RA[r])));
        geomRaw(ov.data(), (int)ov.size(), oidx.data(), (int)oidx.size());
    }
}

// The background is static, so it is rendered once into a texture (re-baked only when the window size / UI scale changes)
// and blitted with one draw call per frame instead of re-rasterising 5 full-screen gaussian meshes every frame.
static SDL_Texture* gBgTex = nullptr; static int gBgW = 0, gBgH = 0; static float gBgSC = 0;
static void drawBackgroundCached(float s) {
    int iw = (int)W, ih = (int)H;
    if (iw <= 0 || ih <= 0) return;
    if (!gBgTex || gBgW != iw || gBgH != ih || gBgSC != s) {
        if (gBgTex) { SDL_DestroyTexture(gBgTex); gBgTex = nullptr; }
        gBgW = iw; gBgH = ih; gBgSC = s;
        gBgTex = SDL_CreateTexture(REN, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, gBgW, gBgH);
        if (gBgTex) {
            SDL_SetTextureBlendMode(gBgTex, SDL_BLENDMODE_NONE);
            flushGeom();
            if (SDL_SetRenderTarget(REN, gBgTex)) {
                SDL_SetRenderDrawColor(REN, BG.r, BG.g, BG.b, 255); SDL_RenderClear(REN);
                float oldA = gA; gA = 1.f; drawBackground(s, 0.f); flushGeom(); gA = oldA;
                SDL_SetRenderTarget(REN, nullptr);
            } else {
                SDL_DestroyTexture(gBgTex); gBgTex = nullptr;
            }
        }
    }
    if (gBgTex) SDL_RenderTexture(REN, gBgTex, nullptr, nullptr);
    else { float oldA = gA; gA = 1.f; drawBackground(s, 0.f); gA = oldA; }
}

static void drawPart1ProfileCard(float x, float y, float w, float hh, float t, float s, bool phoneStyle = false) {
    auto F = [&](float px) { return FS(px); };
    if (phoneStyle) {
        // Phone home header: cardless header directly on the dark background —
        // "Hi <name>" with a subtitle, and a squircle profile button (icon only)
        // with an unread notification badge.
        std::string profName = ProfilePage::Embed::userName();
        if (profName.empty()) profName = "Maestro";
        float btnS = 46 * s, btnX = x + w - btnS, btnY = y + (hh - btnS) * 0.5f;
        float btnHv = hv(ID_PROFILE_BTN);
        float pulse = .5f + .5f * std::sin(t * 3.1f);

        float tx = x + 2 * s;
        float tmax = btnX - tx - 14 * s;
        text(std::string("Hi ") + profName, tx, y + hh * 0.5f - 8.5f * s, F(21.5f), WHITE, 0, 0, tmax);
        text("Let's boost your typing speed", tx, y + hh * 0.5f + 11.5f * s, F(11.2f), hx(0xCBD5E1, .92f), 3, 0, tmax);

        const Shape& bsh = shapeRR(btnX, btnY, btnS, btnS, 15.5f * s);
        shapeGlow(bsh, 12 * s, NEON, .10f + .20f * btnHv + .04f * pulse, 0.f);
        sFillV(bsh, mixc(hx(0x16243F, .98f), hx(0x103A36, .98f), btnHv * .55f), hx(0x080D1D, 1.f));
        sStroke(bsh, 1.4f * s, mixc(hx(0x6488BE, .70f), hx(0x5EEAD4, .98f), .25f + .70f * btnHv));
        {   // subtle top gloss inside the squircle silhouette
            Shape gl = shapeClipRect(bsh, btnX - 1, btnY - 1, btnX + btnS + 1, btnY + btnS * .5f);
            if (gl.cnt >= 3) shapeFill(gl, linG(0, btnY, 0, btnY + btnS * .5f, A(WHITE, .10f + .05f * btnHv), A(WHITE, 0)), false);
        }
        float icx = btnX + btnS * 0.5f, icy = btnY + btnS * 0.5f;
        Col itop = mixc(hx(0xDDE9FF), hx(0xFFFFFF), .15f + .45f * btnHv);
        Col ibot = mixc(hx(0x9CB6DC), hx(0xCCFBF1), .15f + .50f * btnHv);
        radial(icx, icy - 2 * s, btnS * .40f, ibot, .08f + .08f * btnHv);
        float hr = btnS * 0.145f, hcy = icy - btnS * 0.15f;
        fillRRGrad(icx - hr, hcy - hr, 2 * hr, 2 * hr, hr, itop, ibot);
        float bwid = btnS * 0.54f, bhgt = btnS * 0.27f;
        fillRRGrad(icx - bwid * .5f, icy + btnS * 0.045f, bwid, bhgt, bhgt * .5f, itop, ibot);

        int unread = ProfilePage::Embed::unreadCount();
        if (unread > 0) {
            std::string ustr = unread > 99 ? "99+" : std::to_string(unread);
            float bpx = F(10.f), bh = 17.5f * s;
            float bw = std::max(bh, textW(ustr, bpx) + 8.5f * s);
            float bx = btnX + btnS - bw * 0.78f, by = btnY - bh * 0.24f;
            radial(bx + bw * .5f, by + bh * .5f, bh * 1.25f, hx(0xEF4444), .28f * (.75f + .25f * pulse));
            fillRRGrad(bx, by, bw, bh, bh * .5f, hx(0xF87171), hx(0xDC2626));
            strokeRR(bx, by, bw, bh, bh * .5f, 1.15f * s, hx(0xFFFFFF, .55f));
            text(ustr, bx + bw * .5f, by + bh * .5f, bpx, WHITE, 0, 1);
        }
        addHit(ID_PROFILE_BTN, btnX, btnY, btnS, btnS);
        return;
    }
    float profHv = std::max(hv(ID_PROFILE), hv(ID_PROFILE_BTN));
    float btnHv = hv(ID_PROFILE_BTN);
    bool profOpen = ProfilePage::Embed::isOpen();
    if (profOpen) profHv = std::max(profHv, 0.85f);
    {   // profile card: crisp obsidian glass, high-contrast rim
        const Shape& sh = shapeRR(x, y, w, hh, 15 * s); CardStyle st;
        st.top = hx(0x141736, .96f); st.bot = hx(0x0A0C1E, .98f);
        st.border = profOpen ? hx(0x34D399, .78f) : hx(0x526EA6, .56f);
        st.hot = profOpen ? hx(0x34D399, .92f) : hx(0x93C5FD, .72f);
        st.ambient = NEON; st.ambK = profOpen ? .24f : .12f;
        st.bw = 1.4f;
        drawCard(sh, st, profHv, 0);
    }
    std::string profName = ProfilePage::Embed::userName();
    if (profName.empty()) profName = "Maestro";
    std::string avInitial = utf8TakeCodepoints(profName, 1);
    if (avInitial.size() == 1 && (unsigned char)avInitial[0] < 0x80) avInitial[0] = (char)std::toupper((unsigned char)avInitial[0]);
    if (avInitial.empty()) avInitial = "U";
    float ar = clampf(hh * 0.34f, 16 * s, 22 * s);
    float acx = x + 15 * s + ar, acy = y + hh / 2, pulse = .5f + .5f * std::sin(t * 3.49f);
    radial(acx, acy, ar * 2.4f, NEON, .20f * (.7f + .3f * std::sin(t * 2)));
    circle(acx, acy, ar, hx(0x090817));
    float spin = t * 2 * PI / 6.f;
    annulus(acx, acy, ar - 3.2f * s, ar, 0, 2 * PI, [&](float a) { float u = std::fmod(a - spin + 40 * PI, 2 * PI) / (2 * PI); Col st5[5] = {NEON, CYAN, VIOLET, MAGENTA, NEON}; float f = u * 4; int i = std::min((int)f, 3); return mixc(st5[i], st5[i + 1], f - i); });
    circle(acx, acy, ar - 3.6f * s, hx(0x120E2A));
    text(avInitial, acx, acy, F(15), NEON, 0, 1);
    circle(acx + ar * .74f, acy + ar * .74f, 5 * s, hx(0x120E2A)); circle(acx + ar * .74f, acy + ar * .74f, 3.3f * s, A(NEON, .75f + .25f * pulse));

    int unread = ProfilePage::Embed::unreadCount();
    float ppx_lbl = F(10.8f), ptw = textW("Profile", ppx_lbl, 0);
    std::string ustr = unread > 99 ? "99+" : std::to_string(unread);
    float bpx = F(9.8f), bw = unread > 0 ? std::max(16 * s, textW(ustr, bpx, 1) + 9 * s) : 0.f, bh = 17 * s;
    float pillW = (unread > 0) ? (10 * s + ptw + 6 * s + bw + 5 * s) : (12 * s + ptw + 12 * s);
    float pillH = 24 * s, ppx = x + w - 11 * s - pillW, ppy = acy - pillH / 2;
    if (btnHv > 0.02f || profOpen) radial(ppx + pillW / 2, acy, pillW * .75f, NEON, 0.14f * std::max(btnHv, profOpen ? .7f : 0.f));
    Col pFill = profOpen ? hx(0x00F5A0, .24f) : mixc(hx(0x0F172A, .86f), hx(0x00F5A0, .22f), .32f + .50f * btnHv);
    Col pEdge = profOpen ? hx(0x34D399, .92f) : mixc(hx(0x00F5A0, .55f), hx(0x7DD3FC, .90f), btnHv);
    card(ppx, ppy, pillW, pillH, pillH / 2, pFill, pEdge, 1.3f);
    float ptxtX = (unread > 0) ? (ppx + 10 * s) : (ppx + pillW / 2);
    text("Profile", ptxtX, acy, ppx_lbl, profOpen ? WHITE : mixc(NEON, WHITE, btnHv * .45f), 0, (unread > 0) ? 0 : 1);
    if (unread > 0) {
        float bx = ppx + pillW - 5 * s - bw, by = acy - bh / 2;
        radial(bx + bw / 2, acy, bh * .95f, hx(0xEF4444), .28f * (.75f + .25f * pulse));
        fillRRGrad(bx, by, bw, bh, bh / 2, hx(0xF87171), hx(0xDC2626));
        strokeRR(bx, by, bw, bh, bh / 2, 1.f, hx(0xFFFFFF, .35f));
        text(ustr, bx + bw / 2, acy, bpx, WHITE, 1, 1);
    }
    float tx = acx + ar + 13 * s, tmax = ppx - tx - 8 * s;
    text(std::string("Hi ") + profName, tx, acy - 8 * s, F(15), WHITE, 0, 0, tmax);
    const char* homeSub = profOpen ? "Profile Open"
                                   : (tmax >= textW("Typing Maestro Home", F(10.4f), 0) + 2 * s ? "Typing Maestro Home" : "Maestro Home");
    text(homeSub, tx, acy + 10 * s, F(10.4f), profOpen ? NEON : hx(0xCBD5E1), 0, 0, tmax);
    addHit(ID_PROFILE, x, y, w, hh);
    addHit(ID_PROFILE_BTN, ppx, ppy, pillW, pillH);
}

static void drawPart1SectionTitle(float x, float ty_, float w, float s) {
    auto F = [&](float px) { return FS(px); };
    circle(x + 5 * s, ty_, 2.2f * s, NEON); radial(x + 5 * s, ty_, 8 * s, NEON, .3f);
    float tw_ = text("TRAINING MODES", x + 12 * s, ty_, F(10.8f), TXT2);
    fillRect(x + 12 * s + tw_ + 8 * s, ty_, std::max(0.f, w - (12 * s + tw_ + 8 * s)), 1, hx(0xFFFFFF, .10f));
}

static float drawPart1ModesAndDual(float x, float y, float w, float mh, float mgap, float dualGap, float dualH, float t, float s, bool phoneCompact = false) {
    auto F = [&](float px) { return FS(px); };
    // Phone layout keeps the compact mode-row width (5% narrower, centered);
    // the Online/Race pair is stretched slightly wider (was 0.81) while
    // staying centered inside the column.
    float cardW = phoneCompact ? w * 0.95f : w;
    float cardX = x + (w - cardW) * 0.5f;
    for (int i = 0; i < 6; i++) {
        const ModeDef& m = MODES[i]; float hvv = hv(ID_MODE + i);
        if ((i == 5 && TypingArcade::Embed::isOpen()) ||
            (i == 4 && CustomTypingConfig::isOpen()) ||
            (i == 3 && ExamConfig::Embed::isOpen()) ||
            (i == 2 && LearnTyping::Embed::isOpen()) ||
            (i == 1 && TypingTestSetup::isConfigOpen()))
            hvv = std::max(hvv, 0.85f);
        float dx = 3 * s * hvv; Col accent = hx(m.glow);
        {   // crisp solid porcelain card with accent-tinted bottom & sharp rim
            const Shape& sh = shapeRR(cardX + dx, y, cardW, mh, 15 * s); CardStyle st;
            st.top = hx(0xFFFFFF, .99f); st.bot = A(mixc(hx(0xECF2FC), accent, .14f + .14f * hvv), .99f); st.border = A(mixc(hx(0x94A3B8), accent, .52f), .95f); st.hot = accent; st.ambient = accent;
            st.gloss = 0; st.hairline = false; st.bw = 1.6f; drawCard(sh, st, hvv, hvv > .02f ? std::fmod(t * 1.3f, 1.f) : 0.f);
        }
        float th_ = mh - 16 * s, tw2 = th_ * 1.55f;
        modeArt(i, cardX + dx + 8 * s, y + 8 * s, tw2, th_, modeT[i], modeAct[i]);
        float tx2 = cardX + dx + 8 * s + tw2 + 12 * s, mw = cardX + dx + cardW - tx2 - 24 * s;
        text(m.title, tx2, y + mh / 2 - F(6.5f), F(12.5f), hx(m.titleCol), 0, 0, mw);
        text(m.sub, tx2, y + mh / 2 + F(6.5f), F(10.6f), hx(0x1E293B), phoneCompact ? 2 : 0, 0, mw);
        text("\xE2\x80\xBA", cardX + dx + cardW - 11 * s + 3 * s * hvv, y + mh / 2, F(16), mixc(hx(m.titleCol), accent, .25f + .5f * hvv), 0, 2);
        addHit(ID_MODE + i, cardX, y, cardW, mh);
        y += mh + mgap;
    }
    y += dualGap - mgap;
    float cw = (w - 8 * s) / 2;
    float dualW = phoneCompact ? cw * 0.90f : cw;   // phone: wider left-right than the earlier 0.81 compact sizing
    float pairGap = phoneCompact ? 12 * s : 8 * s;
    float startX = phoneCompact ? x + (w - (dualW * 2 + pairGap)) * 0.5f : x;
    for (int i = 0; i < 2; i++) {
        float cx = phoneCompact ? startX + i * (dualW + pairGap) : x + i * (cw + 8 * s);
        float lift = -1.5f * s * hv(ID_SOLID + i);
        float hvc = (i == 0 && OnlineTestHub::isFullscreenOpen()) ? std::max(hv(ID_SOLID + i), 0.85f) : hv(ID_SOLID + i);
        if (i == 0) createCard(cx, y + lift, dualW, dualH, dualT[0], hvc, dualAct[0]);
        else raceCard(cx, y + lift, dualW, dualH, dualT[1], hv(ID_SOLID + 1), dualAct[1]);
        addHit(ID_SOLID + i, cx, y, dualW, dualH);
    }
    return y + dualH;
}

static float drawPart2HeaderAndFilter(float x, float y, float w, float t, float s, bool phoneStyle = false) {
    auto F = [&](float px) { return FS(px); };
    if (phoneStyle) {
        // Phone heading: compact glass icon tile + two-tone title + live subtitle.
        float bd = 31 * s, bx = x + 0.5f * s, by = y + 1 * s;
        const Shape& bsh = shapeRR(bx, by, bd, bd, 9 * s);
        shapeGlow(bsh, 10 * s, hx(0x38BDF8), .22f, 0.f);
        sFillV(bsh, hx(0x1D4ED8, .92f), hx(0x0F172A, .96f));
        sStroke(bsh, 1.15f * s, hx(0x7DD3FC, .55f));
        fillRR(bx + 6.6f * s, by + 15.8f * s, 4.1f * s, 8.6f * s, 1.4f * s, hx(0x93C5FD));
        fillRR(bx + 13.2f * s, by + 9.4f * s, 4.1f * s, 15.0f * s, 1.4f * s, hx(0x38BDF8));
        fillRR(bx + 19.8f * s, by + 12.6f * s, 4.1f * s, 11.8f * s, 1.4f * s, hx(0x67E8F9));
        float tx = bx + bd + 10 * s, titleY = y + 13.5f * s;
        float tw1 = text("Telemetry", tx, titleY, F(18.5f), WHITE);
        text(" Analytics", tx + tw1, titleY, F(18.5f), hx(0x7DD3FC));
        float subY = y + 32 * s, pulse = .82f + .18f * std::sin(t * 4.f);
        circle(tx + 3 * s, subY, 2.2f * s * pulse, NEON); radial(tx + 3 * s, subY, 8 * s, NEON, .28f);
        text(SUBTITLE[lang], tx + 10 * s, subY, F(10.8f), TXT2, 0, 0, w - (tx - x) - 10 * s);
        y += 47 * s;
    } else {
        float tw1 = text("Telemetry", x, y + 11 * s, F(18), WHITE);
        text(" Analytics", x + tw1, y + 11 * s, F(18), mixc(WHITE, CYAN, .75f));
        circle(x + 4 * s, y + 31 * s, 2.2f * s * (.85f + .15f * std::sin(t * 4)), NEON); radial(x + 4 * s, y + 31 * s, 8 * s, NEON, .3f);
        text(SUBTITLE[lang], x + 12 * s, y + 31 * s, F(10.8f), TXT2, 0, 0, w - 12 * s);
        y += 48 * s;
    }
    float ch = 36 * s; shadow(x, y, w, ch, 10 * s, .5f);
    gcard(x, y, w, ch, 10 * s, hx(0x131D34, .96f), hx(0x0B1120, .98f), hx(0x4C6599, .70f), 1.35f);
    static const std::vector<std::string> ln = {"English", "Hindi"}, rn = {"7D", "30D", "ALL"};
    float tpx = F(10), gh = 28 * s;
    if (segWidth(ln, tpx) + segWidth(rn, tpx) + 24 * s > w) tpx = F(8.6f);
    if (segWidth(ln, tpx) + segWidth(rn, tpx) + 22 * s > w) tpx = F(7.4f);
    segDraw(x + 8 * s, y + (ch - gh) / 2, ln, langPos, hx(0x7C3AED), ID_LANG, tpx);
    float rw = segWidth(rn, tpx);
    segDraw(x + w - 8 * s - rw, y + (ch - gh) / 2, rn, rangePos, hx(0x0284C7), ID_RANGE, tpx);
    return y + ch + 8 * s;
}

static void drawPart2AvgWpmCard(float x, float y, float w, float h, float t, float s) {
    auto F = [&](float px) { return FS(px); };
    float pad = 11 * s;
    tintCard(x, y, w, h, 15 * s, hx(0x172D6B, .94f), hx(0x0B1328, .97f), hx(0x3B82F6, .74f));
    text("AVG WPM", x + pad, y + 15 * s, F(9.8f), hx(0xE2E8F0));
    { float numY = y + std::min(41 * s, h * 0.50f); float nw = text(fmt("%d", (int)std::lround(cur.wpm)), x + pad, numY, F(28), hx(0x60A5FA), 1, 0, w * .42f); text("WPM", x + pad + nw + 5 * s, numY + 5 * s, F(11), hx(0x60A5FA)); }
    std::string pk = fmt("Peak: %d WPM", (int)std::lround(cur.peak)); float pw = std::min(textW(pk, F(9.4f), 1) + 10 * s, w * .48f);
    fillRR(x + pad, y + h - 10 * s - 15 * s, pw, 15 * s, 5 * s, hx(0x0F172A, .7f));
    text(pk, x + pad + 5 * s, y + h - 10 * s - 7.5f * s, F(9.4f), hx(0xBFDBFE), 1, 0, pw - 8 * s);
    float gw = std::min(62 * s, w * .30f), gh2 = gw * .82f; trendIcon(x + w - pad - gw, y + h - pad - gh2 - 1 * s, gw, gh2, t, hx(0x93C5FD));
}

static void drawPart2KeystrokesCard(float bx, float y, float wb, float h, float t, float s) {
    auto F = [&](float px) { return FS(px); };
    float pad = 11 * s;
    tintCard(bx, y, wb, h, 15 * s, hx(0x4A1828, .94f), hx(0x1D0B12, .97f), hx(0xF43F5E, .68f));
    text("KEYSTROKES", bx + pad, y + 15 * s, F(9.8f), hx(0xF1D5DA), 0, 0, wb * .5f);
    std::string kp = fmt("%d/m", (int)std::lround(cur.kpm)); float kw = std::min(textW(kp, F(9.5f), 1) + 10 * s, wb * .4f);
    fillRR(bx + wb - pad - kw, y + 15 * s - 7 * s, kw, 14 * s, 4 * s, hx(0x7F2A3C, .55f));
    text(kp, bx + wb - pad - kw / 2, y + 15 * s, F(9.5f), hx(0xF87171), 1, 1, kw - 6 * s);
    bool tight = h < 80 * s;   // phone's shorter full-width Keystrokes card
    float numPx = tight ? clampf((h / s) * 0.34f, 20.f, 24.f) : 24.f;
    text(fmt("%d", (int)std::lround(cur.ks)), bx + pad, tight ? y + h * 0.56f : y + 42 * s, F(numPx), hx(0xF87171), 1, 0, wb * .55f);
    text(fmt("%d%% Clean hits", (int)std::lround(cur.clean)), bx + pad, tight ? y + h - 9.5f * s : y + h - 12 * s, F(9.0f), hx(0xE2B4BA), 1, 0, wb * .62f);
    float gw = std::min(56 * s, wb * .3f), gh2 = tight ? std::max(16 * s, std::min(gw * .62f, h - 36 * s)) : gw * .62f;
    keysIcon(bx + wb - pad - gw, y + h - pad - gh2, gw, gh2, t);
}

static void drawPart2AccuracyCard(float bx, float y, float wc, float h, float t, float s, bool wideCard = false, bool compactHalf = false) {
    auto F = [&](float px) { return FS(px); };
    float pad = 11 * s;
    tintCard(bx, y, wc, h, 15 * s, hx(0x103D35, .94f), hx(0x081C1B, .97f), hx(0x34D399, .68f));
    float dim = compactHalf ? std::min(h - 18 * s, 54 * s) : (wc < 180 * s ? std::min(h - 20 * s, 54 * s) : std::min(h - 14 * s, 66 * s));
    float cx = compactHalf ? (bx + wc - pad - dim * .585f) : (bx + wc - pad - dim / 2 - 2 * s);
    float cy = y + h / 2, rc = dim * .38f, th = dim * .11f;
    Col mint = hx(0x6EE7B7), mintL = hx(0xD1FAE5);
    for (int i = 0; i < 28; i++) { float a = i * 2 * PI / 28 + t * .35f; line(cx + std::cos(a) * (rc + th * 1.2f), cy + std::sin(a) * (rc + th * 1.2f), cx + std::cos(a) * (rc + th * 1.9f), cy + std::sin(a) * (rc + th * 1.9f), 1.2f * s, A(mintL, i % 4 == 0 ? .7f : .28f), false); }
    annulus(cx, cy, rc - th / 2, rc + th / 2, 0, 2 * PI, [](float) { return hx(0x0B2524, .55f); });
    float sweep = clampf(cur.acc / 100.f, 0, 1) * 2 * PI;
    annulus(cx, cy, rc - th / 2, rc + th / 2, -PI / 2, -PI / 2 + sweep, [&](float a) { float u = clampf((a + PI / 2) / std::max(sweep, .001f), 0, 1); return mixc(hx(0x2FBF94), mintL, u); });
    float ea = -PI / 2 + sweep, ex = cx + std::cos(ea) * rc, ey = cy + std::sin(ea) * rc;
    radial(ex, ey, th * 2.8f, mintL, .5f * (.7f + .3f * std::sin(t * 4)));
    circle(cx, cy - rc, th / 2, hx(0x2FBF94)); circle(ex, ey, th / 2, WHITE);
    float tp_ = .5f + .5f * std::sin(t * 3.f);
    ringC(cx, cy, dim * .2f, 1.3f * s, A(WHITE, .85f)); ringC(cx, cy, dim * (.08f + .05f * tp_), 1.2f * s, A(mint, .9f)); circle(cx, cy, 1.8f * s, WHITE);
    line(cx - dim * .27f, cy, cx - dim * .13f, cy, 1.2f * s, A(WHITE, .8f), false); line(cx + dim * .13f, cy, cx + dim * .27f, cy, 1.2f * s, A(WHITE, .8f), false);
    line(cx, cy - dim * .27f, cx, cy - dim * .13f, 1.2f * s, A(WHITE, .8f), false); line(cx, cy + dim * .13f, cx, cy + dim * .27f, 1.2f * s, A(WHITE, .8f), false);
    float txx = bx + pad, mw = cx - dim * (compactHalf ? .585f : .5f) - (compactHalf ? 10 * s : 5 * s) - txx;
    if (wideCard) {
        text("ACCURACY", txx, y + 16 * s, F(9.8f), hx(0xB7E4D3), 0, 0, mw);
        text(fmt("%d%%", (int)std::lround(cur.acc)), txx, y + h * .52f, F(28), mint, 1, 0, mw);
        text(fmt("Consistency %d%%  |  Error %.1f%%", (int)std::lround(cur.cons), cur.err), txx, y + h - 13 * s, F(9.6f), hx(0xA7F3D0, .85f), 0, 0, mw);
    } else if (compactHalf) {
        text("ACCURACY", txx, y + 15 * s, F(9.8f), hx(0xB7E4D3), 0, 0, mw);
        text(fmt("%d%%", (int)std::lround(cur.acc)), txx, y + std::min(41 * s, h * 0.50f), F(28), mint, 1, 0, mw);
        std::string sub = fmt("Cons %d%%", (int)std::lround(cur.cons));
        float sw = std::min(textW(sub, F(9.8f), 1) + 10 * s, mw);
        if (sw > 22 * s) {
            fillRR(txx, y + h - 10 * s - 15 * s, sw, 15 * s, 5 * s, hx(0x0B2524, .70f));
            text(sub, txx + 5 * s, y + h - 10 * s - 7.5f * s, F(9.8f), hx(0xA7F3D0), 1, 0, sw - 8 * s);
        }
    } else {
        const char* accLbl = (mw >= textW("ACCURACY", F(9.0f), 0)) ? "ACCURACY" : "ACC.";
        text(accLbl, txx, y + h * .70f, F(9.0f), hx(0xB7E4D3), 0, 0, mw);
        std::string accVal = fmt("%d%%", (int)std::lround(cur.acc));
        float accPx = F(wc < 180 * s ? 21.f : 26.f);
        while (accPx > F(11.f) && measureTextW(accVal, ipx(accPx), 1) > mw) accPx -= 1.f * s;
        text(accVal, txx, y + h * .40f, accPx, mint, 1, 0, mw);
    }
}

static float drawPart2CurveCard(float x, float y, float w, float chartH, float s) {
    auto F = [&](float px) { return FS(px); };
    float cardH = 75 * s + chartH, p = 12 * s;
    glassPanel(x, y, w, cardH, 15 * s, hx(0x38BDF8), 0.f);
    text("WPM & Accuracy Curve", x + p, y + 18 * s, F(12), WHITE, 0, 0, w * .52f);
    float lx = x + w - p;
    float aw = textW("Accuracy", F(10.6f), 1); text("Accuracy", lx, y + 18 * s, F(10.6f), hx(0xB6C6DA), 1, 2);
    fillRR(lx - aw - 14 * s, y + 18 * s - 1.5f * s, 9 * s, 3 * s, 1.5f * s, hx(0x6EE7B7));
    float lx2 = lx - aw - 14 * s - 12 * s, ww = textW("WPM", F(10.6f), 1); text("WPM", lx2, y + 18 * s, F(10.6f), hx(0xB6C6DA), 1, 2);
    fillRR(lx2 - ww - 14 * s, y + 18 * s - 1.5f * s, 9 * s, 3 * s, 1.5f * s, hx(0x38BDF8));

    float cx = x + p, cy = y + 32 * s, cw = w - 2 * p;
    fillRRGrad(cx, cy, cw, chartH, 9 * s, hx(0x050914, .92f), hx(0x091122, .92f)); strokeRR(cx, cy, cw, chartH, 9 * s, 1.2f, A(WHITE, .16f));
    float ip = 8 * s, ix0 = cx + ip, iw = cw - 2 * ip, iy0 = cy + ip, ih0 = chartH - 2 * ip;
    auto MX = [&](float X) { return ix0 + X / 600.f * iw; };
    auto MY = [&](float Y) { return iy0 + Y / 96.f * ih0; };
    for (float gy : {0.f, 24.f, 48.f, 72.f, 96.f}) line(ix0, MY(gy), ix0 + iw, MY(gy), 1.f, hx(0xFFFFFF, .11f), false);
    for (int k = 0; k <= 6; k++) line(MX(k * 100.f), iy0, MX(k * 100.f), iy0 + ih0, 1.f, hx(0xFFFFFF, .08f), false);
    static std::vector<P2> wp, ap; wp.clear(); ap.clear();
    for (int i = 0; i < 8; i++) { wp.push_back({MX(CURVE_X[i]), MY(curY[i])}); ap.push_back({MX(CURVE_X[i]), MY(accCurveY[i])}); }
    {
        static std::vector<SDL_Vertex> v; static std::vector<int> id; v.clear(); id.clear(); float bot = iy0 + ih0, top = MY(10);
        for (int i = 0; i < 8; i++) { float a = .22f * clampf(1.f - (wp[i].y - top) / (bot - top) * .9f, 0, 1); v.push_back(vtx(wp[i].x, wp[i].y, hx(0x38BDF8, a))); v.push_back(vtx(wp[i].x, bot, hx(0x38BDF8, 0))); }
        for (int i = 0; i < 7; i++) { int b = 2 * i; tri(id, b, b + 1, b + 2); tri(id, b + 1, b + 3, b + 2); }
        geom(v, id);
    }
    float prog = easeExpo(curveClock / 0.85f);
    polyline(ap, 2.2f * s, hx(0x34D399, .95f), prog);
    polyline(wp, 2.6f * s, hx(0x38BDF8, 1.0f), prog);
    const int mk[3] = {2, 4, 6}; Col mc[3] = {hx(0x38BDF8), hx(0x38BDF8), hx(0x7DD3FC)}; float mr[3] = {3.0f, 3.0f, 3.8f};
    for (int i = 0; i < 3; i++) { circle(wp[mk[i]].x, wp[mk[i]].y, mr[i] * s, mc[i]); circle(wp[mk[i]].x, wp[mk[i]].y, (mr[i] - 1.8f) * s, hx(0x071328)); }

    float ry = cy + chartH + 7 * s, sw = (cw - 12 * s) / 3, sh = 20 * s;
    const char* lb[3] = {"Gross WPM", "Consistency", "Error Rate"};
    std::string vl[3] = {fmt("%.1f", cur.gross), fmt("%d%%", (int)std::lround(cur.cons)), fmt("%.1f%%", cur.err)}; Col vc[3] = {WHITE, hx(0x6EE7B7), hx(0xF87171)};
    for (int i = 0; i < 3; i++) {
        float bx = cx + i * (sw + 6 * s); fillRR(bx, ry, sw, sh, 6 * s, hx(0xFFFFFF, .06f)); fillRR(bx + 3 * s, ry + 5 * s, 2 * s, sh - 10 * s, 1 * s, vc[i]);
        float vw = text(vl[i], bx + sw - 7 * s, ry + sh / 2, F(10.f), vc[i], 1, 2, sw * .5f);
        const char* lblTxt = (i == 2 && sw - vw - 20 * s < textW(lb[i], F(10.f)) - 2 * s) ? "Errors" : lb[i];
        text(lblTxt, bx + 9 * s, ry + sh / 2, F(10.f), hx(0xB6C6DA), 1, 0, sw - vw - 20 * s);
    }
    return cardH;
}

static SDL_Texture* gKeyDeckTex = nullptr;
static int gKeyDeckW = 0, gKeyDeckH = 0, gKeyDeckPad = 0;
static uint64_t gKeyDeckSig = 0;
static bool gKeyDeckPremul = false;
static void keyDeckCacheClear() {
    if (gKeyDeckTex) { SDL_DestroyTexture(gKeyDeckTex); gKeyDeckTex = nullptr; }
    gKeyDeckW = gKeyDeckH = gKeyDeckPad = 0;
    gKeyDeckSig = 0;
    gKeyDeckPremul = false;
}

static float drawPart2KeymapDeck(float x, float y, float w, float keyH, float dt, float s) {
    auto F = [&](float px) { return FS(px); };
    float kh = 128 * s + 4 * keyH, p = 11 * s;
    glassPanel(x, y, w, kh, 15 * s, hx(0x94A3B8), 0.f);
    text(KeymapHeatmap::deckTitle(lang, shiftOn ? 1 : 0), x + p, y + p + 9 * s, F(11.5f), hx(0xF1F5F9), 0, 0, w * .65f);
    float bw = 44 * s, bh = 18 * s, bx = x + w - p - bw, by = y + p;
    if (shiftAnim > .03f) glowRR(bx, by, bw, bh, bh / 2, hx(0x7DD3FC), 6 * s, .25f * shiftAnim);
    card(bx, by, bw, bh, bh / 2, mixc(hx(0x151C2C, .9f), hx(0x25637A), clampf(shiftAnim + hv(ID_SHIFTBTN) * .25f, 0, 1)), mixc(hx(0x334155), hx(0x7DD3FC), shiftAnim), 1);
    text("SHIFT", bx + bw / 2, by + bh / 2, F(9), mixc(hx(0xE2E8F0), hx(0xE0F2FE), shiftAnim), 1, 1); addHit(ID_SHIFTBTN, bx, by, bw, bh);

    float iy = y + p + 25 * s, ih = 30 * s;
    card(x + p, iy, w - 2 * p, ih, 8 * s, hx(0x070B1A, .6f), A(WHITE, .12f), 1);
    int irow = std::clamp((inspId - ID_KEY) / 20, 0, KeymapHeatmap::NUM_ROWS - 1), icol = (inspId - ID_KEY) % 20;
    int shIdx = shiftOn ? 1 : 0;
    const auto& inspRow = KeymapHeatmap::rowLayout(lang, shIdx, irow);
    if (inspRow.empty()) return kh;
    int colClamped = std::clamp(icol, 0, (int)inspRow.size() - 1);
    const auto& ik = inspRow[(size_t)colClamped];
    const auto& iks = KeymapHeatmap::persistentStat(lang, shIdx, irow, colClamped);
    std::string ikey = ik.label;
    iAcc = smoothTo(iAcc, (float)iks.acc(), 18, dt); iWpm = smoothTo(iWpm, (float)iks.wpm(), 18, dt); iErr = smoothTo(iErr, (float)iks.errPct(), 18, dt);
    float bdw = std::max(26 * s, textW(ikey, F(10.5f), 1) + 14 * s), bdx = x + p + 9 * s, bdy = iy + ih / 2 - 8 * s;
    Col bf, bb, bt; heatCols(ik, iks, bf, bb, bt);
    glowRR(bdx, bdy, bdw, 16 * s, 4 * s, bb, 5 * s, .2f);
    card(bdx, bdy, bdw, 16 * s, 4 * s, bf, bb, 1);
    text(ikey, bdx + bdw / 2, iy + ih / 2, F(10.5f), bt, 1, 1, bdw - 4 * s);
    Col ac = !iks.hasData() ? hx(0x94A3B8) : (iAcc >= 95 ? hx(0x6EE7B7) : iAcc >= 88 ? hx(0x7DD3FC) : hx(0xF87171));
    float rx = x + w - p - 9 * s, mcy = iy + ih / 2, mpx = F(9.5f);
    auto metric = [&](const char* lbl, const std::string& val, Col vc) { float vw = text(val, rx, mcy, mpx, vc, 1, 2); text(lbl, rx - vw, mcy, mpx, hx(0xB6B9E6), 1, 2); rx -= vw + textW(lbl, mpx, 1) + 10 * s; };
    if (iks.hasData()) {
        metric("Miss: ", fmt("%d%%", (int)std::lround(iErr)), WHITE); metric("WPM: ", fmt("%d", (int)std::lround(iWpm)), WHITE); metric("Acc: ", fmt("%d%%", (int)std::lround(iAcc)), ac);
    } else {
        metric("Miss: ", "--", hx(0x94A3B8)); metric("WPM: ", "--", hx(0x94A3B8)); metric("Acc: ", "--", hx(0x94A3B8));
    }
    float ktMax = rx - (bdx + bdw + 10 * s);
    const char* ktTxt = (ktMax >= textW("Key Telemetry", F(10.2f), 1) + 2 * s) ? "Key Telemetry" : "Telemetry";
    if (ktMax >= 36 * s) text(ktTxt, bdx + bdw + 8 * s, iy + ih / 2, F(10.2f), hx(0xB6B9E6), 1, 0, ktMax);

    float chY = y + 78 * s, kg = 3 * s, chH = 4 * keyH + 3 * kg + 10 * s, chX = x + p, chW = w - 2 * p;
    float rowW = chW - 10 * s;
    bool anyKeyHot = (hoverId >= ID_KEY && hoverId < ID_KEY + 80) ||
                     (pressedId >= ID_KEY && pressedId < ID_KEY + 80);
    if (!anyKeyHot) {
        for (int r = 0; r < KeymapHeatmap::NUM_ROWS && !anyKeyHot; r++) {
            const auto& row = KeymapHeatmap::rowLayout(lang, shIdx, r);
            for (size_t c = 0; c < row.size(); c++) {
                if (hovA[ID_KEY + r * 20 + (int)c] > .003f) { anyKeyHot = true; break; }
            }
        }
    }
    auto drawKeysAt = [&](float ox, float oy, bool registerHits) {
        fillRRGrad(ox, oy, chW, chH, 10 * s, hx(0x070B16, .96f), hx(0x070B16, .96f));
        strokeRR(ox, oy, chW, chH, 10 * s, 1.35f, hx(0x475A80, .85f));
        for (int r = 0; r < KeymapHeatmap::NUM_ROWS; r++) {
            const auto& row = KeymapHeatmap::rowLayout(lang, shIdx, r);
            float sumF = 0; for (auto& k : row) sumF += WIDE_FLEX[k.wide];
            float unit = (rowW - kg * (row.size() - 1)) / std::max(1.f, sumF), kx = ox + 5 * s, ky = oy + 5 * s + r * (keyH + kg);
            for (size_t c = 0; c < row.size(); c++) {
                const auto& k = row[c]; int id = ID_KEY + r * 20 + (int)c; float kw = unit * WIDE_FLEX[k.wide];
                const auto& ks = KeymapHeatmap::persistentStat(lang, shIdx, r, (int)c);
                float hvv = registerHits ? hv(id) : 0.f;
                float fy = ky - 1.5f * s * hvv, faceH = keyH - 2.5f * s;
                Col fill, brd, tc; heatCols(k, ks, fill, brd, tc);
                if ((k.shift && shiftOn) || (registerHits && pressedId == id && mouseDown && hoverId == id)) {
                    fill = hx(0x25637A); brd = mixc(fill, WHITE, .10f); tc = hx(0xE0F2FE);
                }
                brd = mixc(brd, WHITE, hvv * .8f);
                fillRR(kx, fy + 2.f * s, kw, faceH, 5 * s, hx(0x03040C, .9f));
                if (hvv > .02f) glowRR(kx, fy, kw, faceH, 5 * s, brd, 5 * s, .30f * hvv);
                fillRR(kx, fy, kw, faceH, 5 * s, fill);
                strokeRR(kx, fy, kw, faceH, 5 * s, 1.1f * s, brd);
                text(k.label, kx + kw / 2, fy + faceH / 2, std::min(F(10), keyH * .5f), tc, 1, 1, kw - 3 * s);
                if (k.homing) { Col hc = tc; hc.a = .9f; fillRR(kx + kw / 2 - 4 * s, fy + faceH - 4.5f * s, 8 * s, 1.6f * s, .8f * s, hc); }
                if (registerHits) addHit(id, kx, ky, kw, keyH);
                kx += kw + kg;
            }
        }
    };
    const bool useKeyCache = !anyKeyHot && !gClip && gCardCacheOK && gA >= .003f;
    bool blittedKeyDeck = false;
    if (useKeyCache) {
        const int pad = 3;
        const int tw = (int)std::ceil(chW) + 2 * pad, th = (int)std::ceil(chH) + 2 * pad;
        if (tw > 0 && th > 0 && tw <= 2048 && th <= 2048) {
            uint64_t sig = 1469598103934665603ULL;
            auto mixSig = [&](uint64_t v) { sig ^= v; sig *= 1099511628211ULL; };
            mixSig((uint64_t)lang); mixSig((uint64_t)shIdx);
            mixSig((uint64_t)std::llround(chW * 8.f)); mixSig((uint64_t)std::llround(chH * 8.f));
            mixSig((uint64_t)std::llround(keyH * 8.f)); mixSig((uint64_t)std::llround(s * 100.f));
            mixSig((uint64_t)gLiveHS.totalKeys);
            mixSig((uint64_t)TestHistoryPage::Embed::records().size());
            mixSig((uint64_t)(size_t)REN);
            if (!gKeyDeckTex || gKeyDeckSig != sig || gKeyDeckW != tw || gKeyDeckH != th) {
                if (gKeyDeckTex) { SDL_DestroyTexture(gKeyDeckTex); gKeyDeckTex = nullptr; }
                gKeyDeckTex = SDL_CreateTexture(REN, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, tw, th);
                if (gKeyDeckTex) {
                    gKeyDeckPremul = SDL_SetTextureBlendMode(gKeyDeckTex, SDL_ComposeCustomBlendMode(SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD, SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD));
                    if (!gKeyDeckPremul) SDL_SetTextureBlendMode(gKeyDeckTex, SDL_BLENDMODE_BLEND);
                    SDL_SetTextureScaleMode(gKeyDeckTex, SDL_SCALEMODE_NEAREST);
                    flushGeom();
                    SDL_Rect prevClip{}; bool hadClip = SDL_RenderClipEnabled(REN);
                    if (hadClip) SDL_GetRenderClipRect(REN, &prevClip);
                    if (SDL_SetRenderTarget(REN, gKeyDeckTex)) {
                        SDL_SetRenderClipRect(REN, nullptr);
                        SDL_SetRenderDrawColor(REN, 0, 0, 0, 0); SDL_RenderClear(REN);
                        float oldA = gA; gA = 1.f;
                        drawKeysAt((float)pad, (float)pad, false);
                        flushGeom();
                        gA = oldA;
                        SDL_SetRenderTarget(REN, nullptr);
                        if (hadClip) SDL_SetRenderClipRect(REN, &prevClip);
                        gKeyDeckW = tw; gKeyDeckH = th; gKeyDeckPad = pad; gKeyDeckSig = sig;
                    } else {
                        SDL_DestroyTexture(gKeyDeckTex); gKeyDeckTex = nullptr;
                        if (hadClip) SDL_SetRenderClipRect(REN, &prevClip);
                    }
                }
            }
            if (gKeyDeckTex) {
                flushGeom();
                Uint8 a = (Uint8)(clampf(gA, 0, 1) * 255.f + .5f);
                SDL_SetTextureAlphaMod(gKeyDeckTex, a);
                SDL_SetTextureColorMod(gKeyDeckTex, gKeyDeckPremul ? a : 255, gKeyDeckPremul ? a : 255, gKeyDeckPremul ? a : 255);
                SDL_FRect d{std::roundf(chX - (float)gKeyDeckPad), std::roundf(chY - (float)gKeyDeckPad), (float)gKeyDeckW, (float)gKeyDeckH};
                SDL_RenderTexture(REN, gKeyDeckTex, nullptr, &d);
                // Register all key hitboxes cheaply without re-submitting geometry.
                for (int r = 0; r < KeymapHeatmap::NUM_ROWS; r++) {
                    const auto& row = KeymapHeatmap::rowLayout(lang, shIdx, r);
                    float sumF = 0; for (auto& k : row) sumF += WIDE_FLEX[k.wide];
                    float unit = (rowW - kg * (row.size() - 1)) / std::max(1.f, sumF), kx = chX + 5 * s, ky = chY + 5 * s + r * (keyH + kg);
                    for (size_t c = 0; c < row.size(); c++) {
                        float kw = unit * WIDE_FLEX[row[c].wide];
                        addHit(ID_KEY + r * 20 + (int)c, kx, ky, kw, keyH);
                        kx += kw + kg;
                    }
                }
                blittedKeyDeck = true;
            }
        }
    }
    if (!blittedKeyDeck) drawKeysAt(chX, chY, true);
    {
        const auto& lg = KeymapHeatmap::legendItems();
        float lpx = F(9), lgap = 12 * s;
        float tot = 0; for (auto& l : lg) tot += 10 * s + textW(l.label, lpx) + lgap; tot -= lgap;
        if (tot > chW) { lpx = F(7.8f); lgap = 7 * s; tot = 0; for (auto& l : lg) tot += 9 * s + textW(l.label, lpx) + lgap; tot -= lgap; }
        float lx2 = x + w / 2 - std::min(tot, chW) / 2, ly = chY + chH + 14 * s;
        for (auto& l : lg) { circle(lx2 + 3.5f * s, ly, 3.0f * s, hx(l.dotRgb)); lx2 += 10 * s; lx2 += text(l.label, lx2, ly, lpx, hx(0xB6B9E6)) + lgap; }
    }
    return kh;
}

static float drawPart3HeaderAndGoal(float x, float y, float w, float t, float s) {
    auto F = [&](float px) { return FS(px); };
    float tw1 = text("Typing", x, y + 11 * s, F(18), WHITE);
    text(" History", x + tw1, y + 11 * s, F(18), mixc(WHITE, hx(0xC4B5FD), .85f));
    circle(x + 4 * s, y + 31 * s, 2.2f * s * (.85f + .15f * std::sin(t * 4)), hx(0xC084FC)); radial(x + 4 * s, y + 31 * s, 8 * s, hx(0xC084FC), .3f);
    text("Streaks, sessions & recent runs", x + 12 * s, y + 31 * s, F(10), TXT2, 0, 0, w - 12 * s);
    y += 48 * s; float sh_ = 36 * s;
    shadow(x, y, w, sh_, 10 * s, .5f); gcard(x, y, w, sh_, 10 * s, hx(0x182235, .85f), hx(0x0F172A, .9f), hx(0x334155), 1.2f);
    float lw0 = text("Daily goal", x + 12 * s, y + sh_ / 2, F(10), WHITE);
    int dgMin = gLiveHS.todayMin;
    std::string gt = fmt("%d / %d min", dgMin, gLiveHS.goalMin); float gtw = textW(gt, F(10.5f), 1);
    text(gt, x + w - 12 * s, y + sh_ / 2, F(10.5f), hx(0xE2E8F0), 1, 2);
    float bx0 = x + 12 * s + lw0 + 12 * s, bx1 = x + w - 12 * s - gtw - 12 * s, bw = std::max(10.f, bx1 - bx0), bh2 = 8 * s, by2 = y + sh_ / 2 - bh2 / 2;
    fillRR(bx0, by2, bw, bh2, bh2 / 2, hx(0xFFFFFF, .12f));
    float goalFrac = clampf((float)dgMin / std::max(1, gLiveHS.goalMin), 0.f, 1.f);
    float fw = goalFrac > 0.005f ? std::max(bh2, bw * goalFrac * easeExpo(t / .7f)) : 0.f;
    if (fw > 0.5f) fillRRGrad(bx0, by2, fw, bh2, bh2 / 2, hx(0xCBD5E1), hx(0x94A3B8));
    return y + sh_ + 8 * s;
}

static void drawPart3HeroCards(float x3, float y, float w3, float heroH, float g8, float s) {
    auto F = [&](float px) { return FS(px); };
    float cw3 = (w3 - 2 * g8) / 3.f; int stk = gLiveHS.streakDays;
    {
        float x = x3, h_ = hv(ID_VIEWALL); statGlass(x, y, cw3, heroH, 16 * s, h_);
        text("STREAK", x + cw3 / 2, y + 14 * s, F(10.5f), hx(0xE2E8F0), 0, 1);
        iconFlame(x + cw3 / 2, y + heroH * .40f, std::min(14 * s, cw3 * .11f), hx(0xF87171));
        text(fmt("%d Days", stk), x + cw3 / 2, y + heroH * .68f, F(17), WHITE, 0, 1, cw3 - 8 * s);
        text("View All", x + cw3 / 2, y + heroH - 12 * s, F(10.5f), mixc(hx(0xB4C0D6), WHITE, h_), 0, 1, cw3 - 8 * s);
        addHit(ID_VIEWALL, x, y, cw3, heroH);
    }
    {
        float x = x3 + cw3 + g8, lift = -1.5f * s * hv(ID_HOURS), yy = y + lift;
        statGlass(x, yy, cw3, heroH, 16 * s, hv(ID_HOURS));
        text("TOTAL HOURS", x + cw3 / 2, yy + 14 * s, F(10.5f), hx(0xE2E8F0), 0, 1, cw3 - 8 * s);
        iconClock(x + cw3 / 2, yy + heroH * .40f, std::min(14 * s, cw3 * .11f), hx(0xE2E8F0));
        text(fmt("%.1fh", gLiveHS.totalHours), x + cw3 / 2, yy + heroH * .68f, F(17), WHITE, 0, 1, cw3 - 8 * s);
        text("Practiced", x + cw3 / 2, yy + heroH - 12 * s, F(10.5f), hx(0xB4C0D6), 0, 1, cw3 - 8 * s); addHit(ID_HOURS, x, y, cw3, heroH);
    }
    {
        float x = x3 + 2 * (cw3 + g8), lift = -2.f * s * hv(ID_TESTS), yy = y + lift;
        statGlass(x, yy, cw3, heroH, 16 * s, hv(ID_TESTS));
        text("TESTS", x + cw3 / 2, yy + 14 * s, F(10.5f), hx(0xE2E8F0), 0, 1);
        iconChecklist(x + cw3 / 2, yy + heroH * .40f, std::min(14 * s, cw3 * .11f), hx(0xE2E8F0));
        text(fmt("%zu", TestHistoryPage::Embed::records().size()), x + cw3 / 2, yy + heroH * .68f, F(17), WHITE, 0, 1);
        text("Tests", x + cw3 / 2, yy + heroH - 12 * s, F(10.5f), hx(0xB4C0D6), 0, 1);
        addHit(ID_TESTS, x, y, cw3, heroH);
    }
}

static void drawPart3ProgressGraph(float x3, float y, float w3, float chartH3, float s) {
    auto F = [&](float px) { return FS(px); };
    glassPanel(x3, y, w3, chartH3, 15 * s, hx(0x94A3B8), 0.f);
    float px_ = 11 * s, py_ = 9 * s;
    text("Progress Graph", x3 + px_, y + py_ + 8 * s, F(11.5f), WHITE, 0, 0, w3 * .55f); text("Last 20 sessions", x3 + w3 - px_, y + py_ + 8 * s, F(10.4f), TXT2, 0, 2);
    float wTop = y + py_ + 16 * s + 6 * s, wBot = y + chartH3 - py_, innerW = w3 - 2 * px_, cg = 2.5f * s;
    float colW = (innerW - 19 * cg) / 20.f, barMaxH = (wBot - wTop) - 11 * s - 4 * s, base = wBot - 11 * s - 2 * s;
    fillRect(x3 + px_, wBot, innerW, 1, hx(0xFFFFFF, .10f));
    int maxBar = 30;
    for (int v : gLiveHS.last20Wpm) maxBar = std::max(maxBar, v);
    int hoverBar = -1;
    for (int i = 0; i < 20; i++) {
        int wv = (i < (int)gLiveHS.last20Wpm.size()) ? gLiveHS.last20Wpm[(size_t)i] : 0;
        float cx = x3 + px_ + i * (colW + cg), grow = easeExpo((barAnimClock - i * .015f) / .4f), hvv = hv(ID_BAR + i), bw = std::min(7.5f * s, colW * .7f), bx = cx + (colW - bw) / 2;
        float bh = std::max((float)wv / (float)maxBar * barMaxH * grow, wv == 0 ? 6 * s * grow : 0.f), by = base - bh - 2 * s * hvv;
        if (bh > .5f) {
            if (wv == 0) fillRR(bx, by, bw, bh, bw / 2, hx(0xFFFFFF, .16f));
            else fillRRGrad(bx, by, bw, bh, 2.5f * s, mixc(hx(0x38BDF8), hx(0x7DD3FC), hvv), mixc(hx(0x2563EB), hx(0x0284C7), hvv));
        }
        bool showLbl = (colW >= 18 * s) || (i % 2 == 0) || (i == 19) || (hoverId == ID_BAR + i);
        if (showLbl) text(fmt("%d", wv), cx + colW / 2, wBot - 5 * s, (wv >= 100) ? F(6.8f) : F(8.0f), wv ? hx(0xF1F5F9) : hx(0x94A3B8, .75f), 1, 1, colW * (colW >= 18 * s ? 1.f : 1.9f));
        addHit(ID_BAR + i, cx, wTop, colW, wBot - wTop); if (hoverId == ID_BAR + i) hoverBar = i;
    }
    if (hoverBar >= 0) {
        int wv = (hoverBar < (int)gLiveHS.last20Wpm.size()) ? gLiveHS.last20Wpm[(size_t)hoverBar] : 0;
        std::string tip = wv > 0 ? fmt("Session %d: %d WPM", hoverBar + 1, wv) : fmt("Session %d: No run", hoverBar + 1);
        float tw = textW(tip, F(9)) + 14 * s, tx = clampf(mx - tw / 2, x3, x3 + w3 - tw), ty = std::max(8 * s, my - 28 * s);
        card(tx, ty, tw, 20 * s, 6 * s, hx(0x0F172A, .95f), hx(0x94A3B8, .5f), 1); text(tip, tx + tw / 2, ty + 10 * s, F(9), WHITE, 0, 1);
    }
}

static std::string dateOnlyStr(const std::string& s) {
    size_t sp = s.find(' ');
    return sp == std::string::npos ? s : s.substr(0, sp);
}

static float drawPart3RecentTests(float x3, float y, float w3, float cardH, int maxShow, float s, bool phoneLayout = false) {
    auto F = [&](float px) { return FS(px); };
    text("Recent Tests", x3, y + 9 * s, F(12), WHITE);
    float vaw = textW("View All >", F(10)), vh = hv(ID_RECALL);
    text("View All >", x3 + w3, y + 9 * s, F(10), mixc(hx(0x38BDF8), WHITE, vh * .5f), 0, 2); addHit(ID_RECALL, x3 + w3 - vaw - 4 * s, y, vaw + 8 * s, 18 * s);
    y += 24 * s;
    const auto& recs = TestHistoryPage::Embed::records();
    const int recentCount = std::min(maxShow, (int)recs.size());
    if (recentCount == 0) {
        float emptyH = std::max(cardH * 2.2f, 120 * s);
        const Shape& sh = shapeRR(x3, y, w3, emptyH, 14 * s); CardStyle st;
        st.top = hx(0x111D33, .95f); st.bot = hx(0x0A1222, .97f); st.border = hx(0x38BDF8, .42f); st.hot = hx(0x38BDF8, .55f);
        st.ambient = hx(0, 0); st.ambK = 0.0f; st.flatBorder = true; st.bw = 1.35f; st.gloss = .05f; st.hairline = false;
        drawCard(sh, st, 0.0f, 0.0f);
        text("No tests recorded yet", x3 + w3 / 2, y + emptyH * .42f, F(12.5f), WHITE, 0, 1, w3 - 24 * s);
        text("Finish any Typing Test, Exam, or Sprint to view reviews & progress", x3 + w3 / 2, y + emptyH * .62f, F(9.2f), TXT2, 0, 1, w3 - 24 * s);
        return y + emptyH;
    }
    // Phone cards may be a bit shorter to fit without scrolling, so compress their internal rows proportionally.
    const float r1Off = phoneLayout ? std::min(21 * s, cardH * .26f) : 21 * s;
    const float divOff = phoneLayout ? std::min(39 * s, cardH * .48f) : 39 * s;
    const float lblOff = phoneLayout ? std::min(49 * s, cardH * .61f) : 49 * s;
    const float valOff = phoneLayout ? std::min(62 * s, cardH * .77f) : 62 * s;
    for (int i = 0; i < recentCount; i++) {
        const auto& rec = recs[i];
        float hvv = hv(ID_REVIEW + i);
        {   const Shape& sh = shapeRR(x3, y, w3, cardH, 14 * s); CardStyle st;
            st.top = phoneLayout ? hx(0x172640, 1.f) : hx(0x111D33, .95f);
            st.bot = phoneLayout ? hx(0x101A2E, 1.f) : hx(0x0A1222, .97f);
            st.border = hx(0x38BDF8, .45f); st.hot = hx(0x38BDF8, .65f);
            st.ambient = hx(0, 0); st.ambK = 0.0f; st.flatBorder = true; st.bw = 1.35f; st.gloss = phoneLayout ? 0.f : .05f; st.hairline = false;
            drawCard(sh, st, 0.0f, 0.0f); }
        float r1 = y + r1Off, rbw = textW("Review >", F(10.5f)) + 20 * s, rbh = 22 * s, rbx = x3 + w3 - 12 * s - rbw, rby = r1 - rbh / 2;
        text(rec.mode, x3 + 14 * s, r1, F(phoneLayout ? 12.0f : 13.5f), WHITE, phoneLayout ? 2 : 0, 0, rbx - x3 - 24 * s);
        if (hvv > .02f) glowRR(rbx, rby, rbw, rbh, rbh / 2, hx(0x38BDF8), 5 * s, .22f * hvv);
        fillRRGrad(rbx, rby, rbw, rbh, rbh / 2,
                   mixc(hx(0x0D3449, .94f), hx(0x155E75, .98f), hvv),
                   mixc(hx(0x0A2637, .94f), hx(0x0C4A6E, .98f), hvv));
        strokeRR(rbx, rby, rbw, rbh, rbh / 2, 1.1f * s, mixc(hx(0x38BDF8, .62f), hx(0x7DD3FC, .95f), hvv));
        text("Review >", rbx + rbw / 2, rby + rbh / 2, F(10.5f), mixc(hx(0xBAE6FD), WHITE, hvv * .75f), 0, 1);
        line(x3 + 14 * s, y + divOff, x3 + w3 - 14 * s, y + divOff, 1.f, hx(0xFFFFFF, .12f), false);
        const float innerW = w3 - 28 * s;
        const float colFrac[4] = {0.18f, 0.25f, 0.23f, 0.34f};
        const char* lbl[4] = {"WPM", "ACCURACY", "DURATION", "DATE"};
        float cx = x3 + 14 * s;
        for (int c = 0; c < 4; c++) {
            float cw = innerW * colFrac[c];
            text(lbl[c], cx, y + lblOff, F(9.8f), TXT2, 0, 0, cw - 3 * s);
            if (c == 0) text(rec.wpm, cx, y + valOff, F(11.5f), hx(0x7DD3FC), 1, 0, cw - 4 * s);
            else if (c == 1) {
                Col ac2 = rec.acc >= 90 ? hx(0x34D399) : rec.acc >= 85 ? hx(0x38BDF8) : hx(0xF0A868);
                text(fmt("%d%%", rec.acc), cx, y + valOff, F(11.5f), ac2, 1, 0, cw - 4 * s);
            } else text(c == 2 ? rec.dur : (phoneLayout ? dateOnlyStr(rec.date) : rec.date), cx, y + valOff, F(11.5f), WHITE, 1, 0, cw - 2 * s);
            cx += cw;
        }
        addHit(ID_REVIEW + i, rbx, rby, rbw, rbh);
        float cardBottom = y + cardH;
        y = cardBottom + 6 * s;
        if (i == recentCount - 1) return cardBottom;
    }
    return y;
}

static void drawPhoneBottomNav(float navX, float navY, float navW, float navH, float s) {
    auto F = [&](float px) { return FS(px); };
    const Shape& barSh = shapeRR(navX, navY, navW, navH, 24 * s);
    CardStyle bst;
    bst.top = hx(0x14213F, .97f); bst.bot = hx(0x060A17, .995f);
    bst.border = hx(0x5A78B4, .62f); bst.hot = hx(0xA8D8FF, .82f);
    bst.ambient = hx(0x38BDF8); bst.ambK = .11f; bst.bw = 1.4f; bst.gloss = .09f; bst.hairline = true;
    drawCard(barSh, bst, 0.f, 0.f);

    // Soft top sheen clipped strictly to the bar silhouette.
    {
        Shape rim = shapeClipRect(barSh, navX + 1.2f * s, navY + 1.2f * s, navX + navW - 1.2f * s, navY + navH * .48f);
        if (rim.cnt >= 3) shapeFill(rim, linG(0, navY + 1.2f * s, 0, navY + navH * .48f, A(WHITE, .075f), A(WHITE, 0.f)), false);
    }

    const float pad = 5.5f * s;
    const float slotW = (navW - 2 * pad) / 3.f;
    const float pillH = navH - 2 * pad;
    const float pillX = navX + pad + gPhoneTabAnim * slotW;
    const float pillY = navY + pad;

    const Col tabAccent[3] = {NEON, hx(0x38BDF8), hx(0xC084FC)};
    int i0 = std::clamp((int)gPhoneTabAnim, 0, 2);
    int i1 = std::clamp(i0 + 1, 0, 2);
    Col activeCol = mixc(tabAccent[i0], tabAccent[i1], gPhoneTabAnim - i0);

    const float pillR = pillH * .47f;
    const Shape& pillSh = shapeRR(pillX, pillY, slotW, pillH, pillR);
    shapeGlow(pillSh, 16 * s, activeCol, .28f, 0.f);
    sFillV(pillSh, A(activeCol, .30f), A(mixc(activeCol, hx(0x0B1020), .66f), .27f));
    {   // top gloss deeply clipped to the pill silhouette
        Shape gl = shapeClipRect(pillSh, pillX - 1, pillY - 1, pillX + slotW + 1, pillY + pillH * .54f);
        if (gl.cnt >= 3) shapeFill(gl, linG(0, pillY, 0, pillY + pillH * .54f, A(WHITE, .17f), A(WHITE, 0)), false);
    }
    sStroke(pillSh, 1.3f * s, A(activeCol, .72f));
    {   // subtle inner bevel ring following the pill silhouette
        const float inset = 1.6f * s;
        const Shape& inner = shapeRR(pillX + inset, pillY + inset, slotW - inset * 2.f, pillH - inset * 2.f,
                                     std::max(1.f, pillR - inset));
        sStroke(inner, .85f * s, A(WHITE, .10f));
    }

    static const char* kLabels[3] = {"Home", "Analysis", "History"};
    for (int i = 0; i < 3; i++) {
        float sx = navX + pad + i * slotW, scx = sx + slotW * 0.5f;
        float wgt = clampf(1.f - std::fabs(gPhoneTabAnim - (float)i), 0.f, 1.f);
        float hvv = hv(ID_NAV_TAB + i);
        float act = std::max(wgt, hvv * .50f);
        if (hvv > .01f && wgt < .35f) {
            const Shape& slotSh = shapeRR(sx + 2.2f * s, navY + pad + 1.4f * s, slotW - 4.4f * s,
                                          pillH - 2.8f * s, pillR * .92f);
            sFill(slotSh, hx(0xFFFFFF, .055f * hvv));
        }
        Col col = mixc(hx(0xBAC8DF), mixc(WHITE, tabAccent[i], .34f), act);
        Col icoCol = mixc(hx(0xB4C3DB), mixc(tabAccent[i], WHITE, .16f), std::max(wgt, hvv * .45f));
        float icx = scx, icy = navY + navH * 0.365f;
        if (act > .02f) radial(icx, icy, 22 * s, tabAccent[i], .18f * act);

        const float u = s * (0.97f + 0.06f * wgt);   // active icon grows a touch
        if (i == 0) {
            line(icx - 8.4f * u, icy + 1.0f * u, icx, icy - 6.8f * u, 2.0f * u, icoCol);
            line(icx, icy - 6.8f * u, icx + 8.4f * u, icy + 1.0f * u, 2.0f * u, icoCol);
            strokeRR(icx - 5.7f * u, icy - 0.2f * u, 11.4f * u, 8.2f * u, 1.8f * u, 1.8f * u, icoCol);
            fillRR(icx - 1.8f * u, icy + 3.2f * u, 3.6f * u, 4.4f * u, 1.0f * u, icoCol);
        } else if (i == 1) {
            float ab = icy + 6.8f * u;
            fillRR(icx - 7.6f * u, ab - 6.6f * u, 3.8f * u, 6.6f * u, 1.4f * u, icoCol);
            fillRR(icx - 1.9f * u, ab - 10.8f * u, 3.8f * u, 10.8f * u, 1.4f * u, icoCol);
            fillRR(icx + 3.8f * u, ab - 14.4f * u, 3.8f * u, 14.4f * u, 1.4f * u, icoCol);
        } else {
            ringC(icx, icy + 0.5f * u, 6.8f * u, 1.9f * u, icoCol);
            line(icx, icy + 0.5f * u, icx, icy - 3.4f * u, 1.7f * u, icoCol);
            line(icx, icy + 0.5f * u, icx + 3.6f * u, icy + 2.4f * u, 1.7f * u, icoCol);
            circle(icx, icy + 0.5f * u, 1.35f * u, icoCol);
        }
        text(kLabels[i], scx, navY + navH * 0.715f, F(10.8f), col, 0, 1);
        addHit(ID_NAV_TAB + i, sx, navY, slotW, navH);
    }
}

static void drawCalendarPopup(float anchorX, float anchorTop, float pw, float maxH, bool phoneModal, float s) {
    auto F = [&](float px) { return FS(px); };
    float oldA = gA; gA = calOpen;
    if (phoneModal) {
        fillRect(0, 0, W, H, hx(0x03050E, 0.58f));
        addHit(ID_CAL_BACKDROP, 0, 0, W, H);
    }
    float pad = 8 * s, cg = 2.5f * s;
    float cellW = (pw - 2 * pad - 6 * cg) / 7.f;
    static std::vector<std::pair<std::string, std::vector<int>>> groups;
    static size_t gCalCachedSize = (size_t)-1;
    static int gCalFirstKey = -1, gCalLastKey = -1;
    int fk = DAYS.empty() ? -1 : (DAYS.front().year * 10000 + DAYS.front().month * 100 + DAYS.front().day);
    int lk = DAYS.empty() ? -1 : (DAYS.back().year * 10000 + DAYS.back().month * 100 + DAYS.back().day);
    if (gCalCachedSize != DAYS.size() || gCalFirstKey != fk || gCalLastKey != lk) {
        groups.clear();
        for (int i = 0; i < (int)DAYS.size(); i++) {
            std::string key = fmt("%s %d", MONTHS[std::clamp(DAYS[i].month, 0, 11)], DAYS[i].year);
            if (groups.empty() || groups.back().first != key) groups.push_back({key, {}});
            groups.back().second.push_back(i);
        }
        gCalCachedSize = DAYS.size(); gCalFirstKey = fk; gCalLastKey = lk;
    }
    float rows = 0; for (auto& g : groups) rows += std::ceil(g.second.size() / 7.f);
    float cellH = std::min(cellW * .9f, 34 * s), headH = 20 * s, lblH = 12 * s, gp = 5 * s;
    float ph = pad * 2 + headH + gp + groups.size() * (lblH + gp) + rows * (cellH + cg);
    if (ph > maxH) {
        cellH = std::max(10 * s, cellH - (ph - maxH) / std::max(1.f, rows));
        ph = pad * 2 + headH + gp + groups.size() * (lblH + gp) + rows * (cellH + cg);
    }
    float pxx = phoneModal ? (W - pw) * 0.5f : anchorX;
    float pyy = phoneModal ? (H - ph) * 0.5f + (1 - calOpen) * 14 * s : anchorTop;
    shadow(pxx, pyy, pw, ph, 13 * s, .7f); card(pxx, pyy, pw, ph, 13 * s, hx(0xF1F5F9), hx(0xCBD5E1), 1.5f); addHit(ID_CALBLOCK, pxx, pyy, pw, ph);
    text("50-Day Calendar", pxx + pad + 2 * s, pyy + pad + headH / 2, F(10.5f), hx(0x0F172A), 1);
    float cbw = textW("Close", F(9.2f), 1) + 14 * s, cbh = 16 * s, cbx = pxx + pw - pad - cbw, cby = pyy + pad + (headH - cbh) / 2, chv = hv(ID_CALCLOSE);
    card(cbx, cby, cbw, cbh, 5 * s, mixc(hx(0xE2E8F0), hx(0xCBD5E1), chv), hx(0xCBD5E1), 1); text("Close", cbx + cbw / 2, cby + cbh / 2, F(9.2f), hx(0x1E293B), 1, 1); addHit(ID_CALCLOSE, cbx, cby, cbw, cbh);
    float yy = pyy + pad + headH + gp;
    for (auto& g : groups) {
        text(g.first, pxx + pad, yy + lblH / 2, F(8.6f), hx(0x334155), 1); yy += lblH + gp * .5f;
        for (size_t k = 0; k < g.second.size(); k++) {
            int di = g.second[k]; const TypingBackend::PracticeDay& d = DAYS[di];
            float cx = pxx + pad + (k % 7) * (cellW + cg), cy = yy + (k / 7) * (cellH + cg), h_ = hv(ID_CAL + di);
            card(cx, cy, cellW, cellH, 4 * s, d.done ? hx(0xECFDF5) : WHITE, mixc(d.done ? hx(0x6EE7B7) : hx(0xE2E8F0), hx(0x64748B), h_ * .6f), 1);
            float bsz = std::min(12 * s, cellH * .45f), bx = cx + (cellW - bsz) / 2, by = cy + cellH * .1f;
            card(bx, by, bsz, bsz, 2 * s, d.done ? hx(0x10B981) : hx(0xFEF2F2), d.done ? hx(0x059669) : hx(0xFCA5A5), 1);
            float mxc = bx + bsz / 2, myc = by + bsz / 2, u = bsz * .22f;
            if (d.done) { line(mxc - u, myc, mxc - u * .25f, myc + u * .8f, 1.5f * s, WHITE); line(mxc - u * .25f, myc + u * .8f, mxc + u, myc - u * .8f, 1.5f * s, WHITE); }
            else { line(mxc - u, myc - u, mxc + u, myc + u, 1.4f * s, hx(0xDC2626)); line(mxc + u, myc - u, mxc - u, myc + u, 1.4f * s, hx(0xDC2626)); }
            text(fmt("%d", DAYS[di].day), cx + cellW / 2, cy + cellH * .78f, clampf(cellH * .3f, 7 * s, 11 * s), d.done ? hx(0x065F46) : hx(0x475569), 1, 1);
            addHit(ID_CAL + di, cx, cy, cellW, cellH);
        }
        yy += std::ceil(g.second.size() / 7.f) * (cellH + cg) + gp * .5f;
    }
    gA = oldA;
}

// ============================================================================
//  One full frame
// ============================================================================
// ============================================================================
//  Custom Animated Launch Splash Screen (Phone Portrait + Tablet/Desktop)
// ============================================================================
static bool gSplashActive = true;
static bool gSplashForce = false;
static bool gSplashFreeze = false;
static float gSplashT = 0.f;
static constexpr float SPLASH_HOLD_END = 2.25f;
static constexpr float SPLASH_TOTAL = 2.80f;

static float easeOutBack(float t) {
    t = clampf(t, 0.f, 1.f);
    const float c1 = 1.70158f, c3 = c1 + 1.f;
    float u = t - 1.f;
    return 1.f + c3 * u * u * u + c1 * u * u;
}

static size_t utf8CodepointLen(const std::string& s) {
    size_t n = 0;
    for (unsigned char c : s) if ((c & 0xC0) != 0x80) n++;
    return n;
}

static std::string utf8TakeCodepoints(const std::string& s, size_t maxCp) {
    size_t i = 0, n = 0;
    while (i < s.size() && n < maxCp) {
        unsigned char c = (unsigned char)s[i];
        size_t step = (c < 0x80) ? 1 : ((c & 0xE0) == 0xC0 ? 2 : ((c & 0xF0) == 0xE0 ? 3 : 4));
        if (i + step > s.size()) break;
        i += step;
        n++;
    }
    return s.substr(0, i);
}

static void drawSplashBackdrop(float st, float s) {
    // Solid full-bleed base quad (alpha multiplied by gA for smooth fade-out over Home)
    SDL_Vertex qv[4] = {
        vtx(0.f, 0.f, BG), vtx(W, 0.f, BG),
        vtx(W, H, BG),     vtx(0.f, H, BG)
    };
    int qi[6] = {0, 1, 2, 0, 2, 3};
    geomRaw(qv, 4, qi, 6);

    // Rich drifting aurora nebula orbs (same palette as HUD background, softly boosted for launch)
    float introGlow = easeOut(st / 0.65f);
    float breath = 0.85f + 0.15f * std::sin(st * 1.4f);
    struct SOrb { float fx, fy, rad, op, sp, ph; Col c; };
    const SOrb orbs[5] = {
        {0.50f, 0.36f, 0.56f, 0.24f * introGlow * breath, 0.45f, 0.0f, hx(0x2B207A)},
        {0.82f, 0.20f, 0.48f, 0.22f * introGlow,          0.55f, 1.3f, hx(0x0891B2)},
        {0.16f, 0.72f, 0.52f, 0.20f * introGlow,          0.42f, 2.7f, hx(0x831843)},
        {0.84f, 0.82f, 0.46f, 0.16f * introGlow,          0.50f, 4.1f, hx(0x065F46)},
        {0.14f, 0.22f, 0.42f, 0.14f * introGlow,          0.38f, 5.2f, hx(0x312E81)}
    };
    float baseDim = std::max(W, H);
    for (const SOrb& o : orbs) {
        float ox = W * o.fx + std::sin(st * o.sp + o.ph) * 28.f * s;
        float oy = H * o.fy + std::cos(st * o.sp * 0.8f + o.ph) * 20.f * s;
        radial(ox, oy, baseDim * o.rad, o.c, o.op);
    }

    // Subtle radially-masked ambient dot field (crisp atmospheric depth, zero hard grid lines)
    float step = 38.f * s;
    float cxm = W * 0.5f, cym = H * 0.39f;
    float maxR = std::min(W, H) * 0.62f;
    if (step >= 18.f) {
        float cols = std::ceil(W / step), rows = std::ceil(H / step);
        float sx0 = (W - cols * step) * 0.5f, sy0 = (H - rows * step) * 0.5f;
        for (float y = sy0; y <= H + 1.f; y += step) {
            for (float x = sx0; x <= W + 1.f; x += step) {
                float d = std::hypot(x - cxm, y - cym) / std::max(1.f, maxR);
                if (d >= 1.f) continue;
                float fade = (1.f - d) * (1.f - d) * introGlow;
                if (fade < 0.03f) continue;
                circle(x, y, 1.15f * s, hx(0x94A3B8, 0.16f * fade));
            }
        }
    }

    // Gentle rising neon sparks
    for (int i = 0; i < 24; i++) {
        float fi = (float)i;
        float seedX = std::fmod(std::sin(fi * 127.1f + 311.7f) * 43758.5453f, 1.f);
        if (seedX < 0) seedX += 1.f;
        float seedY = std::fmod(std::sin(fi * 269.5f + 183.3f) * 43758.5453f, 1.f);
        if (seedY < 0) seedY += 1.f;
        float speed = 0.035f + 0.045f * std::fmod(fi * 0.37f, 1.f);
        float py = std::fmod(seedY - st * speed + 4.f, 1.f);
        float px = seedX + std::sin(st * (0.7f + 0.3f * std::fmod(fi, 3.f)) + fi) * 0.018f;
        float edgeFade = std::sin(py * PI);
        float tw = 0.45f + 0.55f * std::sin(st * (2.2f + 0.5f * std::fmod(fi, 4.f)) + fi * 1.9f);
        float pa = introGlow * edgeFade * tw * 0.55f;
        if (pa < 0.03f) continue;
        Col pc = (i % 4 == 0) ? CYAN : (i % 4 == 1) ? VIOLET : (i % 4 == 2) ? MAGENTA : NEON;
        float pr = (1.1f + 1.3f * std::fmod(fi * 0.61f, 1.f)) * s;
        radial(px * W, py * H, pr * 3.8f, pc, pa * 0.38f);
        circle(px * W, py * H, pr, A(mixc(pc, WHITE, 0.45f), pa));
    }
}

static void drawSplashScreen(float st, float s, bool phoneUi, float exitFrac) {
    const float oldA = gA;
    // Two-stage cinematic exit: foreground emblem/text fades out swiftly into dark aurora first,
    // then the dark backdrop dissolves cleanly into Home — zero ghosted text over bright Home cards.
    const float fgExit = easeOut(clampf(exitFrac / 0.46f, 0.f, 1.f));
    const float bgExitRaw = clampf((exitFrac - 0.16f) / 0.84f, 0.f, 1.f);
    const float bgExit = bgExitRaw * bgExitRaw * (3.f - 2.f * bgExitRaw);
    const float bgAlpha = clampf(1.f - bgExit, 0.f, 1.f);
    const float alpha = clampf(1.f - fgExit, 0.f, 1.f);
    if (bgAlpha <= 0.002f) return;

    gA = bgAlpha;
    drawSplashBackdrop(st, s);
    if (alpha <= 0.002f) {
        gClip = nullptr;
        gA = oldA;
        flushGeom();
        return;
    }

    const float cx = W * 0.5f;
    const float cy = phoneUi ? H * 0.38f : H * 0.36f;
    const float baseES = clampf(phoneUi ? std::min(W * 0.46f, 196.f * s) : std::min(H * 0.30f, 224.f * s), 120.f * s, 232.f * s);
    const float enter = clampf((st - 0.04f) / 0.58f, 0.f, 1.f);
    const float scale = lerpf(0.76f, 1.f, easeOutBack(enter)) * lerpf(1.f, 1.06f, fgExit);
    const float eSize = baseES * scale;
    const float u = eSize / 184.f;
    const float pulse = 0.5f + 0.5f * std::sin(st * 3.1f);
    const float embA = easeOut(clampf(st / 0.30f, 0.f, 1.f));

    // ---- Expanding pulse wave + counter-rotating orbital energy rings ----
    gA = alpha * embA;
    radial(cx, cy, eSize * 1.18f, mixc(CYAN, VIOLET, 0.45f + 0.25f * std::sin(st * 1.8f)), 0.16f + 0.05f * pulse);
    radial(cx, cy, eSize * 0.78f, mixc(VIOLET, MAGENTA, 0.35f + 0.25f * std::cos(st * 1.5f)), 0.14f);

    if (st < 1.25f) {
        float wp = clampf((st - 0.05f) / 1.10f, 0.f, 1.f);
        float wr = eSize * lerpf(0.45f, 1.16f, easeOut(wp));
        float wa = (1.f - wp) * (1.f - wp) * 0.34f;
        if (wa > 0.005f) {
            annulus(cx, cy, wr - 2.0f * u, wr, 0.f, 2.f * PI, [&](float) { return hx(0x67E8F9, wa); });
        }
    }

    const float outerR = eSize * 0.70f;
    const float rotCW = st * 0.65f;
    for (int seg = 0; seg < 6; seg++) {
        float a0 = rotCW + seg * (2.f * PI / 6.f) + 0.12f;
        float a1 = rotCW + (seg + 1) * (2.f * PI / 6.f) - 0.36f;
        Col sc0 = (seg % 3 == 0) ? CYAN : (seg % 3 == 1 ? VIOLET : MAGENTA);
        annulus(cx, cy, outerR - 1.6f * u, outerR, a0, a1, [&](float a) {
            float f = clampf((a - a0) / std::max(0.01f, a1 - a0), 0.f, 1.f);
            return A(sc0, 0.08f + 0.38f * std::sin(f * PI));
        });
    }
    const float innerR = eSize * 0.625f;
    const float rotCCW = -st * 1.15f;
    annulus(cx, cy, innerR - 1.8f * u, innerR, rotCCW, rotCCW + 1.85f, [&](float a) {
        float f = clampf((a - rotCCW) / 1.85f, 0.f, 1.f);
        return A(mixc(CYAN, MAGENTA, f), std::sin(f * PI) * 0.68f);
    });
    annulus(cx, cy, innerR - 1.8f * u, innerR, rotCCW + PI, rotCCW + PI + 1.65f, [&](float a) {
        float f = clampf((a - (rotCCW + PI)) / 1.65f, 0.f, 1.f);
        return A(mixc(VIOLET, NEON, f), std::sin(f * PI) * 0.52f);
    });

    // ---- Hero Obsidian Glass Squircle Emblem (card-rendering-rules compliant) ----
    const float ex = cx - eSize * 0.5f, ey = cy - eSize * 0.5f;
    const Shape& heroSh = shapeRR(ex, ey, eSize, eSize, eSize * 0.27f);
    const float borderSpin = st * 1.35f;
    auto rimCol = [&](float px, float py) {
        float ang = std::atan2(py - cy, px - cx) - borderSpin;
        float tNorm = std::fmod(ang / (2.f * PI) + 10.f, 1.f);
        if (tNorm < 0.33f) return mixc(CYAN, VIOLET, tNorm / 0.33f);
        if (tNorm < 0.66f) return mixc(VIOLET, MAGENTA, (tNorm - 0.33f) / 0.33f);
        return mixc(MAGENTA, NEON, (tNorm - 0.66f) / 0.34f);
    };
    shapeGlow(heroSh, 22.f * u, mixc(CYAN, VIOLET, 0.5f + 0.35f * std::sin(st * 1.8f)), 0.22f + 0.08f * pulse, 2.f * u);
    sFillV(heroSh, hx(0x141D40, 0.96f), hx(0x070B18, 0.99f));

    // Clip all interior artwork strictly inside the squircle silhouette
    gClip = &heroSh;
    radial(cx + 38.f * u, cy - 38.f * u, 95.f * u, CYAN, 0.14f);
    radial(cx - 42.f * u, cy + 48.f * u, 95.f * u, MAGENTA, 0.12f);
    radial(cx, cy + 52.f * u, 70.f * u, VIOLET, 0.12f);
    {
        Shape gl = shapeClipRect(heroSh, ex - 1.f, ey - 1.f, ex + eSize + 1.f, ey + eSize * 0.44f);
        if (gl.cnt >= 3) shapeFill(gl, linG(0, ey, 0, ey + eSize * 0.44f, A(WHITE, 0.11f), A(WHITE, 0.f)), false);
    }

    // ---- Velocity streaks (left of speedometer arc) ----
    const float streakIn = easeOut(clampf((st - 0.16f) / 0.45f, 0.f, 1.f));
    struct Streak { float y, len, w, ph; Col c; };
    const Streak streaks[4] = {
        {-51.f, 52.f, 2.8f, 0.0f, hx(0x38BDF8)},
        {-40.f, 64.f, 3.0f, 0.8f, hx(0x6366F1)},
        {-29.f, 46.f, 2.6f, 1.6f, hx(0x00F2FE)},
        {-18.f, 56.f, 2.4f, 2.3f, hx(0x9D4EDD)}
    };
    for (int i = 0; i < 4; i++) {
        const Streak& sk = streaks[i];
        float wave = 0.72f + 0.28f * std::sin(st * 4.5f + sk.ph);
        float drift = std::sin(st * 3.0f + sk.ph) * 4.f * u;
        float lx1 = cx - 10.f * u + drift;
        float lx0 = lx1 - sk.len * u * streakIn;
        float ly = cy + sk.y * u;
        line(lx0, ly, lx1, ly, sk.w * u, A(sk.c, (0.28f + 0.34f * wave) * streakIn), true);
        circle(lx1, ly, sk.w * 0.65f * u, A(mixc(sk.c, WHITE, 0.45f), 0.75f * streakIn * wave));
    }

    // ---- Speedometer / WPM Arc Gauge ----
    const float gcx = cx + 22.f * u, gcy = cy - 16.f * u;
    const float grOut = 38.f * u, grIn = 30.f * u;
    const float gaStart = -168.f * PI / 180.f, gaEnd = -12.f * PI / 180.f;
    const float gaugeFill = easeOut(clampf((st - 0.14f) / 1.15f, 0.f, 1.f));
    const float flutter = (st > 1.25f) ? std::sin(st * 9.5f) * 0.03f : 0.f;
    const float needleT = clampf(gaugeFill * 0.88f + flutter, 0.05f, 0.96f);
    const int segs = 8;
    const float segGap = 0.048f;
    const float segSpan = (gaEnd - gaStart - segGap * (segs - 1)) / segs;
    for (int i = 0; i < segs; i++) {
        float sa0 = gaStart + i * (segSpan + segGap);
        float sa1 = sa0 + segSpan;
        float frac = (float)i / (float)(segs - 1);
        Col sc = (frac < 0.35f) ? mixc(hx(0x2563EB), CYAN, frac / 0.35f)
               : (frac < 0.70f) ? mixc(CYAN, VIOLET, (frac - 0.35f) / 0.35f)
                                : mixc(VIOLET, MAGENTA, (frac - 0.70f) / 0.30f);
        float lit = clampf((needleT * (float)segs - (float)i) * 1.4f, 0.f, 1.f);
        annulus(gcx, gcy, grIn, grOut, sa0, sa1, [&](float) {
            return mixc(hx(0x1E293B, 0.75f), A(sc, 0.98f), lit);
        });
        if (lit > 0.2f) {
            float midA = 0.5f * (sa0 + sa1), midR = 0.5f * (grIn + grOut);
            radial(gcx + std::cos(midA) * midR, gcy + std::sin(midA) * midR, 11.f * u, sc, 0.26f * lit);
        }
    }
    const float nAng = lerpf(gaStart + 0.08f, gaEnd - 0.10f, needleT);
    const float nLen = 28.f * u;
    const float nx1 = gcx + std::cos(nAng) * nLen, ny1 = gcy + std::sin(nAng) * nLen;
    line(gcx, gcy, nx1, ny1, 4.2f * u, hx(0x00F2FE, 0.26f), true);
    line(gcx, gcy, nx1, ny1, 2.3f * u, WHITE, true);
    circle(gcx, gcy, 5.4f * u, hx(0x090F22, 1.f));
    ringC(gcx, gcy, 5.4f * u, 1.9f * u, CYAN);
    circle(gcx, gcy, 2.0f * u, WHITE);

    // ---- Sleek Mechanical Mini-Keyboard (Live typing cascade!) ----
    const float kw = 140.f * u, kh = 66.f * u;
    const float kx = cx - kw * 0.5f, ky = cy - 1.f * u;
    const Shape& kbSh = shapeRR(kx, ky, kw, kh, 12.f * u);
    shapeGlow(kbSh, 10.f * u, mixc(CYAN, VIOLET, 0.5f), 0.18f, 2.f * u);
    sFillV(kbSh, hx(0x101A36, 0.97f), hx(0x080D1F, 0.99f));
    sStroke(kbSh, 1.25f * u, hx(0x6488BE, 0.52f));

    // Repeating keystroke cascade across all 13 letters ("TYPING MAESTRO")
    const char* row1[6] = {"T", "Y", "P", "I", "N", "G"};
    const char* row2[7] = {"M", "A", "E", "S", "T", "R", "O"};
    auto drawKeyCap = [&](float x, float y, float w, float h, const char* lbl, int idx) {
        float cycle = std::fmod(std::max(0.f, st - 0.26f), 2.1f);
        float strikeT = 0.085f * (float)idx;
        float dist = std::fabs(cycle - strikeT);
        float hit = (st >= 0.26f && dist < 0.24f) ? (1.f - dist / 0.24f) : 0.f;
        hit = hit * hit;
        Col acc = (idx % 4 == 0) ? CYAN : (idx % 4 == 1) ? VIOLET : (idx % 4 == 2) ? MAGENTA : NEON;
        float py = y + hit * 1.6f * u;
        if (hit > 0.05f) {
            radial(x + w * 0.5f, py + h * 0.5f, w * 0.95f, acc, 0.42f * hit);
        }
        const Shape& ksh = shapeRR(x, py, w, h, 3.4f * u);
        Col kTop = mixc(hx(0x22325A, 0.98f), mixc(acc, WHITE, 0.22f), hit);
        Col kBot = mixc(hx(0x14203E, 0.98f), acc, hit);
        sFillV(ksh, kTop, kBot);
        sStroke(ksh, 0.9f * u, mixc(hx(0x7DA2D8, 0.38f), WHITE, hit * 0.72f));
        Col txtC = mixc(hx(0xE2E8F0, 0.94f), hx(0x050712, 1.f), hit * 0.95f);
        text(lbl, x + w * 0.5f, py + h * 0.5f + 0.2f * u, std::max(8.f, 9.2f * u), txtC, 0, 1);
    };

    const float k1w = 18.4f * u, k1h = 15.8f * u, k1g = 3.2f * u;
    const float r1x0 = cx - (6 * k1w + 5 * k1g) * 0.5f, r1y = ky + 7.5f * u;
    for (int i = 0; i < 6; i++) drawKeyCap(r1x0 + i * (k1w + k1g), r1y, k1w, k1h, row1[i], i);

    const float k2w = 15.8f * u, k2h = 15.8f * u, k2g = 2.7f * u;
    const float r2x0 = cx - (7 * k2w + 6 * k2g) * 0.5f, r2y = r1y + k1h + 3.6f * u;
    for (int i = 0; i < 7; i++) drawKeyCap(r2x0 + i * (k2w + k2g), r2y, k2w, k2h, row2[i], 6 + i);

    // Spacebar with travelling neon energy bar
    const float sbw = 88.f * u, sbh = 10.f * u, sbx = cx - sbw * 0.5f, sby = r2y + k2h + 5.f * u;
    const Shape& sbSh = shapeRR(sbx, sby, sbw, sbh, sbh * 0.5f);
    sFillV(sbSh, hx(0x1D2C52, 0.96f), hx(0x121B36, 0.98f));
    sStroke(sbSh, 0.9f * u, hx(0x6488BE, 0.42f));
    float barP = 0.5f + 0.5f * std::sin(st * 2.9f);
    float pillW = 36.f * u, pillX = sbx + 6.f * u + (sbw - 12.f * u - pillW) * barP;
    const Shape& spGlow = shapeRR(pillX, sby + 3.2f * u, pillW, 3.6f * u, 1.8f * u);
    shapeGlow(spGlow, 4.f * u, mixc(CYAN, MAGENTA, barP), 0.36f, 0.f);
    shapeFill(spGlow, linG(pillX, sby, pillX + pillW, sby, CYAN, MAGENTA), true);

    gClip = nullptr;
    shapeStroke(heroSh, 2.3f * u, rimCol);

    // ---- Brand Wordmark ("TYPING MAESTRO") ----
    const float titleEnter = easeOut(clampf((st - 0.24f) / 0.48f, 0.f, 1.f));
    const float titleY = cy + eSize * 0.5f + (phoneUi ? 54.f * s : 46.f * s) + lerpf(15.f * s, 0.f, titleEnter);
    const float titlePx = phoneUi ? FS(25.f) : FS(29.f);
    gA = alpha * titleEnter;
    radial(cx, titleY, (phoneUi ? 150.f : 200.f) * s, mixc(CYAN, VIOLET, 0.5f), 0.14f);
    float w1 = textW("TYPING ", titlePx, 0);
    float w2 = textW("MAESTRO", titlePx, 0);
    float tx0 = cx - (w1 + w2) * 0.5f;
    text("TYPING ", tx0, titleY, titlePx, WHITE, 0, 0);
    text("MAESTRO", tx0 + w1, titleY, titlePx, mixc(CYAN, hx(0xC084FC), 0.34f + 0.16f * std::sin(st * 2.3f)), 0, 0);

    // ---- Expanding tapered gradient divider + center diamond ----
    const float divEnter = easeExpo(clampf((st - 0.40f) / 0.54f, 0.f, 1.f));
    const float divY = titleY + (phoneUi ? 26.f * s : 24.f * s);
    const float halfDiv = (phoneUi ? 84.f * s : 108.f * s) * divEnter;
    if (halfDiv > 12.f * s) {
        const float dh = 2.0f * s;
        const float lx0 = cx - halfDiv, lx1 = cx - 9.f * s;
        const Shape& dl = shapeRR(lx0, divY - dh * 0.5f, lx1 - lx0, dh, dh * 0.5f);
        shapeFill(dl, [&](float px, float) {
            float f = clampf((px - lx0) / std::max(1.f, lx1 - lx0), 0.f, 1.f);
            return A(mixc(hx(0x2563EB), CYAN, f), f * 0.92f * divEnter);
        }, true);
        const float rx0 = cx + 9.f * s, rx1 = cx + halfDiv;
        const Shape& dr = shapeRR(rx0, divY - dh * 0.5f, rx1 - rx0, dh, dh * 0.5f);
        shapeFill(dr, [&](float px, float) {
            float f = clampf((px - rx0) / std::max(1.f, rx1 - rx0), 0.f, 1.f);
            return A(mixc(VIOLET, MAGENTA, f), (1.f - f) * 0.92f * divEnter);
        }, true);
        radial(cx, divY, 13.f * s, CYAN, 0.32f * divEnter);
        Shape dm = rrRot(cx, divY, 5.8f * s, 5.8f * s, 1.2f * s, PI * 0.25f);
        sFill(dm, mixc(CYAN, WHITE, 0.38f));
    }

    // ---- Live Typewriter Subtitle ----
    const std::string subFull = "Precision  \xE2\x80\xA2  Speed  \xE2\x80\xA2  Mastery";
    const size_t totalCp = utf8CodepointLen(subFull);
    const float typeFrac = clampf((st - 0.54f) / 1.05f, 0.f, 1.f);
    const size_t showCp = (size_t)std::lround(typeFrac * (float)totalCp);
    const std::string subShown = utf8TakeCodepoints(subFull, showCp);
    const float subY = divY + (phoneUi ? 24.f * s : 22.f * s);
    const float subPx = phoneUi ? FS(11.4f) : FS(12.2f);
    const float subA = easeOut(clampf((st - 0.48f) / 0.28f, 0.f, 1.f));
    gA = alpha * subA;
    if (!subShown.empty()) {
        float sw = textW(subShown, subPx, 2);
        float sx = cx - sw * 0.5f;
        text(subShown, sx, subY, subPx, hx(0xCBD5E1, 0.92f), 2, 0);
        bool cursorOn = (typeFrac < 1.f) || (std::fmod(st * 2.6f, 1.f) < 0.55f);
        if (cursorOn) {
            float curX = sx + sw + 6.5f * s;
            radial(curX, subY, 9.f * s, NEON, 0.28f);
            fillRR(curX - 1.f * s, subY - 7.f * s, 2.f * s, 14.f * s, 1.f * s, NEON);
        }
    }

    // ---- Bottom Neon Progress Bar + Status ----
    const float barEnter = easeOut(clampf((st - 0.16f) / 0.42f, 0.f, 1.f));
    const float barW = phoneUi ? std::min(W * 0.72f, 272.f * s) : std::min(W * 0.34f, 360.f * s);
    const float barH = 6.2f * s;
    const float barX = cx - barW * 0.5f;
    const float barY = phoneUi ? H * 0.79f : H * 0.78f;
    const float progRaw = clampf((st - 0.10f) / 2.02f, 0.f, 1.f);
    const float prog = progRaw * progRaw * (3.f - 2.f * progRaw);
    const char* statusMsg = (prog < 0.38f) ? "Warming up keys..."
                          : (prog < 0.82f) ? "Calibrating engine..."
                                           : "Ready to type";
    gA = alpha * barEnter;
    text(statusMsg, barX, barY - 14.f * s, FS(9.6f), hx(0x94A3B8, 0.90f), 2, 0);
    text(fmt("%d%%", (int)std::lround(prog * 100.f)), barX + barW, barY - 14.f * s, FS(9.6f),
         prog >= 0.99f ? NEON : CYAN, 0, 2);

    const Shape& trackSh = shapeRR(barX, barY, barW, barH, barH * 0.5f);
    sFillV(trackSh, hx(0x0E162B, 0.92f), hx(0x0A1020, 0.95f));
    sStroke(trackSh, 1.f * s, hx(0x475569, 0.44f));
    if (prog > 0.01f) {
        float fw = std::max(barH, barW * prog);
        const Shape& fillSh = shapeRR(barX, barY, fw, barH, barH * 0.5f);
        shapeGlow(fillSh, 7.f * s, mixc(CYAN, MAGENTA, prog), 0.24f, 0.f);
        shapeFill(fillSh, [&](float px, float) {
            float uBar = clampf((px - barX) / std::max(1.f, barW), 0.f, 1.f);
            if (uBar < 0.42f) return mixc(CYAN, VIOLET, uBar / 0.42f);
            if (uBar < 0.78f) return mixc(VIOLET, MAGENTA, (uBar - 0.42f) / 0.36f);
            return mixc(MAGENTA, NEON, (uBar - 0.78f) / 0.22f);
        }, true);
        float tipX = barX + fw - barH * 0.35f;
        float tipY = barY + barH * 0.5f;
        radial(tipX, tipY, 13.f * s, mixc(CYAN, WHITE, 0.35f), 0.48f);
        circle(tipX, tipY, barH * 0.48f, WHITE);
    }

    // ---- Subtle skip hint ----
    const float hintA = easeOut(clampf((st - 0.60f) / 0.45f, 0.f, 1.f)) * (1.f - fgExit);
    if (hintA > 0.01f) {
        gA = alpha * hintA;
        text("Tap anywhere to skip", cx, H - (phoneUi ? 38.f * s : 32.f * s), FS(9.2f), hx(0x94A3B8, 0.58f), 2, 1);
    }

    gClip = nullptr;
    gA = oldA;
    flushGeom();
}

// ============================================================================
//  Mandatory First-Launch Profile Name Prompt
// ============================================================================
static bool gNamePromptOpen = false;
static bool gNamePromptForceOpen = false;
static bool gNamePromptFocused = false;
static bool gNamePromptAutoFocusDone = false;
static std::string gNamePromptText;
static std::string gNamePromptErr;
static float gNamePromptOpenT = 0.f;
static float gNamePromptShake = 0.f;
static SDL_FRect gNamePromptCardR{0, 0, 0, 0};
static SDL_FRect gNamePromptInputR{0, 0, 0, 0};
static SDL_FRect gNamePromptBtnR{0, 0, 0, 0};

static std::string sanitizePromptName(const std::string& raw, size_t maxCp = 20) {
    std::string clean;
    clean.reserve(raw.size());
    size_t n = raw.size(), cps = 0;
    for (size_t i = 0; i < n;) {
        unsigned char c = (unsigned char)raw[i];
        if (c < 0x20 || c == 0x7F) { ++i; continue; }
        size_t len = 1;
        if (c >= 0x80) {
            if ((c & 0xE0) == 0xC0 && i + 1 < n && ((unsigned char)raw[i + 1] & 0xC0) == 0x80) len = 2;
            else if ((c & 0xF0) == 0xE0 && i + 2 < n && ((unsigned char)raw[i + 1] & 0xC0) == 0x80 && ((unsigned char)raw[i + 2] & 0xC0) == 0x80) len = 3;
            else if ((c & 0xF8) == 0xF0 && i + 3 < n && ((unsigned char)raw[i + 1] & 0xC0) == 0x80 && ((unsigned char)raw[i + 2] & 0xC0) == 0x80 && ((unsigned char)raw[i + 3] & 0xC0) == 0x80) len = 4;
            else { ++i; continue; }
        }
        if (cps >= maxCp) break;
        clean.append(raw, i, len);
        ++cps;
        i += len;
    }
    size_t b = 0;
    while (b < clean.size() && clean[b] == ' ') ++b;
    size_t e = clean.size();
    while (e > b && clean[e - 1] == ' ') --e;
    return clean.substr(b, e - b);
}

static void appendPromptName(const char* utf8) {
    if (!utf8 || !*utf8) return;
    size_t curCp = utf8CodepointLen(gNamePromptText);
    const std::string src(utf8);
    for (size_t i = 0; i < src.size() && curCp < 20;) {
        unsigned char c = (unsigned char)src[i];
        if (c < 0x20 || c == 0x7F) { ++i; continue; }
        size_t len = 1;
        if (c >= 0x80) {
            if ((c & 0xE0) == 0xC0 && i + 1 < src.size() && ((unsigned char)src[i + 1] & 0xC0) == 0x80) len = 2;
            else if ((c & 0xF0) == 0xE0 && i + 2 < src.size() && ((unsigned char)src[i + 1] & 0xC0) == 0x80 && ((unsigned char)src[i + 2] & 0xC0) == 0x80) len = 3;
            else if ((c & 0xF8) == 0xF0 && i + 3 < src.size() && ((unsigned char)src[i + 1] & 0xC0) == 0x80 && ((unsigned char)src[i + 2] & 0xC0) == 0x80 && ((unsigned char)src[i + 3] & 0xC0) == 0x80) len = 4;
            else { ++i; continue; }
        }
        gNamePromptText.append(src, i, len);
        ++curCp;
        i += len;
    }
    gNamePromptErr.clear();
}

static void popPromptNameChar() {
    while (!gNamePromptText.empty()) {
        unsigned char b = (unsigned char)gNamePromptText.back();
        gNamePromptText.pop_back();
        if ((b & 0xC0) != 0x80) break;
    }
    gNamePromptErr.clear();
}

static void focusNamePrompt(bool on) {
    gNamePromptFocused = on;
    if (!WIN) return;
    if (on) {
        if (gNamePromptInputR.w > 1.f && gNamePromptInputR.h > 1.f) {
            SDL_Rect area{(int)std::lround(gNamePromptInputR.x), (int)std::lround(gNamePromptInputR.y),
                          std::max(1, (int)std::lround(gNamePromptInputR.w)),
                          std::max(1, (int)std::lround(gNamePromptInputR.h))};
            SDL_SetTextInputArea(WIN, &area, 0);
        }
        SDL_StartTextInput(WIN);
    } else {
        SDL_StopTextInput(WIN);
    }
}

static void submitNamePrompt() {
    std::string clean = sanitizePromptName(gNamePromptText, 20);
    if (clean.empty()) {
        gNamePromptErr = "Please enter your name to continue";
        gNamePromptShake = 1.f;
        focusNamePrompt(true);
        return;
    }
    ProfilePage::Embed::setUserName(clean);
    gNamePromptOpen = false;
    gNamePromptForceOpen = false;
    gNamePromptFocused = false;
    gNamePromptErr.clear();
    if (WIN) SDL_StopTextInput(WIN);
}

static bool ptInFRect(const SDL_FRect& r, float x, float y) {
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

static void drawNamePromptOverlay(float t, float dt, float s, bool phoneUi) {
    if (!gNamePromptOpen) return;
    gNamePromptOpenT = clampf(gNamePromptOpenT + dt * 4.5f, 0.f, 1.f);
    if (gNamePromptShake > 0.f) gNamePromptShake = std::max(0.f, gNamePromptShake - dt * 3.2f);
    const float e = easeOut(gNamePromptOpenT);
    const float oldA = gA;
    auto F = [&](float px) { return FS(px); };

    gA = oldA * e;
    fillRect(0.f, 0.f, W, H, hx(0x030714, 0.76f));

    const float mw = phoneUi ? std::min(W - 28.f * s, 392.f * s) : std::min(W - 48.f * s, 446.f * s);
    const float pad = 22.f * s;
    const float hdrH = 46.f * s;
    const float lblH = 18.f * s;
    const float inH = 46.f * s;
    const float msgH = 22.f * s;
    const float btnH = 46.f * s;
    const float mh = pad + hdrH + 18.f * s + lblH + 6.f * s + inH + 8.f * s + msgH + 12.f * s + btnH + pad;
    const float shakeX = (gNamePromptShake > 0.f) ? std::sin(gNamePromptShake * 26.f) * 8.f * s * gNamePromptShake : 0.f;
    const float mx0 = (W - mw) * 0.5f + shakeX;
    const float baseMy = phoneUi
        ? std::clamp(H * 0.18f, 22.f * s, std::max(22.f * s, (H - mh) * 0.42f))
        : (H - mh) * 0.5f;
    const float my0 = baseMy + (1.f - e) * 16.f * s;

    gNamePromptCardR = SDL_FRect{mx0, my0, mw, mh};

    const Shape& cardSh = shapeRR(mx0, my0, mw, mh, 20.f * s);
    CardStyle cs;
    cs.top = hx(0x162246, 0.98f);
    cs.bot = hx(0x090E1F, 0.99f);
    cs.border = hx(0x38BDF8, 0.65f);
    cs.hot = hx(0x5EEAD4, 0.88f);
    cs.ambient = CYAN;
    cs.ambK = 0.24f;
    cs.bw = 1.5f;
    cs.gloss = 0.08f;
    cs.hairline = true;
    drawCardLive(cardSh, cs, 0.10f, 0.f);

    // Header: avatar emblem + welcome title
    float ar = hdrH * 0.5f;
    float acx = mx0 + pad + ar, acy = my0 + pad + ar;
    radial(acx, acy, ar * 2.0f, NEON, 0.16f);
    circle(acx, acy, ar, hx(0x0B1024));
    float spin = t * 1.1f;
    annulus(acx, acy, ar - 3.f * s, ar, 0, 2 * PI, [&](float a) {
        float u = std::fmod(a - spin + 40 * PI, 2 * PI) / (2 * PI);
        Col st5[5] = {NEON, CYAN, VIOLET, MAGENTA, NEON};
        float f = u * 4;
        int idx = std::min((int)f, 3);
        return mixc(st5[idx], st5[idx + 1], f - idx);
    });
    circle(acx, acy, ar - 3.4f * s, hx(0x121936));
    std::string trimmedNow = sanitizePromptName(gNamePromptText, 20);
    std::string initCh = utf8TakeCodepoints(trimmedNow.empty() ? std::string("M") : trimmedNow, 1);
    if (initCh.size() == 1 && (unsigned char)initCh[0] < 0x80) initCh[0] = (char)std::toupper((unsigned char)initCh[0]);
    text(initCh, acx, acy, F(17.f), NEON, 0, 1);

    float htx = acx + ar + 14.f * s;
    float hmax = mx0 + mw - pad - htx;
    text("Welcome to Typing Maestro", htx, acy - 9.f * s, F(16.f), WHITE, 0, 0, hmax);
    text("Enter your name for your profile", htx, acy + 10.f * s, F(11.f), hx(0xCBD5E1, 0.90f), 2, 0, hmax);

    // Input label + rounded field
    float ix = mx0 + pad, iw = mw - 2.f * pad;
    float ly = my0 + pad + hdrH + 18.f * s;
    text("PROFILE NAME", ix + 2.f * s, ly + lblH * 0.5f, F(10.2f), NEON, 0, 0);

    float fy = ly + lblH + 6.f * s;
    gNamePromptInputR = SDL_FRect{ix, fy, iw, inH};
    const Shape& inSh = shapeRR(ix, fy, iw, inH, 12.f * s);
    sFillV(inSh, hx(0x0A1022, 0.98f), hx(0x060A16, 0.99f));
    Col inBorder = !gNamePromptErr.empty()
        ? hx(0xF87171, 0.92f)
        : (gNamePromptFocused ? hx(0x38BDF8, 0.92f) : hx(0x475569, 0.72f));
    sStroke(inSh, (gNamePromptFocused ? 1.6f : 1.2f) * s, inBorder);

    float tx = ix + 14.f * s, tmax = iw - 28.f * s;
    float tyc = fy + inH * 0.5f;
    if (gNamePromptText.empty()) {
        text("Enter your name...", tx, tyc, F(14.f), hx(0x64748B, 0.95f), 2, 0, tmax);
        if (gNamePromptFocused && ((SDL_GetTicks() / 530) & 1) == 0) {
            fillRR(tx, fy + 11.f * s, 2.f * s, inH - 22.f * s, 1.f * s, CYAN);
        }
    } else {
        float tw = textW(gNamePromptText, F(14.5f), 0);
        flushGeom();
        SDL_Rect clipR{(int)std::floor(tx), (int)std::floor(fy + 2.f * s),
                       std::max(4, (int)std::ceil(tmax)), std::max(4, (int)std::ceil(inH - 4.f * s))};
        SDL_SetRenderClipRect(REN, &clipR);
        float drawX = (tw > tmax - 4.f * s) ? (tx + (tmax - 4.f * s) - tw) : tx;
        text(gNamePromptText, drawX, tyc, F(14.5f), WHITE, 0, 0);
        if (gNamePromptFocused && ((SDL_GetTicks() / 530) & 1) == 0) {
            float cxCur = std::min(tx + tmax - 2.f * s, drawX + tw + 2.f * s);
            fillRR(cxCur, fy + 11.f * s, 2.f * s, inH - 22.f * s, 1.f * s, CYAN);
        }
        flushGeom();
        SDL_SetRenderClipRect(REN, nullptr);
    }

    // Hint or validation line
    float myMsg = fy + inH + 8.f * s + msgH * 0.5f;
    if (!gNamePromptErr.empty()) {
        text(gNamePromptErr, ix + 2.f * s, myMsg, F(10.8f), hx(0xFCA5A5), 0, 0, iw);
    } else {
        text("Used across Profile, Race & Online Tests", ix + 2.f * s, myMsg, F(10.6f), hx(0x94A3B8, 0.88f), 2, 0, iw);
    }

    // Mandatory Continue CTA button
    float by = my0 + mh - pad - btnH;
    gNamePromptBtnR = SDL_FRect{ix, by, iw, btnH};
    const bool ready = !trimmedNow.empty();
    const bool btnHov = ptInFRect(gNamePromptBtnR, mx, my);
    const Shape& btnSh = shapeRR(ix, by, iw, btnH, 13.f * s);
    if (ready) {
        shapeGlow(btnSh, 14.f * s, NEON, 0.16f + (btnHov ? 0.14f : 0.f), 0.f);
        sFillV(btnSh, mixc(hx(0x10B981), hx(0x34D399), btnHov ? 0.35f : 0.f), hx(0x059669));
        sStroke(btnSh, 1.3f * s, hx(0xA7F3D0, 0.72f));
        text("Continue", ix + iw * 0.5f, by + btnH * 0.5f, F(14.5f), WHITE, 0, 1);
    } else {
        sFillV(btnSh, mixc(hx(0x1E293B), hx(0x283548), btnHov ? 0.4f : 0.f), hx(0x141C2E));
        sStroke(btnSh, 1.2f * s, hx(0x475569, 0.65f));
        text("Continue", ix + iw * 0.5f, by + btnH * 0.5f, F(14.5f), hx(0x94A3B8, 0.90f), 0, 1);
    }

    flushGeom();
    gA = oldA;
}

static void frame(float t, float dt) {
    gFrameNo++;
    if (gReviewEmbedded && !ReviewPage::Embed::isOpen()) gReviewEmbedded = false;
    int ow = 0, oh = 0; SDL_GetRenderOutputSize(REN, &ow, &oh);
    if (ow <= 0 || oh <= 0) return;
    W = (float)ow; H = (float)oh;
    const bool phoneUi = isPhoneUi();
    TypingTestSetup::setSingleColumnMode(phoneUi);
    SC = phoneUi
        ? clampf(std::min(W / 390.f, H / 760.f), 0.70f, 3.8f)
        : clampf(std::min(W / 1280.f, H / 720.f), 0.45f, 4.f);
    gUseSmallTabletTextBoost = (!phoneUi && SC < 0.96f && (W <= 1366.f || H <= 800.f));
    const float s = SC; gT = t; shapeCacheTick();
    auto F = [&](float px) { return FS(px); };

    if (gSplashActive && gSplashT < SPLASH_HOLD_END) {
        SDL_SetRenderDrawColor(REN, BG.r, BG.g, BG.b, 255);
        SDL_RenderClear(REN);
        drawSplashScreen(gSplashT, s, phoneUi, 0.f);
        return;
    }
    const bool splashExiting = gSplashActive && (gSplashT >= SPLASH_HOLD_END);
    const float splashExitFrac = splashExiting ? clampf((gSplashT - SPLASH_HOLD_END) / (SPLASH_TOTAL - SPLASH_HOLD_END), 0.f, 1.f) : 0.f;

    // LRU text-cache eviction bounded by both entry count and estimated RGBA byte budget.
    if (tcache.size() > kMaxTCacheEntries || gTCacheBytes > kMaxTCacheBytes) {
        tcacheTrim(false);
    }
    // Release panel offscreen render targets when panels are closed to free VRAM promptly.
    if (!gamePanelOpen() && gamePanelTex) { SDL_DestroyTexture(gamePanelTex); gamePanelTex = nullptr; gamePanelW = gamePanelH = 0; }
    if (!(ProfilePage::Embed::isOpen() || ExamConfig::Embed::isOpen() || TypingTestSetup::isConfigOpen()) && midPanelTex) {
        SDL_DestroyTexture(midPanelTex); midPanelTex = nullptr; midPanelW = midPanelH = 0;
    }
    if (!(ProfilePage::Embed::isRightOpen() || TypingTestSetup::isParagraphOpen()) && rightPanelTex) {
        SDL_DestroyTexture(rightPanelTex); rightPanelTex = nullptr; rightPanelW = rightPanelH = 0;
    }

    // Fullscreen engines/games/review run before Home telemetry & animation updates.
    if (InstantSprint::Embed::isOpen()) {
        gWasFullscreen = true;
        SDL_SetRenderTarget(REN, nullptr);
        SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
        InstantSprint::Embed::stepAndDraw(REN, dt, (int)W, (int)H);
        if (InstantSprint::Embed::isOpen()) return;
        if (syncDisplayMode()) return;
    }

    if (TypingRace::Embed::isOpen()) {
        gWasFullscreen = true;
        SDL_SetRenderTarget(REN, nullptr);
        SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
        TypingRace::Embed::stepAndDraw(REN, dt, (int)W, (int)H);
        std::string editedRaceName;
        if (TypingRace::Embed::consumeNameEdited(editedRaceName)) {
            ProfilePage::Embed::setUserName(editedRaceName);
        }
        if (TypingRace::Embed::isOpen()) return;
        if (syncDisplayMode()) return;
    }

    if (TypingTestSession::isOpen()) {
        gWasFullscreen = true;
        SDL_SetRenderTarget(REN, nullptr);
        SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
        SDL_SetRenderClipRect(REN, nullptr);
        TypingTestSession::stepAndDraw(REN, dt, (int)W, (int)H);
        if (TypingTestSession::isOpen()) return;
        if (syncDisplayMode()) return;
    }

    if (NotebookSession::Embed::isOpen()) {
        gWasFullscreen = true;
        SDL_SetRenderTarget(REN, nullptr);
        SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
        SDL_SetRenderClipRect(REN, nullptr);
        NotebookSession::Embed::stepAndDraw(REN, dt, (int)W, (int)H);
        if (NotebookSession::Embed::isOpen()) return;
        if (syncDisplayMode()) return;
    }

    if (OnlineTestHub::isFullscreenOpen()) {
        gWasFullscreen = true;
        SDL_SetRenderTarget(REN, nullptr);
        SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
        SDL_SetRenderClipRect(REN, nullptr);
        SDL_SetRenderScale(REN, 1.f, 1.f);
        OnlineTestHub::setPhoneMode(isPhoneDevice());
        OnlineTestHub::stepAndDrawFullscreen(REN, dt, (int)W, (int)H);
        if (OnlineTestHub::isFullscreenOpen()) return;
        if (syncDisplayMode()) return;
    }

    if (ExamTyping::Embed::isOpen()) {
        gWasFullscreen = true;
        SDL_SetRenderTarget(REN, nullptr);
        SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
        SDL_SetRenderClipRect(REN, nullptr);
        ExamTyping::Embed::stepAndDraw(REN, dt, (int)W, (int)H);
        if (ExamTyping::Embed::isOpen()) return;
        if (syncDisplayMode()) return;
    }

    if (ReviewPage::Embed::isOpen() && !gReviewEmbedded) {
        gWasFullscreen = true;
        if (phoneUi) {
            int pw = std::max(64, (int)W), ph = std::max(64, (int)H);
            if (gPhonePageTexW != pw || gPhonePageTexH != ph) {
                gPhonePageHavePrev = false;
                gPhonePageTransT = 1.f;
                gPhonePageLastKind = -1;
            }
            int curKind = 8, curDepth = 2;
            if (curKind != gPhonePageLastKind) {
                if (gPhonePageHavePrev && gPhonePageTexW == pw && gPhonePageTexH == ph) {
                    gPhonePageTransDir = (curDepth >= gPhonePageLastDepth) ? 1 : -1;
                    gPhonePageTransT = 0.f;
                    gPhonePageSlot = 1 - gPhonePageSlot;
                }
                gPhonePageLastKind = curKind;
                gPhonePageLastDepth = curDepth;
            }
            int tw0 = gPhonePageTexW, th0 = gPhonePageTexH;
            bool okTex = ensureTargetTex(gPhonePageTex[gPhonePageSlot], tw0, th0, pw, ph);
            if (okTex) {
                gPhonePageTexW = tw0; gPhonePageTexH = th0;
                SDL_SetRenderTarget(REN, gPhonePageTex[gPhonePageSlot]);
                SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
                SDL_SetRenderClipRect(REN, nullptr);
                SDL_SetRenderScale(REN, 1.f, 1.f);
                SDL_SetRenderDrawColor(REN, BG.r, BG.g, BG.b, 255);
                SDL_RenderClear(REN);
            } else {
                SDL_SetRenderTarget(REN, nullptr);
                SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
                SDL_SetRenderClipRect(REN, nullptr);
            }
            bool keep = ReviewPage::Embed::stepAndDraw(REN, dt, (int)W, (int)H);
            if (okTex) {
                gPhonePageHavePrev = true;
                compositePhonePageTransition(W, H, dt, keep);
            }
            if (!keep) {
                ReviewPage::CloseAction act = ReviewPage::Embed::consumeCloseAction();
                TypingBackend::AttemptConfig retryCfg = ReviewPage::Embed::session().replayConfig;
                ReviewPage::Embed::close();
                DAYS = TypingBackend::buildCalendar50();
                gLiveHSDirty = true;
                if (act == ReviewPage::CloseAction::Retry) {
                    TypingBackend::triggerRetry(retryCfg);
                } else {
                    closeActivePanel();
                    showToast("Returned to Home");
                }
            }
            return;
        }
        SDL_SetRenderTarget(REN, nullptr);
        SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
        SDL_SetRenderClipRect(REN, nullptr);
        bool keep = ReviewPage::Embed::stepAndDraw(REN, dt, (int)W, (int)H);
        if (!keep) {
            ReviewPage::CloseAction act = ReviewPage::Embed::consumeCloseAction();
            TypingBackend::AttemptConfig retryCfg = ReviewPage::Embed::session().replayConfig;
            ReviewPage::Embed::close();
            DAYS = TypingBackend::buildCalendar50();
            gLiveHSDirty = true;
            if (act == ReviewPage::CloseAction::Retry) {
                TypingBackend::triggerRetry(retryCfg);
            } else {
                closeActivePanel();
                showToast("Returned to Home");
            }
        }
        return;
    }

    if (TypingArcade::Embed::inFullscreenGame() || LearnTyping::Embed::inFullscreenSession()) {
        gWasFullscreen = true;
        bool isArcade = TypingArcade::Embed::inFullscreenGame();
        SDL_SetRenderTarget(REN, nullptr);
        SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
        SDL_SetRenderClipRect(REN, nullptr);
        SDL_SetRenderScale(REN, 1.f, 1.f);
        if (isArcade) TypingArcade::Embed::stepAndDraw(REN, dt, (int)W, (int)H);
        else LearnTyping::Embed::stepAndDraw(REN, dt, (int)W, (int)H);
        SDL_SetRenderClipRect(REN, nullptr);
        SDL_SetRenderScale(REN, 1.f, 1.f);
        SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
        if (TypingArcade::Embed::inFullscreenGame() || LearnTyping::Embed::inFullscreenSession()) return;
        if (syncDisplayMode()) return;
    }

    if (gWasFullscreen) {
        gWasFullscreen = false;
        gLiveHSDirty = true;
        DAYS = TypingBackend::buildCalendar50();
        mouseDown = false; pressedId = -1; gPhoneDragging = false; gPhoneDragMoved = false;
        // Drop stale fullscreen snapshot when returning from landscape typing engines / Review / Hub.
        if (gPhonePageLastKind != 7 && gPhonePageLastKind != 8) {
            gPhonePageHavePrev = false;
            gPhonePageTransT = 1.f;
            gPhonePageLastKind = -1;
        }
    }

    gPhoneTabAnim = smoothTo(gPhoneTabAnim, (float)gPhoneTab, 22.f, dt);

    hoverId = topHit(mx, my);
    if (hoverId != prevHover) { if (hoverId >= ID_KEY && hoverId < ID_KEY + 100) inspId = hoverId; prevHover = hoverId; }
    if (hoverId >= 0) hovA[hoverId];
    for (auto it = hovA.begin(); it != hovA.end(); ) {
        it->second = smoothTo(it->second, it->first == hoverId ? 1.f : 0.f, 32.f, dt);
        if (it->first != hoverId && it->second < 0.002f) it = hovA.erase(it);
        else ++it;
    }
    hits.clear();

    // ---- live animated state (cached and refreshed only when dirty, inputs change, or day rolls over) ----
    size_t recCount = TestHistoryPage::Embed::records().size();
    gLiveHSTimer += dt;
    static int gLastDayStamp = -1;
    bool dayChanged = false;
    if (gLiveHSTimer >= 1.0f) {
        gLiveHSTimer = 0.f;
        std::time_t nowT = std::time(nullptr);
        std::tm lt{};
#ifdef _WIN32
        localtime_s(&lt, &nowT);
#else
        localtime_r(&nowT, &lt);
#endif
        int stamp = (lt.tm_year + 1900) * 10000 + (lt.tm_mon + 1) * 100 + lt.tm_mday;
        if (stamp != gLastDayStamp) { gLastDayStamp = stamp; dayChanged = true; }
    }
    if (gLiveHSDirty || gLiveHSLang != lang || gLiveHSRange != range || gLiveHSRecCount != recCount || dayChanged) {
        gLiveHS = TypingBackend::computeHomeStats(lang, (TypingBackend::TimeRange)range);
        gLiveHSDirty = false;
        gLiveHSLang = lang; gLiveHSRange = range; gLiveHSRecCount = recCount;
    }
    Stats tg;
    tg.wpm   = gLiveHS.avgWpm;
    tg.peak  = gLiveHS.peakWpm;
    tg.ks    = (float)gLiveHS.totalKeys;
    tg.kpm   = (float)gLiveHS.kpm;
    tg.clean = (float)gLiveHS.cleanPct;
    tg.acc   = gLiveHS.avgAcc;
    tg.gross = gLiveHS.grossWpm;
    tg.cons  = (float)gLiveHS.consistency;
    tg.err   = gLiveHS.errorRate;
    float* cp = &cur.wpm; const float* tp = &tg.wpm;
    for (int i = 0; i < 9; i++) cp[i] = smoothTo(cp[i], tp[i], 18.f, dt);
    langPos = smoothTo(langPos, (float)lang, 28.f, dt); rangePos = smoothTo(rangePos, (float)range, 28.f, dt);
    shiftAnim = smoothTo(shiftAnim, shiftOn ? 1.f : 0.f, 28.f, dt);
    calOpen = smoothTo(calOpen, calOpenT ? 1.f : 0.f, 26.f, dt); if (calOpen < .003f && !calOpenT) calOpen = 0;
    {
        float maxW = 30.f;
        for (float v : gLiveHS.curveWpm8) maxW = std::max(maxW, v);
        for (int i = 0; i < 8; i++) {
            float wNorm = (gLiveHS.testCount > 0) ? clampf(gLiveHS.curveWpm8[(size_t)i] / maxW, 0.f, 1.f) : 0.f;
            float aNorm = (gLiveHS.testCount > 0) ? clampf(gLiveHS.curveAcc8[(size_t)i] / 100.f, 0.f, 1.f) : 0.f;
            curY[i]      = smoothTo(curY[i],      88.f - wNorm * 72.f, 18.f, dt);
            accCurveY[i] = smoothTo(accCurveY[i], 88.f - aNorm * 72.f, 18.f, dt);
        }
    }
    for (int i = 0; i < 6; i++) { float tg2 = hoverId == ID_MODE + i ? 1.f : 0.f; modeClick[i] = std::max(0.f, modeClick[i] - dt * 1.1f); modeAct[i] = smoothTo(modeAct[i], std::max(tg2, std::min(1.5f, modeClick[i])), 12.f, dt); modeT[i] += dt * modeAct[i] * (1.f + modeClick[i]); }
    for (int i = 0; i < 2; i++) { float tg2 = hoverId == ID_SOLID + i ? 1.f : 0.f; dualClick[i] = std::max(0.f, dualClick[i] - dt * 1.1f); dualAct[i] = smoothTo(dualAct[i], std::max(tg2, std::min(1.5f, dualClick[i])), 12.f, dt); dualT[i] += dt * dualAct[i] * (1.f + dualClick[i]); }
    barAnimClock += dt; curveClock += dt;
    { std::string ttToast; TypingTestSetup::consumeNotification(ttToast); }

    SDL_SetRenderDrawColor(REN, BG.r, BG.g, BG.b, 255); SDL_RenderClear(REN);
    gA = 1.f;
    drawBackgroundCached(s);

    auto fade = [&](float delay) { return easeOut((t - delay) / 0.28f); };
    float calAnchorX = 0, calAnchorY = 0, calAnchorW = 0, calMaxH = H - 28 * s;

    if (phoneUi) {
        gamePanelRect = SDL_FRect{0, 0, W, H};
        midPanelRect = SDL_FRect{0, 0, W, H};
        rightPanelRect = SDL_FRect{0, 0, W, H};

        if (gReviewEmbedded && ReviewPage::Embed::isOpen()) {
            TypingBackend::SessionResult srCopy = ReviewPage::Embed::session();
            ReviewPage::Embed::open(WIN, REN, (int)W, (int)H, srCopy, true, false);
            gReviewEmbedded = false;
            return;
        }
        const int pwOut = std::max(64, (int)W), phOut = std::max(64, (int)H);
        if (gPhonePageTexW != pwOut || gPhonePageTexH != phOut) {
            gPhonePageHavePrev = false;
            gPhonePageTransT = 1.f;
            gPhonePageLastKind = -1;
            gPhoneTabSlideT = 1.f;
            gPhoneTabLast = gPhoneTab;
        }
        int curKind = 0, curDepth = 0;
        currentPhonePageId(gReviewEmbedded, curKind, curDepth);
        if (curKind != gPhonePageLastKind) {
            if (gPhonePageHavePrev && !gSplashActive && gPhonePageTexW == pwOut && gPhonePageTexH == phOut) {
                gPhonePageTransDir = (curDepth > gPhonePageLastDepth) ? 1
                                   : (curDepth < gPhonePageLastDepth ? -1
                                   : (curKind > gPhonePageLastKind ? 1 : -1));
                gPhonePageTransT = 0.f;
                gPhonePageSlot = 1 - gPhonePageSlot;
            }
            gPhonePageLastKind = curKind;
            gPhonePageLastDepth = curDepth;
        }
        int tw0 = gPhonePageTexW, th0 = gPhonePageTexH;
        const bool usePageTex = !gSplashActive && ensureTargetTex(gPhonePageTex[gPhonePageSlot], tw0, th0, pwOut, phOut);
        if (usePageTex) {
            gPhonePageTexW = tw0; gPhonePageTexH = th0;
            flushGeom();
            SDL_SetRenderTarget(REN, gPhonePageTex[gPhonePageSlot]);
            SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
            SDL_SetRenderClipRect(REN, nullptr);
            SDL_SetRenderScale(REN, 1.f, 1.f);
            if (gBgTex) SDL_RenderTexture(REN, gBgTex, nullptr, nullptr);
            else { SDL_SetRenderDrawColor(REN, BG.r, BG.g, BG.b, 255); SDL_RenderClear(REN); }
        }
        auto drawFullscreenPanel = [&](auto drawFn) {
            flushGeom();
            SDL_Texture* savedTarget = SDL_GetRenderTarget(REN);
            SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
            SDL_SetRenderClipRect(REN, nullptr);
            SDL_SetRenderScale(REN, 1.f, 1.f);
            drawFn((int)W, (int)H);
            SDL_SetRenderTarget(REN, savedTarget);
            SDL_SetRenderClipRect(REN, nullptr);
            SDL_SetRenderScale(REN, 1.f, 1.f);
            SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
            if (usePageTex) {
                gPhonePageHavePrev = true;
                compositePhonePageTransition(W, H, dt, true);
            }
        };
        if (gamePanelOpen()) {
            gA = 1.f;
            drawFullscreenPanel([&](int pw, int ph) {
                if (LearnTyping::Embed::isOpen()) LearnTyping::Embed::stepAndDraw(REN, dt, pw, ph);
                else if (TestHistoryPage::Embed::isOpen()) {
                    TestHistoryPage::Embed::stepAndDraw(REN, dt, pw, ph);
                    uint64_t revId = TestHistoryPage::Embed::consumeReviewSessionId();
                    std::string rev = TestHistoryPage::Embed::consumeReviewRequest();
                    if (revId > 0) openReviewById(revId);
                    else if (!rev.empty()) showToast("Review unavailable for legacy item: " + rev);
                } else if (CustomTypingConfig::isOpen()) {
                    CustomTypingConfig::setSingleColumnMode(true);
                    CustomTypingConfig::stepAndDraw(REN, dt, pw, ph);
                } else TypingArcade::Embed::stepAndDraw(REN, dt, pw, ph);
            });
            return;
        }
        if (ProfilePage::Embed::isOpen()) {
            gA = 1.f;
            drawFullscreenPanel([&](int pw, int ph) {
                if (ProfilePage::Embed::isRightOpen()) ProfilePage::Embed::stepAndDrawRight(REN, dt, pw, ph);
                else ProfilePage::Embed::stepAndDrawMid(REN, dt, pw, ph);
            });
            return;
        }
        if (ExamConfig::Embed::isOpen()) {
            gA = 1.f;
            drawFullscreenPanel([&](int pw, int ph) {
                if (TypingTestSetup::isParagraphOpen()) TypingTestSetup::stepAndDrawParagraph(REN, dt, pw, ph);
                else ExamConfig::Embed::stepAndDraw(REN, dt, pw, ph);
            });
            return;
        }
        if (TypingTestSetup::isConfigOpen()) {
            gA = 1.f;
            drawFullscreenPanel([&](int pw, int ph) {
                if (TypingTestSetup::isParagraphOpen()) TypingTestSetup::stepAndDrawParagraph(REN, dt, pw, ph);
                else TypingTestSetup::stepAndDrawConfig(REN, dt, pw, ph);
            });
            return;
        }

        // ---- Phone 3-tab Home with Bottom Navigator + horizontal tab slide ----
        const float navMargin = 14 * s, navBot = 10 * s, navH = 64 * s;
        const float navX = navMargin, navW = W - 2 * navMargin, navY = H - navBot - navH;
        const float padX = 14 * s, contentTop = 10 * s, contentBot = navY - 10 * s;
        const float viewH = std::max(80.f, contentBot - contentTop);
        const float w = W - 2 * padX, x = padX;

        if (!gPhoneDragging) {
            gPhoneScrollY[gPhoneTab] += gPhoneScrollVel[gPhoneTab] * dt;
            gPhoneScrollVel[gPhoneTab] *= std::exp(-6.f * dt);
            if (std::fabs(gPhoneScrollVel[gPhoneTab]) < 6.f) gPhoneScrollVel[gPhoneTab] = 0.f;
        }
        gPhoneScrollY[gPhoneTab] = clampf(gPhoneScrollY[gPhoneTab], 0.f, gPhoneScrollMax[gPhoneTab]);

        auto renderPhoneTab = [&](int tabIdx, bool updateMax) {
            float sy = contentTop - gPhoneScrollY[tabIdx];
            float contentEnd = sy;
            gA = fade(.05f);
            if (tabIdx == TAB_HOME) {
                float y = sy;
                float hh = 58 * s;
                drawPart1ProfileCard(x, y, w, hh, t, s, true);
                y += hh + 14 * s;
                float mgap = 8 * s;
                float baseMh = clampf((viewH - hh - 32 * s - 118 * s - 5 * mgap - 14 * s) / 6.f, 54 * s, 74 * s);
                float mh = baseMh * 0.90f;
                float baseDualH = clampf(baseMh * 1.80f, 102 * s, 128 * s);
                float dualH = baseDualH * 0.81f;
                float fixedEnd = y + 6 * mh + 5 * mgap + 12 * s + dualH;
                float slack = std::max(0.f, (sy + viewH - 9 * s) - fixedEnd);
                float extraGap = clampf(slack * 0.55f / 6.f, 0.f, 8 * s);
                contentEnd = drawPart1ModesAndDual(x, y, w, mh, mgap + extraGap, 12 * s + extraGap, dualH, t, s, true);
            } else if (tabIdx == TAB_ANALYSIS) {
                float y = sy;
                y = drawPart2HeaderAndFilter(x, y, w, t, s, true);
                float mg = 8 * s, halfW = (w - mg) * 0.5f;
                float maxEnd = sy + viewH - 9 * s;
                float avail = std::max(180.f, maxEnd - y);
                float row1H = clampf(avail * 0.125f, 78 * s, 92 * s);
                float row2H = clampf(avail * 0.105f, 66 * s, 80 * s);
                float rem = avail - (row1H + row2H + 3 * mg + 75 * s + 128 * s);
                float minChartH = 54 * s, minKeyH = 16 * s;
                float keyH = clampf(w * 0.078f, 24 * s, 32 * s);
                if (rem - 4 * keyH < minChartH) keyH = clampf((rem - minChartH) / 4.f, minKeyH, keyH);
                float chartH = clampf(rem - 4 * keyH, minChartH, 150 * s);
                drawPart2AvgWpmCard(x, y, halfW, row1H, t, s);
                drawPart2AccuracyCard(x + halfW + mg, y, halfW, row1H, t, s, false, true);
                y += row1H + mg;
                drawPart2KeystrokesCard(x, y, w, row2H, t, s);
                y += row2H + mg;
                y += drawPart2CurveCard(x, y, w, chartH, s) + mg;
                contentEnd = y + drawPart2KeymapDeck(x, y, w, keyH, dt, s);
            } else {
                float y = sy;
                y = drawPart3HeaderAndGoal(x, y, w, t, s);
                float g8 = 8 * s, cardGap = 6 * s;
                float maxEnd = sy + viewH - 9 * s;
                float rem = std::max(120 * s, maxEnd - y);
                float heroH = clampf(rem * 0.16f, 84 * s, 104 * s);
                float chartH3 = clampf(rem * 0.21f, 88 * s, 136 * s);
                float availCards = rem - (24 * s + 2 * g8) - heroH - chartH3;
                int recentN = 4;
                float cardH = 84 * s;
                if (availCards >= 4 * 74 * s + 3 * cardGap) {
                    recentN = 4;
                    cardH = std::min(84 * s, (availCards - 3 * cardGap) / 4.f);
                } else {
                    recentN = 3;
                    cardH = clampf((availCards - 2 * cardGap) / 3.f, 72 * s, 84 * s);
                }
                drawPart3HeroCards(x, y, w, heroH, g8, s);
                y += heroH + g8;
                drawPart3ProgressGraph(x, y, w, chartH3, s);
                y += chartH3 + g8;
                contentEnd = drawPart3RecentTests(x, y, w, cardH, recentN, s, true);
            }
            if (updateMax) {
                gPhoneScrollMax[tabIdx] = std::max(0.f, (contentEnd - sy) + 8 * s - viewH);
                gPhoneScrollY[tabIdx] = clampf(gPhoneScrollY[tabIdx], 0.f, gPhoneScrollMax[tabIdx]);
            }
        };

        if (gPhoneTab != gPhoneTabLast) {
            if (gPhonePageTransT >= 1.f && !gSplashActive) {
                int twA = gPhoneTabTexW, thA = gPhoneTabTexH;
                int twB = gPhoneTabTexW, thB = gPhoneTabTexH;
                if (ensureTargetTex(gPhoneTabOutTex, twA, thA, pwOut, phOut) &&
                    ensureTargetTex(gPhoneTabInTex, twB, thB, pwOut, phOut)) {
                    gPhoneTabTexW = pwOut; gPhoneTabTexH = phOut;
                    flushGeom();
                    SDL_Texture* savedTarget = SDL_GetRenderTarget(REN);
                    auto savedHits = hits;
                    hits.clear();
                    SDL_SetRenderTarget(REN, gPhoneTabOutTex);
                    SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
                    SDL_SetRenderClipRect(REN, nullptr);
                    SDL_SetRenderScale(REN, 1.f, 1.f);
                    if (gBgTex) SDL_RenderTexture(REN, gBgTex, nullptr, nullptr);
                    else { SDL_SetRenderDrawColor(REN, BG.r, BG.g, BG.b, 255); SDL_RenderClear(REN); }
                    gHitClipTop = contentTop; gHitClipBot = contentBot;
                    clipOn(0.f, contentTop, W, viewH);
                    renderPhoneTab(gPhoneTabLast, false);
                    flushGeom();
                    clipOff();
                    hits = std::move(savedHits);
                    SDL_SetRenderTarget(REN, savedTarget);
                    gPhoneTabSlideDir = (gPhoneTab > gPhoneTabLast) ? 1 : -1;
                    gPhoneTabSlideT = 0.f;
                }
            }
            gPhoneTabLast = gPhoneTab;
        }

        const bool tabSliding = (gPhoneTabSlideT < 1.f && gPhoneTabOutTex && gPhoneTabInTex &&
                                 gPhoneTabTexW == pwOut && gPhoneTabTexH == phOut);
        if (tabSliding) {
            gPhoneTabSlideT = std::min(1.f, gPhoneTabSlideT + dt / 0.24f);
            const float e = easeOut(gPhoneTabSlideT);
            flushGeom();
            SDL_Texture* savedTarget = SDL_GetRenderTarget(REN);
            SDL_SetRenderTarget(REN, gPhoneTabInTex);
            SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
            SDL_SetRenderClipRect(REN, nullptr);
            SDL_SetRenderScale(REN, 1.f, 1.f);
            if (gBgTex) SDL_RenderTexture(REN, gBgTex, nullptr, nullptr);
            else { SDL_SetRenderDrawColor(REN, BG.r, BG.g, BG.b, 255); SDL_RenderClear(REN); }
            gHitClipTop = contentTop; gHitClipBot = contentBot;
            clipOn(0.f, contentTop, W, viewH);
            renderPhoneTab(gPhoneTab, true);
            flushGeom();
            clipOff();
            SDL_SetRenderTarget(REN, savedTarget);
            gHitClipTop = contentTop; gHitClipBot = contentBot;
            clipOn(0.f, contentTop, W, viewH);
            SDL_FRect slice{0.f, contentTop, W, viewH};
            SDL_FRect outDst{-(float)gPhoneTabSlideDir * W * e, contentTop, W, viewH};
            SDL_FRect inDst{(float)gPhoneTabSlideDir * W * (1.f - e), contentTop, W, viewH};
            SDL_SetTextureAlphaMod(gPhoneTabOutTex, 255);
            SDL_RenderTexture(REN, gPhoneTabOutTex, &slice, &outDst);
            SDL_SetRenderDrawColor(REN, BG.r, BG.g, BG.b, (Uint8)std::lround(72.f * e));
            SDL_RenderFillRect(REN, &outDst);
            SDL_SetTextureAlphaMod(gPhoneTabInTex, 255);
            SDL_RenderTexture(REN, gPhoneTabInTex, &slice, &inDst);
            clipOff();
            gHitClipTop = -1e9f; gHitClipBot = 1e9f;
            gA = 1.f;
        } else {
            gHitClipTop = contentTop; gHitClipBot = contentBot;
            clipOn(0.f, contentTop, W, viewH);
            renderPhoneTab(gPhoneTab, true);
            clipOff();
            gHitClipTop = -1e9f; gHitClipBot = 1e9f;
            gA = 1.f;
        }

        drawPhoneBottomNav(navX, navY, navW, navH, s);

        if (calOpen > .01f) {
            drawCalendarPopup(0.f, 0.f, std::min(W - 24 * s, 420 * s), H - 36 * s, true, s);
        }
        flushGeom();
        if (usePageTex) {
            gPhonePageHavePrev = true;
            compositePhonePageTransition(W, H, dt, true);
        }
        if (gNamePromptOpen && !gSplashActive) {
            drawNamePromptOverlay(t, dt, s, phoneUi);
            flushGeom();
        }
        if (splashExiting) {
            drawSplashScreen(gSplashT, s, phoneUi, splashExitFrac);
            flushGeom();
        }
        return;
    }

    // ---- 3-column desktop/tablet layout ----
    float padX = 20 * s, padY = 14 * s, gap = 18 * s, g8 = 8 * s;
    float fr = (W - 2 * padX - 2 * gap) / 3.f;
    const bool compactW = (W < 1200.f);
    float w1 = fr * .72f, w2 = fr * (compactW ? 1.29f : 1.33f), w3 = fr * (compactW ? .99f : .95f);
    float x1 = padX, x2 = x1 + w1 + gap, x3 = x2 + w2 + gap, y0 = padY, Hc = H - 2 * padY;
    const float row2 = y0 + 92 * s;

    // ========================================================================
    //  PART 1 - LEFT
    // ========================================================================
    gA = fade(.05f);
    {
        float hh = 54 * s;
        drawPart1ProfileCard(x1, y0, w1, hh, t, s);
        float ty_ = y0 + hh + (row2 - y0 - hh) / 2;
        drawPart1SectionTitle(x1, ty_, w1, s);
        float mgap = 7 * s;
        float mh = clampf((Hc - 92 * s - 96 * s - g8 * 1.5f - 5 * mgap) / 6.f, 40 * s, 66 * s) - 5 * s;
        float modesEnd = row2 + 6 * mh + 5 * mgap + g8 * 1.5f - mgap;
        float dualH = clampf((y0 + Hc) - modesEnd, 84 * s, 124 * s);
        drawPart1ModesAndDual(x1, row2, w1, mh, mgap, g8 * 1.5f, dualH, t, s);
    }

    float heroBottom = row2 + 128 * s;
    gamePanelRect = SDL_FRect{x2, y0, (x3 + w3) - x2, Hc};
    if (TypingTestSetup::isConfigOpen() || ExamConfig::Embed::isOpen()) {
        float eqW = ((x3 + w3) - x2 - gap) * 0.5f;
        midPanelRect = SDL_FRect{x2, y0, eqW, Hc};
        rightPanelRect = SDL_FRect{x2 + eqW + gap, y0, eqW, Hc};
    } else {
        midPanelRect = SDL_FRect{x2, y0, w2, Hc};
        rightPanelRect = SDL_FRect{x3, y0, w3, Hc};
    }
    if (gReviewEmbedded && ReviewPage::Embed::isOpen()) {
        gA = fade(.12f);
        int rpx = 0, rpy = 0, rpw = 0, rph = 0;
        hudReviewPanelGeom((int)W, (int)H, rpx, rpy, rpw, rph);
        if (rpx != gReviewPx || rpy != gReviewPy || rpw != gReviewPw || rph != gReviewPh) {
            TypingBackend::SessionResult srCopy = ReviewPage::Embed::session();
            ReviewPage::Embed::open(WIN, REN, rpw, rph, srCopy, true, true, rpx, rpy);
            gReviewPx = rpx; gReviewPy = rpy; gReviewPw = rpw; gReviewPh = rph;
            gReviewPtrCaptured = false;
        }
        flushGeom();
        SDL_SetRenderTarget(REN, nullptr);
        SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
        SDL_SetRenderClipRect(REN, nullptr);
        bool keep = ReviewPage::Embed::stepAndDraw(REN, dt, rpw, rph);
        if (!keep) {
            ReviewPage::CloseAction act = ReviewPage::Embed::consumeCloseAction();
            TypingBackend::AttemptConfig retryCfg = ReviewPage::Embed::session().replayConfig;
            closeEmbeddedReview();
            DAYS = TypingBackend::buildCalendar50();
            if (act == ReviewPage::CloseAction::Retry) {
                TypingBackend::triggerRetry(retryCfg);
            } else {
                closeActivePanel();
                showToast("Returned to Home");
            }
        } else if (gamePanelRect.w > 0) {
            const Shape& outerSh = shapeRR(gamePanelRect.x, gamePanelRect.y, gamePanelRect.w, gamePanelRect.h, 16 * s);
            sStroke(outerSh, 1.6f * s, hx(0x38BDF8, .52f));
            flushGeom();
        }
        return;
    }

    const int deskGameKind = LearnTyping::Embed::isOpen() ? 1
                           : TestHistoryPage::Embed::isOpen() ? 2
                           : CustomTypingConfig::isOpen() ? 3
                           : TypingArcade::Embed::isOpen() ? 4 : 0;
    const int deskMidKind = ProfilePage::Embed::isOpen() ? 1
                          : ExamConfig::Embed::isOpen() ? 2
                          : TypingTestSetup::isConfigOpen() ? 3 : 0;
    const int deskRightKind = ProfilePage::Embed::isRightOpen() ? 1
                            : TypingTestSetup::isParagraphOpen() ? 2 : 0;
    if (deskGameKind != gDeskGameKind) { gDeskGameKind = deskGameKind; gDeskGameT = 0.f; }
    if (deskMidKind != gDeskMidKind) { gDeskMidKind = deskMidKind; gDeskMidT = 0.f; }
    if (deskRightKind != gDeskRightKind) { gDeskRightKind = deskRightKind; gDeskRightT = 0.f; }
    gDeskGameT = std::min(1.f, gDeskGameT + dt / 0.24f);
    gDeskMidT = std::min(1.f, gDeskMidT + dt / 0.24f);
    gDeskRightT = std::min(1.f, gDeskRightT + dt / 0.24f);
    const float gameSlideE = easeOut(gDeskGameT), midSlideE = easeOut(gDeskMidT), rightSlideE = easeOut(gDeskRightT);

    if (gamePanelOpen()) {
        gA = fade(.12f);
        Col border = LearnTyping::Embed::isOpen() ? hx(0x34D399, .50f)
                   : TestHistoryPage::Embed::isOpen() ? hx(0x38BDF8, .52f)
                   : CustomTypingConfig::isOpen() ? hx(0x34D399, .50f)
                   : hx(0xC084FC, .48f);
        drawRoundedTargetPanel(gamePanelTex, gamePanelW, gamePanelH, gamePanelRect, border, s, [&](int pw, int ph) {
            if (LearnTyping::Embed::isOpen()) LearnTyping::Embed::stepAndDraw(REN, dt, pw, ph);
            else if (TestHistoryPage::Embed::isOpen()) {
                TestHistoryPage::Embed::stepAndDraw(REN, dt, pw, ph);
                uint64_t revId = TestHistoryPage::Embed::consumeReviewSessionId();
                std::string rev = TestHistoryPage::Embed::consumeReviewRequest();
                if (revId > 0) {
                    openReviewById(revId);
                } else if (!rev.empty()) {
                    showToast("Review unavailable for legacy item: " + rev);
                }
            } else if (CustomTypingConfig::isOpen()) {
                CustomTypingConfig::setSingleColumnMode(false);
                CustomTypingConfig::stepAndDraw(REN, dt, pw, ph);
            } else TypingArcade::Embed::stepAndDraw(REN, dt, pw, ph);
            return gamePanelOpen();
        }, 28.f * s * (1.f - gameSlideE), gameSlideE);
    } else {
    // ========================================================================
    //  PART 2 - CENTER
    // ========================================================================
    gA = fade(.12f);
    if (ProfilePage::Embed::isOpen()) {
        Col border = ProfilePage::Embed::maestroMode() ? hx(0xFB7185, .52f) : hx(0x38BDF8, .50f);
        drawRoundedTargetPanel(midPanelTex, midPanelW, midPanelH, midPanelRect, border, s, [&](int pw, int ph) {
            return ProfilePage::Embed::stepAndDrawMid(REN, dt, pw, ph);
        }, 24.f * s * (1.f - midSlideE), midSlideE);
    } else if (ExamConfig::Embed::isOpen()) {
        drawRoundedTargetPanel(midPanelTex, midPanelW, midPanelH, midPanelRect, hx(0x34D399, .50f), s, [&](int pw, int ph) {
            return ExamConfig::Embed::stepAndDraw(REN, dt, pw, ph);
        }, 24.f * s * (1.f - midSlideE), midSlideE);
    } else if (TypingTestSetup::isConfigOpen()) {
        drawRoundedTargetPanel(midPanelTex, midPanelW, midPanelH, midPanelRect, hx(0x34D399, .50f), s, [&](int pw, int ph) {
            return TypingTestSetup::stepAndDrawConfig(REN, dt, pw, ph);
        }, 24.f * s * (1.f - midSlideE), midSlideE);
    } else {
        drawPart2HeaderAndFilter(x2, y0, w2, t, s);
        float y = row2;
        float mh = 84 * s, mg = 10 * s, avail3 = w2 - 2 * mg;
        float wa = avail3 * 1.22f / 3.18f, wb = avail3 / 3.18f, wc = avail3 * .96f / 3.18f;
        drawPart2AvgWpmCard(x2, y, wa, mh, t, s);
        drawPart2KeystrokesCard(x2 + wa + mg, y, wb, mh, t, s);
        drawPart2AccuracyCard(x2 + wa + wb + 2 * mg, y, wc, mh, t, s, false);
        y += mh + g8;

        float avail = (y0 + Hc) - y;
        float chartH = clampf(avail - g8 - (128 * s + 4 * 30 * s) - 75 * s, 70 * s, 150 * s);
        float keyH = clampf((avail - g8 - 75 * s - chartH - 128 * s) / 4.f, 18 * s, 36 * s);
        y += drawPart2CurveCard(x2, y, w2, chartH, s) + g8;
        drawPart2KeymapDeck(x2, y, w2, keyH, dt, s);
    }

    // ========================================================================
    //  PART 3 - RIGHT
    // ========================================================================
    gA = fade(.18f);
    if (ProfilePage::Embed::isRightOpen()) {
        Col border = ProfilePage::Embed::maestroMode() ? hx(0xFB7185, .52f) : hx(0x38BDF8, .50f);
        drawRoundedTargetPanel(rightPanelTex, rightPanelW, rightPanelH, rightPanelRect, border, s, [&](int rw, int rh) {
            return ProfilePage::Embed::stepAndDrawRight(REN, dt, rw, rh);
        }, 28.f * s * (1.f - rightSlideE), rightSlideE);
    } else if (TypingTestSetup::isParagraphOpen()) {
        drawRoundedTargetPanel(rightPanelTex, rightPanelW, rightPanelH, rightPanelRect, hx(0x34D399, .50f), s, [&](int rw, int rh) {
            return TypingTestSetup::stepAndDrawParagraph(REN, dt, rw, rh);
        }, 28.f * s * (1.f - rightSlideE), rightSlideE);
    } else {
        drawPart3HeaderAndGoal(x3, y0, w3, t, s);
        float y = row2;
        float cw3 = (w3 - 2 * g8) / 3.f, heroH = clampf(cw3 * 1.08f, 112 * s, 128 * s);
        drawPart3HeroCards(x3, y, w3, heroH, g8, s);
        y += heroH + g8; heroBottom = y;

        float R = (y0 + Hc) - y, chartH3 = clampf(R * .30f, 86 * s, 150 * s), cardH = clampf((R - chartH3 - g8 - 24 * s - 12 * s) / 3.f, 56 * s, 84 * s);
        drawPart3ProgressGraph(x3, y, w3, chartH3, s);
        y += chartH3 + g8;
        drawPart3RecentTests(x3, y, w3, cardH, 3, s);
    }
    }

    calAnchorX = x3; calAnchorY = heroBottom - 2 * s + (1 - calOpen) * 8 * s; calAnchorW = w3; calMaxH = H - 2 * padY;

    // ---- 50-day calendar popup ----
    if (calOpen > .01f) {
        drawCalendarPopup(calAnchorX, calAnchorY, calAnchorW, calMaxH, false, s);
    }

    flushGeom();
    if (gNamePromptOpen && !gSplashActive) {
        drawNamePromptOverlay(t, dt, s, phoneUi);
    }
    if (splashExiting) {
        drawSplashScreen(gSplashT, s, phoneUi, splashExitFrac);
    }
}

static void resetAllRenderAssets() {
    gBatch.v.clear();
    gBatch.id.clear();
    cardCacheClear();
    modeArtCacheClear();
    keyDeckCacheClear();
    gCardCacheOK = true;
    gCardCacheSC = 0.f;
    gShapeCache.clear();
    if (gBgTex) { SDL_DestroyTexture(gBgTex); gBgTex = nullptr; }
    gBgW = gBgH = 0; gBgSC = 0.f;
    if (gamePanelTex) { SDL_DestroyTexture(gamePanelTex); gamePanelTex = nullptr; }
    gamePanelW = gamePanelH = 0;
    if (midPanelTex) { SDL_DestroyTexture(midPanelTex); midPanelTex = nullptr; }
    midPanelW = midPanelH = 0;
    if (rightPanelTex) { SDL_DestroyTexture(rightPanelTex); rightPanelTex = nullptr; }
    rightPanelW = rightPanelH = 0;
    freePhoneTransAssets();
    TypingArcade::Embed::resetAssets();
    LearnTyping::Embed::resetAssets();
    TypingRace::Embed::resetAssets();
    InstantSprint::Embed::resetAssets();
    TypingTestSession::resetAssets();
    NotebookSession::Embed::resetAssets();
    ExamTyping::Embed::resetAssets();
    ReviewPage::Embed::resetAssets();
    ExamConfig::Embed::resetAssets();
    CustomTypingConfig::resetAssets();
    OnlineTestHub::resetAssets();
    TestHistoryPage::Embed::resetAssets();
    TypingTestSetup::resetAssets();
    ProfilePage::Embed::resetAssets();
    tcacheClear();
    for (int i = 0; i < 4; i++) FF[i].closeAll();
}

// ============================================================================
//  main
// ============================================================================
int main(int argc, char** argv) {
    SDL_SetHint(SDL_HINT_OPENGL_FORCE_SRGB_FRAMEBUFFER, "skip");
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) {
        if (!SDL_Init(SDL_INIT_VIDEO)) { SDL_Log("SDL_Init failed: %s", SDL_GetError()); return 1; }
    }
    if (!TTF_Init()) { SDL_Log("TTF_Init failed: %s", SDL_GetError()); return 1; }
#if defined(SDL_PLATFORM_ANDROID)
    // The Android host copies the bundled assets into the app's internal files
    // directory; make it the working directory so relative paths (paragraph banks,
    // word database, logo, sound, fonts) resolve with normal file I/O.
    if (const char* androidFilesDir = SDL_GetAndroidInternalStoragePath()) {
        if (chdir(androidFilesDir) != 0) SDL_Log("Android chdir('%s') failed", androidFilesDir);
    }
    androidDebugLog("main after SDL_Init + chdir");
#endif
    bool perf = false, fitDisplay = false, resetTelemetryOnStart = false, openGameOnStart = false, openLearnOnStart = false, openRaceOnStart = false, openSprintOnStart = false, openTypingTestOnStart = false, openParaStepOnStart = false, openTypingCustomOnStart = false, openTypingRowOnStart = false, openTypingHiOnStart = false, openTypingAdvOnStart = false, openExamConfigOnStart = false, openExamArOnStart = false, openExamTypingOnStart = false, openTestHistoryOnStart = false, openProfileOnStart = false, openProfileMsgOnStart = false, openProfileFbOnStart = false, openProfileBadgesOnStart = false, openProfilePrivOnStart = false, openReviewOnStart = false, openReviewHiOnStart = false, openReviewEmbeddedOnStart = false, openCustomConfigOnStart = false, openCustomConfigNbOnStart = false, openNotebookOnStart = false, openNotebookHiOnStart = false, openNotebookSampleOnStart = false, openNotebookResultOnStart = false, openOnlineHubOnStart = false, openOnlinePassagesOnStart = false, openOnlineArOnStart = false, openOnlineCreateOnStart = false, startHiOnBoot = false;
    const char* shotPath = nullptr; int shotFrame = 150;
    int cliW = 0, cliH = 0;
    for (int i = 1; i < argc; i++) {
        if (!std::strcmp(argv[i], "--perf")) perf = true;
        if (!std::strcmp(argv[i], "--fit")) fitDisplay = true;
        if (!std::strcmp(argv[i], "--phone")) gForceFormFactor = 1;
        if (!std::strcmp(argv[i], "--tablet")) gForceFormFactor = 2;
        if (!std::strcmp(argv[i], "--size") && i + 1 < argc) {
            int sw = 0, sh = 0;
            if (std::sscanf(argv[++i], "%dx%d", &sw, &sh) == 2 && sw >= 240 && sh >= 240) {
                cliW = sw; cliH = sh;
            }
        }
        if (!std::strcmp(argv[i], "--tab") && i + 1 < argc) {
            const char* tb = argv[++i];
            if (!std::strcmp(tb, "home")) gPhoneTab = TAB_HOME;
            else if (!std::strcmp(tb, "analysis")) gPhoneTab = TAB_ANALYSIS;
            else if (!std::strcmp(tb, "history")) gPhoneTab = TAB_HISTORY;
            gPhoneTabAnim = (float)gPhoneTab;
            gPhoneTabLast = gPhoneTab;
        }
        if (!std::strcmp(argv[i], "--open-game")) openGameOnStart = true;
        if (!std::strcmp(argv[i], "--open-learn")) openLearnOnStart = true;
        if (!std::strcmp(argv[i], "--open-race")) openRaceOnStart = true;
        if (!std::strcmp(argv[i], "--open-sprint")) openSprintOnStart = true;
        if (!std::strcmp(argv[i], "--open-typing-test")) openTypingTestOnStart = true;
        if (!std::strcmp(argv[i], "--open-para")) openParaStepOnStart = true;
        if (!std::strcmp(argv[i], "--open-typing-custom")) openTypingCustomOnStart = true;
        if (!std::strcmp(argv[i], "--open-typing-row")) openTypingRowOnStart = true;
        if (!std::strcmp(argv[i], "--open-typing-hi")) { openTypingTestOnStart = true; openTypingHiOnStart = true; }
        if (!std::strcmp(argv[i], "--open-typing-adv")) { openTypingTestOnStart = true; openTypingAdvOnStart = true; }
        if (!std::strcmp(argv[i], "--open-typing-hi-adv")) { openTypingTestOnStart = true; openTypingHiOnStart = true; openTypingAdvOnStart = true; }
        if (!std::strcmp(argv[i], "--open-exam-config")) openExamConfigOnStart = true;
        if (!std::strcmp(argv[i], "--open-exam-ar")) { openExamConfigOnStart = true; openExamArOnStart = true; }
        if (!std::strcmp(argv[i], "--open-exam-ar-hi")) { openExamConfigOnStart = true; openExamArOnStart = true; openTypingHiOnStart = true; }
        if (!std::strcmp(argv[i], "--open-exam-typing")) openExamTypingOnStart = true;
        if (!std::strcmp(argv[i], "--open-exam-typing-hi")) { openExamTypingOnStart = true; openTypingHiOnStart = true; }
        if (!std::strcmp(argv[i], "--open-test-history")) openTestHistoryOnStart = true;
        if (!std::strcmp(argv[i], "--shot-frame") && i + 1 < argc) shotFrame = std::max(1, std::atoi(argv[++i]));
        if (!std::strcmp(argv[i], "--open-profile")) openProfileOnStart = true;
        if (!std::strcmp(argv[i], "--open-profile-msg")) openProfileMsgOnStart = true;
        if (!std::strcmp(argv[i], "--open-profile-fb")) openProfileFbOnStart = true;
        if (!std::strcmp(argv[i], "--open-profile-badges")) openProfileBadgesOnStart = true;
        if (!std::strcmp(argv[i], "--reset-telemetry")) resetTelemetryOnStart = true;
        if (!std::strcmp(argv[i], "--open-review")) openReviewOnStart = true;
        if (!std::strcmp(argv[i], "--open-review-hi")) { openReviewOnStart = true; openReviewHiOnStart = true; }
        if (!std::strcmp(argv[i], "--open-review-embedded")) { openReviewOnStart = true; openReviewEmbeddedOnStart = true; }
        if (!std::strcmp(argv[i], "--lang-hi")) startHiOnBoot = true;
        if (!std::strcmp(argv[i], "--open-custom-config")) openCustomConfigOnStart = true;
        if (!std::strcmp(argv[i], "--open-custom-config-nb")) { openCustomConfigOnStart = true; openCustomConfigNbOnStart = true; }
        if (!std::strcmp(argv[i], "--open-notebook")) openNotebookOnStart = true;
        if (!std::strcmp(argv[i], "--open-notebook-hi")) { openNotebookOnStart = true; openNotebookHiOnStart = true; }
        if (!std::strcmp(argv[i], "--nb-sample")) openNotebookSampleOnStart = true;
        if (!std::strcmp(argv[i], "--nb-result")) { openNotebookSampleOnStart = true; openNotebookResultOnStart = true; }
        if (!std::strcmp(argv[i], "--open-online-hub")) openOnlineHubOnStart = true;
        if (!std::strcmp(argv[i], "--open-online-passages")) { openOnlineHubOnStart = true; openOnlineCreateOnStart = true; openOnlinePassagesOnStart = true; }
        if (!std::strcmp(argv[i], "--open-online-ar")) { openOnlineHubOnStart = true; openOnlineCreateOnStart = true; openOnlinePassagesOnStart = true; openOnlineArOnStart = true; }
        if (!std::strcmp(argv[i], "--open-online-create")) { openOnlineHubOnStart = true; openOnlineCreateOnStart = true; }
        if (!std::strcmp(argv[i], "--open-profile-privacy")) openProfilePrivOnStart = true;
        if (!std::strcmp(argv[i], "--open-name-prompt")) gNamePromptForceOpen = true;
        if (!std::strcmp(argv[i], "--splash")) gSplashForce = true;
        if (!std::strcmp(argv[i], "--no-splash")) gSplashActive = false;
        if (!std::strcmp(argv[i], "--splash-t") && i + 1 < argc) {
            gSplashForce = true;
            gSplashFreeze = true;
            gSplashT = std::max(0.f, (float)std::atof(argv[++i]));
        }
        if (!std::strcmp(argv[i], "--shot") && i + 1 < argc) shotPath = argv[i + 1];
    }
    const bool hasDirectTarget = openGameOnStart || openLearnOnStart || openRaceOnStart || openSprintOnStart ||
                                 openTypingTestOnStart || openParaStepOnStart || openTypingCustomOnStart ||
                                 openTypingRowOnStart || openExamConfigOnStart || openExamTypingOnStart ||
                                 openTestHistoryOnStart || openProfileOnStart || openProfileMsgOnStart ||
                                 openProfileFbOnStart || openProfileBadgesOnStart || openProfilePrivOnStart ||
                                 openReviewOnStart || openCustomConfigOnStart || openNotebookOnStart ||
                                 openOnlineHubOnStart || gNamePromptForceOpen || shotPath != nullptr;
    if (hasDirectTarget && !gSplashForce) gSplashActive = false;
    const char* vncEnv = std::getenv("TM_VNC");
    const bool vncMode = (vncEnv && vncEnv[0] == '1');
    int initW = (cliW > 0) ? cliW : (gForceFormFactor == 1 ? 412 : 1280);
    int initH = (cliH > 0) ? cliH : (gForceFormFactor == 1 ? 915 : 720);
    int initX = SDL_WINDOWPOS_CENTERED, initY = SDL_WINDOWPOS_CENTERED;
    SDL_WindowFlags wflags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (fitDisplay && cliW == 0) {
        SDL_Rect db{};
        if (SDL_GetDisplayBounds(SDL_GetPrimaryDisplay(), &db) && db.w > 0 && db.h > 0) {
            initX = db.x; initY = db.y; initW = db.w; initH = db.h;
            if (!vncMode) wflags = SDL_WINDOW_BORDERLESS | SDL_WINDOW_HIGH_PIXEL_DENSITY;
        }
    }
    if (!SDL_CreateWindowAndRenderer("Typing Maestro - Home", initW, initH, wflags, &WIN, &REN)) {
        SDL_Log("Window/renderer failed: %s", SDL_GetError()); return 1;
    }
#if defined(SDL_PLATFORM_ANDROID)
    androidDebugLog("main window+renderer created");
#endif
    if (fitDisplay && !vncMode && cliW == 0) {
        SDL_SetWindowPosition(WIN, initX, initY);
        SDL_SetWindowSize(WIN, initW, initH);
    }
    SDL_ShowWindow(WIN);
    SDL_SetWindowFocusable(WIN, true);
    SDL_RaiseWindow(WIN);
    SDL_SetWindowMinimumSize(WIN, 320, 480);
    W = (float)initW; H = (float)initH;
    syncDisplayMode();
    bool vsync = vncMode ? false : SDL_SetRenderVSync(REN, 1);   // if VSync is unavailable we cap the frame rate ourselves below
    SDL_SetRenderDrawBlendMode(REN, SDL_BLENDMODE_BLEND);
    setupFonts(argc, argv); buildLayouts();
    bool deferredInitDone = false;
    auto runDeferredStartupInit = [&]() {
        if (deferredInitDone) return;
        deferredInitDone = true;
        setupSecondaryFonts();
        AppPrefs::load();
        lang = AppPrefs::get().homeLang;
        range = AppPrefs::get().homeRange;
        langPos = (float)lang;
        rangePos = (float)range;
        FirebaseClient::initialize();
        if (resetTelemetryOnStart) TypingBackend::resetAllPersistent();
        buildCalendar();
        ProfilePage::Embed::prefetch(WIN, REN);
        TypingBackend::HomeStats hs0 = TypingBackend::computeHomeStats(0, TypingBackend::TimeRange::ALL);
        TypingBackend::HomeStats hs1 = TypingBackend::computeHomeStats(1, TypingBackend::TimeRange::ALL);
        int pk = std::max((int)std::lround(hs0.peakWpm), (int)std::lround(hs1.peakWpm));
        int tcnt = (int)TypingBackend::allSavedSessions().size();
        int accAvg = tcnt > 0 ? (int)std::lround((hs0.testCount > 0 && hs1.testCount > 0) ? (hs0.avgAcc + hs1.avgAcc) * 0.5f : (hs0.testCount > 0 ? hs0.avgAcc : hs1.avgAcc)) : 0;
        ProfilePage::Embed::syncFromHud("", pk, accAvg, hs0.streakDays, tcnt);
        if (gNamePromptForceOpen || (!hasDirectTarget && !ProfilePage::Embed::hasSavedUserName())) {
            gNamePromptOpen = true;
            gNamePromptOpenT = 0.f;
            gNamePromptShake = 0.f;
            gNamePromptFocused = false;
            gNamePromptAutoFocusDone = false;
            gNamePromptText.clear();
            gNamePromptErr.clear();
        }
    };
    if (!gSplashActive || gSplashFreeze || hasDirectTarget) {
        runDeferredStartupInit();
    }
    TypingBackend::setGlobalRetryHandler([&](const TypingBackend::AttemptConfig& acfg) {
        int fw = 1280, fh = 720; SDL_GetRenderOutputSize(REN, &fw, &fh);
        closeActivePanel();
        if (acfg.kind == TypingBackend::EngineKind::Exam) {
            ExamTyping::Config ecfg;
            ecfg.language         = acfg.language;
            ecfg.difficulty       = acfg.difficulty;
            ecfg.durationMin      = acfg.durationMin;
            ecfg.useBackspace     = acfg.useBackspace;
            ecfg.backspaceWordLock = acfg.backspaceWordLock;
            ecfg.highlightRunning = acfg.highlightRunning;
            ecfg.highlightWrong   = acfg.highlightWrong;
            ecfg.colorCorrect     = acfg.colorCorrect;
            ecfg.colorWrong       = acfg.colorWrong;
            ecfg.examName         = acfg.examName;
            ecfg.subExamName      = acfg.subExamName;
            ecfg.keystrokeTarget  = acfg.keystrokeTarget;
            ecfg.topic            = acfg.topic;
            ecfg.paragraphText    = acfg.paragraphText;
            ExamTyping::Embed::open(WIN, REN, fw, fh, ecfg);
        } else if (acfg.kind == TypingBackend::EngineKind::InstantSprint) {
            InstantSprint::Embed::openDirect(WIN, REN, fw, fh, acfg.language == "hi" ? 1 : 0, acfg.durationMin);
        } else {
            TypingTestSession::Config tcfg;
            tcfg.language         = acfg.language;
            tcfg.difficulty       = acfg.difficulty;
            tcfg.durationMin      = acfg.durationMin;
            tcfg.useBackspace     = acfg.useBackspace;
            tcfg.highlightRunning = acfg.highlightRunning;
            tcfg.highlightWrong   = acfg.highlightWrong;
            tcfg.colorCorrect     = acfg.colorCorrect;
            tcfg.colorWrong       = acfg.colorWrong;
            tcfg.topic            = acfg.topic;
            tcfg.paragraphText    = acfg.paragraphText;
            TypingTestSession::Mode md = (acfg.kind == TypingBackend::EngineKind::Raw)
                ? TypingTestSession::Mode::Raw : TypingTestSession::Mode::Custom;
            TypingTestSession::open(WIN, REN, fw, fh, md, tcfg);
        }
    });
    TypingTestSetup::setSingleColumnMode(isPhoneUi());
    if (openGameOnStart) TypingArcade::Embed::open(REN, isPhoneUi() ? initW : 860, isPhoneUi() ? initH : 680, (int)W, (int)H, ProfilePage::Embed::userName());
    else if (openLearnOnStart) LearnTyping::Embed::open(WIN, REN, isPhoneUi() ? initW : 860, isPhoneUi() ? initH : 680, (int)W, (int)H, ProfilePage::Embed::userName());
    else if (openRaceOnStart) {
        int fw = 1280, fh = 720; SDL_GetRenderOutputSize(REN, &fw, &fh);
        TypingRace::Embed::open(WIN, REN, fw, fh, ProfilePage::Embed::userName());
    } else if (openSprintOnStart) {
        int fw = 1280, fh = 720; SDL_GetRenderOutputSize(REN, &fw, &fh);
        InstantSprint::Embed::open(WIN, REN, fw, fh, ProfilePage::Embed::userName());
    } else if (openTypingCustomOnStart || openTypingRowOnStart) {
        int fw = 1280, fh = 720; SDL_GetRenderOutputSize(REN, &fw, &fh);
        std::string lang = openTypingHiOnStart ? "hi" : "en";
        std::string diff = openTypingAdvOnStart ? "advanced" : "standard";
        const auto& items = ParagraphBank::listFor(lang, diff);
        TypingTestSession::Config cfg;
        cfg.language = lang;
        cfg.difficulty = diff;
        cfg.playerName = ProfilePage::Embed::userName();
        if (!items.empty()) {
            cfg.topic = items[0].topic;
            cfg.paragraphText = items[0].text;
        }
        TypingTestSession::Mode md = openTypingRowOnStart ? TypingTestSession::Mode::Raw
                                                          : TypingTestSession::Mode::Custom;
        TypingTestSession::open(WIN, REN, fw, fh, md, cfg);
    } else if (openExamConfigOnStart) {
        ExamConfig::Embed::open(WIN, REN, isPhoneUi() ? initW : 456, isPhoneUi() ? initH : 680, ProfilePage::Embed::userName());
        if (openExamArOnStart) ExamConfig::Embed::setArModeForTest(true, openTypingHiOnStart ? "hi" : "en");
        if (openParaStepOnStart) TypingTestSetup::openParagraphPanel();
    } else if (openTestHistoryOnStart) {
        TestHistoryPage::Embed::open(WIN, REN, isPhoneUi() ? initW : 860, isPhoneUi() ? initH : 680);
    } else if (openReviewOnStart) {
        int fw = 1280, fh = 720; SDL_GetRenderOutputSize(REN, &fw, &fh);
        TypingBackend::AttemptConfig acfg;
        acfg.kind = TypingBackend::EngineKind::Custom;
        acfg.language = openReviewHiOnStart ? "hi" : "en";
        acfg.difficulty = "standard";
        acfg.durationMin = 1;
        acfg.topic = openReviewHiOnStart ? "Hindi Review Demo" : "English Review Demo";
        acfg.paragraphText = openReviewHiOnStart
            ? "अभ्यास से ही कौशल निखरता है और हर दिन की मेहनत सफलता की ओर ले जाती है"
            : "practice turns focus into steady typing fluency with rhythm and clean posture every single day";
        TypingBackend::Attempt att;
        att.init(acfg, TypingBackend::splitWordsUtf8(acfg.paragraphText));
        double simT = 1.0;
        const std::vector<std::string> wds = TypingBackend::splitWordsUtf8(acfg.paragraphText);
        for (size_t wi = 0; wi < wds.size(); ++wi) {
            std::string typed = wds[wi];
            if (wi == 3) typed = openReviewHiOnStart ? "गलत" : "tpying";
            if (wi == 7) typed = openReviewHiOnStart ? "शब्द" : "rhytm";
            // Type UTF-8 codepoints sequentially for simulated telemetry
            for (size_t p = 0; p < typed.size();) {
                unsigned char c = (unsigned char)typed[p];
                size_t clen = (c < 0x80) ? 1 : ((c & 0xE0) == 0xC0) ? 2 : ((c & 0xF0) == 0xE0) ? 3 : 4;
                if (p + clen > typed.size()) clen = typed.size() - p;
                att.typeToken(typed.substr(p, clen), simT);
                p += clen;
                simT += 0.14;
            }
            if (wi + 1 < wds.size()) {
                att.typeToken(" ", simT);
                simT += 0.16;
            }
        }
        att.finish(simT, false);
        if (openReviewEmbeddedOnStart) openEmbeddedReview(att.buildResult(simT, false));
        else ReviewPage::Embed::open(WIN, REN, fw, fh, att.buildResult(simT, false), true);
    } else if (openExamTypingOnStart) {
        int fw = 1280, fh = 720; SDL_GetRenderOutputSize(REN, &fw, &fh);
        std::string lang = openTypingHiOnStart ? "hi" : "en";
        const auto& items = ParagraphBank::listFor(lang, "standard");
        ExamTyping::Config ecfg;
        ecfg.language = lang;
        ecfg.difficulty = "standard";
        ecfg.durationMin = 15;
        ecfg.useBackspace = true;
        ecfg.highlightRunning = false;
        ecfg.highlightWrong = false;
        ecfg.colorCorrect = false;
        ecfg.colorWrong = false;
        ecfg.playerName = ProfilePage::Embed::userName();
        ecfg.examName = "SSC";
        ecfg.subExamName = "CGL";
        ecfg.keystrokeTarget = 2000;
        if (!items.empty()) {
            ecfg.topic = items[0].topic;
            ecfg.paragraphText = items[0].text;
        }
        ExamTyping::Embed::open(WIN, REN, fw, fh, ecfg);
    } else if (openTypingTestOnStart) {
        TypingTestSetup::open(WIN, REN, isPhoneUi() ? initW : 456, isPhoneUi() ? initH : 680, isPhoneUi() ? initW : 456, isPhoneUi() ? initH : 680, ProfilePage::Embed::userName(), "typing-test");
        TypingTestSetup::setSelection(openTypingHiOnStart ? "hi" : "en", openTypingAdvOnStart ? "advanced" : "standard");
        if (openParaStepOnStart) TypingTestSetup::openParagraphPanel();
    } else if (openCustomConfigOnStart) {
        CustomTypingConfig::setSingleColumnMode(isPhoneUi());
        CustomTypingConfig::open(WIN, REN, isPhoneUi() ? initW : 929, isPhoneUi() ? initH : 688);
        if (openCustomConfigNbOnStart) CustomTypingConfig::selectTabForTest(true);
        else if (openNotebookSampleOnStart) {
            CustomTypingConfig::setOwnTextForTest(
                openNotebookHiOnStart ? "भारत का संविधान हमें स्वतंत्रता और समानता देता है।"
                                      : "Practice makes typing effortless and precise across longer custom essays.",
                openNotebookHiOnStart ? "hi" : "en", 5);
        }
    } else if (openNotebookOnStart) {
        int fw = 1280, fh = 720; SDL_GetRenderOutputSize(REN, &fw, &fh);
        NotebookSession::Config ncfg;
        ncfg.language = openNotebookHiOnStart ? "hi" : "en";
        ncfg.durationMin = 15;
        ncfg.targetEnabled = true;
        ncfg.targetWords = true;
        ncfg.targetValue = 50;
        NotebookSession::Embed::open(WIN, REN, fw, fh, ncfg);
        if (openNotebookSampleOnStart) {
            NotebookSession::Embed::injectTextForTest(
                openNotebookHiOnStart ? "नियमित अभ्यास से हिंदी मंगल इनस्क्रिप्ट टाइपिंग तेज और सटीक होती है। "
                                      : "Steady rhythmic typing in the notebook builds endurance and focus.",
                0.28);
            if (openNotebookResultOnStart) {
                NotebookSession::Embed::finishForTest("Session Complete!");
            }
        }
    } else if (openOnlineHubOnStart) {
        int fw = 1280, fh = 720; SDL_GetRenderOutputSize(REN, &fw, &fh);
        OnlineTestHub::setPhoneMode(isPhoneDevice());
        OnlineTestHub::open(WIN, REN, fw, fh, ProfilePage::Embed::userName(), openOnlineCreateOnStart, openOnlinePassagesOnStart, openOnlineArOnStart);
    } else if (openProfileOnStart || openProfileMsgOnStart || openProfileFbOnStart || openProfileBadgesOnStart || openProfilePrivOnStart) {
        TypingBackend::HomeStats hs0 = TypingBackend::computeHomeStats(0, TypingBackend::TimeRange::ALL);
        int tcnt = (int)TypingBackend::allSavedSessions().size();
        ProfilePage::Embed::syncFromHud("", (int)std::lround(hs0.peakWpm), (int)std::lround(hs0.avgAcc), hs0.streakDays, tcnt);
        ProfilePage::Embed::open(WIN, REN, isPhoneUi() ? initW : 520, isPhoneUi() ? initH : 680, isPhoneUi() ? initW : 380, isPhoneUi() ? initH : 680);
        if (openProfileMsgOnStart) ProfilePage::Embed::openRightMessages();
        else if (openProfileFbOnStart) ProfilePage::Embed::openRightFeedback();
        else if (openProfileBadgesOnStart) ProfilePage::Embed::openRightBadges();
        else if (openProfilePrivOnStart) ProfilePage::Embed::openRightPrivacy();
    }

    if (startHiOnBoot) { lang = 1; langPos = 1.f; }

    CustomTypingConfig::setStartOwnTextHandler([&](const CustomTypingConfig::OwnTextLaunch& ot) {
        int fw = 1280, fh = 720; SDL_GetRenderOutputSize(REN, &fw, &fh);
        TypingTestSession::Config cfg;
        cfg.language         = ot.language;
        cfg.difficulty       = "standard";
        cfg.durationMin      = std::max(1, ot.durationMin);
        cfg.useBackspace     = ot.useBackspace;
        cfg.highlightRunning = ot.highlightRunning;
        cfg.highlightWrong   = ot.highlightWrong;
        cfg.colorCorrect     = ot.colorCorrect;
        cfg.colorWrong       = ot.colorWrong;
        cfg.playerName       = ProfilePage::Embed::userName();
        cfg.topic            = "Custom Text";
        cfg.paragraphText    = ot.text;
        CustomTypingConfig::close();
        TypingTestSession::open(WIN, REN, fw, fh, TypingTestSession::Mode::Custom, cfg);
    });

    CustomTypingConfig::setStartNotebookHandler([&](const CustomTypingConfig::NotebookLaunch& nb) {
        int fw = 1280, fh = 720; SDL_GetRenderOutputSize(REN, &fw, &fh);
        NotebookSession::Config ncfg;
        ncfg.language         = nb.language;
        ncfg.durationMin      = nb.durationMin;
        ncfg.targetEnabled    = nb.targetEnabled;
        ncfg.targetWords      = nb.targetWords;
        ncfg.targetValue      = nb.targetValue;
        ncfg.useBackspace     = nb.useBackspace;
        ncfg.highlightRunning = nb.highlightRunning;
        CustomTypingConfig::close();
        NotebookSession::Embed::open(WIN, REN, fw, fh, ncfg);
    });

    TypingTestSession::setModeChangedHandler([](TypingTestSession::Mode m) {
        TypingTestSetup::setTestMode(m == TypingTestSession::Mode::Raw ? "raw" : "custom");
    });

    // Launch the configured typing test or exam session with the chosen paragraph.
    TypingTestSetup::setStartHandler([&](const std::string& paragraphText) {
        const TypingTestSetup::ConfigState& sc = TypingTestSetup::state();
        int fw = 1280, fh = 720; SDL_GetRenderOutputSize(REN, &fw, &fh);
        if (sc.source == "exam") {
            ExamTyping::Config ecfg;
            ecfg.language         = sc.language;
            ecfg.difficulty       = sc.difficulty;
            ecfg.durationMin      = sc.duration;
            ecfg.useBackspace     = sc.useBackspace;
            ecfg.backspaceWordLock = ExamConfig::Embed::state().backspaceWordLock;
            ecfg.highlightRunning = sc.highlightRunning;
            ecfg.highlightWrong   = sc.highlightWrong;
            ecfg.colorCorrect     = sc.colorCorrect;
            ecfg.colorWrong       = sc.colorWrong;
            ecfg.playerName       = sc.playerName;
            ecfg.examName         = sc.examName;
            ecfg.subExamName      = sc.subExamName;
            ecfg.keystrokeTarget  = sc.keystrokeTarget;
            ecfg.topic            = sc.selectedParagraphTopic;
            ecfg.paragraphText    = paragraphText;
            ExamConfig::Embed::close();
            TypingTestSetup::close();
            ExamTyping::Embed::open(WIN, REN, fw, fh, ecfg);
            return;
        }
        TypingTestSession::Config cfg;
        cfg.language         = sc.language;
        cfg.difficulty       = sc.difficulty;
        cfg.durationMin      = sc.duration;
        cfg.useBackspace     = sc.useBackspace;
        cfg.highlightRunning = sc.highlightRunning;
        cfg.highlightWrong   = sc.highlightWrong;
        cfg.colorCorrect     = sc.colorCorrect;
        cfg.colorWrong       = sc.colorWrong;
        cfg.playerName       = sc.playerName;
        cfg.topic            = sc.selectedParagraphTopic;
        cfg.paragraphText    = paragraphText;
        TypingTestSession::Mode md = (sc.testMode == "raw") ? TypingTestSession::Mode::Raw
                                                            : TypingTestSession::Mode::Custom;
        TypingTestSetup::close();
        TypingTestSession::open(WIN, REN, fw, fh, md, cfg);
    });

    bool running = true;
    bool inBackground = false;
    bool hudSeenFinger = false;
    Uint64 freq = SDL_GetPerformanceFrequency(), last = SDL_GetPerformanceCounter(), nextFitCheck = 0;
    double animTime = 0.0;
    while (running) {
        if (inBackground) {
            SDL_Event be;
            if (SDL_WaitEventTimeout(&be, 250)) {
                do {
                    if (be.type == SDL_EVENT_QUIT || be.type == SDL_EVENT_TERMINATING) { running = false; break; }
                    if (be.type == SDL_EVENT_LOW_MEMORY || be.type == SDL_EVENT_RENDER_TARGETS_RESET || be.type == SDL_EVENT_RENDER_DEVICE_RESET) {
                        resetAllRenderAssets();
                    }
                    if (be.type == SDL_EVENT_WILL_ENTER_FOREGROUND || be.type == SDL_EVENT_DID_ENTER_FOREGROUND) {
                        inBackground = false;
                        last = SDL_GetPerformanceCounter();
                        break;
                    }
                } while (SDL_PollEvent(&be));
            }
            if (!running) break;
            if (deferredInitDone) FirebaseClient::pollCallbacks();
            continue;
        }
        Uint64 fitNow = SDL_GetTicks();
        if (fitDisplay && fitNow >= nextFitCheck) {
            nextFitCheck = fitNow + 150;
            fitWindowToDisplay();
        }
        int cachedFw = 1280, cachedFh = 720;
        SDL_GetRenderOutputSize(REN, &cachedFw, &cachedFh);
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_LOW_MEMORY) {
                resetAllRenderAssets();
                continue;
            }
            if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_DID_ENTER_BACKGROUND) {
                inBackground = true;
                resetHudPointerState();
                // Release GPU caches promptly on Android backgrounding to reduce OOM-kill risk.
                resetAllRenderAssets();
                continue;
            }
            if (e.type == SDL_EVENT_WILL_ENTER_FOREGROUND || e.type == SDL_EVENT_DID_ENTER_FOREGROUND) {
                inBackground = false;
                last = SDL_GetPerformanceCounter();
                SDL_GetRenderOutputSize(REN, &cachedFw, &cachedFh);
                continue;
            }
            if (displayTransitionPending()) {
                if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_TERMINATING) { running = false; break; }
                if (e.type == SDL_EVENT_RENDER_TARGETS_RESET || e.type == SDL_EVENT_RENDER_DEVICE_RESET) resetAllRenderAssets();
                continue;
            }
            if (e.type == SDL_EVENT_WINDOW_RESIZED || e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
                SDL_GetRenderOutputSize(REN, &cachedFw, &cachedFh);
            }
            SDL_ConvertEventToRenderCoordinates(REN, &e);
            // SDL synthesizes mouse events for touch input (which == SDL_TOUCH_MOUSEID).
            // Every screen handles the real SDL_EVENT_FINGER_* events, so drop the
            // synthetic mouse duplicates here. Otherwise the first touch enters the
            // mouse drag path with gPhoneFingerId == 0, and the following finger events
            // (fingerID 1) are ignored, leaving gPhoneDragging stuck and touch dead.
            if ((e.type == SDL_EVENT_MOUSE_MOTION && e.motion.which == SDL_TOUCH_MOUSEID) ||
                ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) && e.button.which == SDL_TOUCH_MOUSEID) ||
                (e.type == SDL_EVENT_MOUSE_WHEEL && e.wheel.which == SDL_TOUCH_MOUSEID)) {
                continue;
            }
            if (gSplashActive) {
                if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_TERMINATING) { running = false; break; }
                if (e.type == SDL_EVENT_RENDER_TARGETS_RESET || e.type == SDL_EVENT_RENDER_DEVICE_RESET) resetAllRenderAssets();
                if (e.type == SDL_EVENT_DISPLAY_ORIENTATION || e.type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED) {
                    if (fitDisplay) fitWindowToDisplay();
                }
                if (!gSplashFreeze && gSplashT > 0.25f && gSplashT < SPLASH_HOLD_END &&
                    (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_KEY_DOWN)) {
                    gSplashT = SPLASH_HOLD_END;
                }
                continue;
            }
            if (gNamePromptOpen) {
                if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_TERMINATING) { running = false; break; }
                if (e.type == SDL_EVENT_RENDER_TARGETS_RESET || e.type == SDL_EVENT_RENDER_DEVICE_RESET) {
                    resetAllRenderAssets();
                    continue;
                }
                if (e.type == SDL_EVENT_DISPLAY_ORIENTATION || e.type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED) {
                    if (fitDisplay) fitWindowToDisplay();
                    continue;
                }
                if (e.type == SDL_EVENT_TEXT_INPUT && e.text.text) {
                    if (!gNamePromptFocused) focusNamePrompt(true);
                    appendPromptName(e.text.text);
                } else if (e.type == SDL_EVENT_KEY_DOWN) {
                    SDL_Keycode k = e.key.key;
                    SDL_Keymod m = e.key.mod;
                    bool ctrl = (m & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
                    if (k == SDLK_BACKSPACE) {
                        popPromptNameChar();
                    } else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) {
                        submitNamePrompt();
                    } else if (k == SDLK_V && ctrl) {
                        if (char* clip = SDL_GetClipboardText()) {
                            appendPromptName(clip);
                            SDL_free(clip);
                        }
                    } else if (!e.key.repeat && (k == SDLK_ESCAPE || k == SDLK_AC_BACK)) {
                        gNamePromptShake = 0.65f;
                    }
                } else if (e.type == SDL_EVENT_MOUSE_MOTION) {
                    mx = e.motion.x; my = e.motion.y;
                } else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT) {
                    mx = e.button.x; my = e.button.y;
                } else if (e.type == SDL_EVENT_MOUSE_BUTTON_UP && e.button.button == SDL_BUTTON_LEFT) {
                    mx = e.button.x; my = e.button.y;
                    if (ptInFRect(gNamePromptBtnR, mx, my)) submitNamePrompt();
                    else if (ptInFRect(gNamePromptInputR, mx, my)) focusNamePrompt(true);
                    else focusNamePrompt(false);
                } else if (e.type == SDL_EVENT_FINGER_DOWN) {
                    hudSeenFinger = true;
                    mx = e.tfinger.x; my = e.tfinger.y;
                } else if (e.type == SDL_EVENT_FINGER_UP) {
                    hudSeenFinger = true;
                    float tx = e.tfinger.x, ty = e.tfinger.y;
                    if (ptInFRect(gNamePromptBtnR, tx, ty)) submitNamePrompt();
                    else if (ptInFRect(gNamePromptInputR, tx, ty)) focusNamePrompt(true);
                    else focusNamePrompt(false);
                    mx = my = -9999;
                }
                continue;
            }
            if (InstantSprint::Embed::isOpen() || TypingRace::Embed::isOpen() ||
                OnlineTestHub::isFullscreenOpen() ||
                TypingTestSession::isOpen() || NotebookSession::Embed::isOpen() ||
                ExamTyping::Embed::isOpen() || (ReviewPage::Embed::isOpen() && !gReviewEmbedded) ||
                TypingArcade::Embed::inFullscreenGame() || LearnTyping::Embed::inFullscreenSession()) {
                if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_TERMINATING) { running = false; break; }
                if (e.type == SDL_EVENT_RENDER_TARGETS_RESET || e.type == SDL_EVENT_RENDER_DEVICE_RESET) {
                    resetAllRenderAssets();
                }
                if (e.type == SDL_EVENT_DISPLAY_ORIENTATION || e.type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED) {
                    if (fitDisplay) fitWindowToDisplay();
                }
                float fx = 0, fy = 0; bool inside = true;
                if (e.type == SDL_EVENT_MOUSE_MOTION) { fx = e.motion.x; fy = e.motion.y; }
                else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) { fx = e.button.x; fy = e.button.y; }
                else if (e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_FINGER_MOTION || e.type == SDL_EVENT_FINGER_CANCELED) { fx = e.tfinger.x; fy = e.tfinger.y; }
                int fw = cachedFw, fh = cachedFh;
                if (ReviewPage::Embed::isOpen() && !OnlineTestHub::isFullscreenOpen())
                    ReviewPage::Embed::onEvent(e, fx, fy, fw, fh);
                else if (OnlineTestHub::isFullscreenOpen())
                    OnlineTestHub::onEventFullscreen(e, fx, fy, fw, fh);
                else if (InstantSprint::Embed::isOpen())
                    InstantSprint::Embed::onEvent(e, fx, fy, fw, fh);
                else if (TypingRace::Embed::isOpen())
                    TypingRace::Embed::onEvent(e, fx, fy, fw, fh);
                else if (TypingTestSession::isOpen())
                    TypingTestSession::onEvent(e, fx, fy, fw, fh);
                else if (NotebookSession::Embed::isOpen())
                    NotebookSession::Embed::onEvent(e, fx, fy, fw, fh);
                else if (ExamTyping::Embed::isOpen())
                    ExamTyping::Embed::onEvent(e, fx, fy, fw, fh);
                else {
                    int pw = std::max(64, (int)std::lround(gamePanelRect.w > 0 ? gamePanelRect.w - 4 * SC : W * 0.68f));
                    int ph = std::max(64, (int)std::lround(gamePanelRect.h > 0 ? gamePanelRect.h - 4 * SC : H - 28 * SC));
                    if (TypingArcade::Embed::inFullscreenGame())
                        TypingArcade::Embed::onEvent(e, fx, fy, inside, pw, ph, (int)W, (int)H);
                    else
                        LearnTyping::Embed::onEvent(e, fx, fy, inside, pw, ph, (int)W, (int)H);
                }
                continue;
            }
            if (gReviewEmbedded && ReviewPage::Embed::isOpen()) {
                const bool isKey = (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP);
                const bool isMotion = (e.type == SDL_EVENT_MOUSE_MOTION);
                const bool isMouseBtn = (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP);
                const bool isWheel = (e.type == SDL_EVENT_MOUSE_WHEEL);
                const bool isFinger = (e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_FINGER_MOTION ||
                                       e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_FINGER_CANCELED);
                if (isKey || isMotion || isMouseBtn || isWheel || isFinger) {
                    int fw = cachedFw, fh = cachedFh;
                    int rpx = 0, rpy = 0, rpw = 0, rph = 0;
                    hudReviewPanelGeom(fw, fh, rpx, rpy, rpw, rph);
                    if (isKey) {
                        ReviewPage::Embed::onEvent(e, mx - rpx, my - rpy, rpw, rph);
                        continue;
                    }
                    float gx = 0, gy = 0;
                    if (isMotion) { gx = e.motion.x; gy = e.motion.y; }
                    else if (isMouseBtn) { gx = e.button.x; gy = e.button.y; }
                    else if (isWheel) { gx = mx; gy = my; }
                    else if (e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_FINGER_MOTION ||
                             e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_FINGER_CANCELED) { gx = e.tfinger.x; gy = e.tfinger.y; }
                    const bool touchMouse = (isMotion && e.motion.which == SDL_TOUCH_MOUSEID) ||
                                            (isMouseBtn && e.button.which == SDL_TOUCH_MOUSEID);
                    if (isFinger) hudSeenFinger = true;
                    if (hudSeenFinger && touchMouse) continue;
                    float lx = gx - rpx, ly = gy - rpy;
                    bool inside = (lx >= 0 && lx < rpw && ly >= 0 && ly < rph);
                    if (isMotion) {
                        mx = gx; my = gy;
                        ReviewPage::Embed::onEvent(e, lx, ly, rpw, rph);
                        if (inside) continue;
                    } else if (isMouseBtn) {
                        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                            if (e.button.button == SDL_BUTTON_LEFT && inside) {
                                ReviewPage::Embed::onEvent(e, lx, ly, rpw, rph);
                                gReviewPtrCaptured = true;
                                continue;
                            }
                            if (inside) continue;
                        } else {
                            if (gReviewPtrCaptured) {
                                ReviewPage::Embed::onEvent(e, lx, ly, rpw, rph);
                                gReviewPtrCaptured = false;
                                continue;
                            }
                            if (inside) continue;
                        }
                    } else if (isWheel) {
                        if (inside) { ReviewPage::Embed::onEvent(e, lx, ly, rpw, rph); continue; }
                    } else if (isFinger) {
                        if (e.type == SDL_EVENT_FINGER_DOWN) {
                            if (inside) {
                                ReviewPage::Embed::onEvent(e, lx, ly, rpw, rph);
                                gReviewPtrCaptured = true;
                                continue;
                            }
                        } else if (e.type == SDL_EVENT_FINGER_MOTION) {
                            if (gReviewPtrCaptured) { ReviewPage::Embed::onEvent(e, lx, ly, rpw, rph); continue; }
                        } else {
                            if (gReviewPtrCaptured) {
                                ReviewPage::Embed::onEvent(e, lx, ly, rpw, rph);
                                gReviewPtrCaptured = false;
                                continue;
                            }
                            if (inside) continue;
                        }
                    }
                }
            }
            if ((gamePanelOpen() || ProfilePage::Embed::isOpen() || TypingTestSetup::isConfigOpen() || ExamConfig::Embed::isOpen() || CustomTypingConfig::isOpen()) && !calOpenT) {
                const bool isTouchMouseEv = (e.type == SDL_EVENT_MOUSE_MOTION && e.motion.which == SDL_TOUCH_MOUSEID) ||
                                            ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) && e.button.which == SDL_TOUCH_MOUSEID);
                if (hudSeenFinger && isTouchMouseEv) continue;
                const bool phoneEv = isPhoneUi();
                auto coordsFor = [&](const SDL_FRect& pr, int& pw, int& ph, float& lx, float& ly, bool& inside) {
                    float gx = phoneEv ? 0.f : (pr.x + 2 * SC);
                    float gy = phoneEv ? 0.f : (pr.y + 2 * SC);
                    pw = std::max(64, (int)std::lround(phoneEv ? W : (pr.w - 4 * SC)));
                    ph = std::max(64, (int)std::lround(phoneEv ? H : (pr.h - 4 * SC)));
                    lx = -1; ly = -1; inside = false;
                    if (e.type == SDL_EVENT_MOUSE_MOTION) { lx = e.motion.x - gx; ly = e.motion.y - gy; inside = (lx >= 0 && lx < pw && ly >= 0 && ly < ph); }
                    else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) { lx = e.button.x - gx; ly = e.button.y - gy; inside = (lx >= 0 && lx < pw && ly >= 0 && ly < ph); }
                    else if (e.type == SDL_EVENT_MOUSE_WHEEL) { lx = mx - gx; ly = my - gy; inside = (lx >= 0 && lx < pw && ly >= 0 && ly < ph); }
                    else if (e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_FINGER_MOTION || e.type == SDL_EVENT_FINGER_CANCELED) { lx = e.tfinger.x - gx; ly = e.tfinger.y - gy; inside = (lx >= 0 && lx < pw && ly >= 0 && ly < ph); }
                };
                if (e.type != SDL_EVENT_QUIT && e.type != SDL_EVENT_TERMINATING) {
                    if (gamePanelOpen()) {
                        int pw = 0, ph = 0; float lx = 0, ly = 0; bool inside = false;
                        coordsFor(gamePanelRect, pw, ph, lx, ly, inside);
                        if (LearnTyping::Embed::isOpen()) LearnTyping::Embed::onEvent(e, lx, ly, inside, pw, ph, (int)W, (int)H);
                        else if (TestHistoryPage::Embed::isOpen()) TestHistoryPage::Embed::onEvent(e, lx, ly, inside, pw, ph);
                        else if (CustomTypingConfig::isOpen()) {
                            CustomTypingConfig::setSingleColumnMode(phoneEv);
                            CustomTypingConfig::onEvent(e, lx, ly, inside, pw, ph);
                        } else TypingArcade::Embed::onEvent(e, lx, ly, inside, pw, ph, (int)W, (int)H);
                    } else if (ProfilePage::Embed::isOpen()) {
                        if (phoneEv && ProfilePage::Embed::isRightOpen()) {
                            int rw = 0, rh = 0; float rxp = 0, ryp = 0; bool rinside = false;
                            coordsFor(rightPanelRect, rw, rh, rxp, ryp, rinside);
                            ProfilePage::Embed::onEventRight(e, rxp, ryp, rinside, rw, rh);
                        } else {
                            int mw = 0, mh = 0; float mxp = 0, myp = 0; bool minside = false;
                            coordsFor(midPanelRect, mw, mh, mxp, myp, minside);
                            ProfilePage::Embed::onEventMid(e, mxp, myp, minside, mw, mh);
                            bool rinside = false;
                            if (!phoneEv && ProfilePage::Embed::isRightOpen()) {
                                int rw = 0, rh = 0; float rxp = 0, ryp = 0;
                                coordsFor(rightPanelRect, rw, rh, rxp, ryp, rinside);
                                ProfilePage::Embed::onEventRight(e, rxp, ryp, rinside, rw, rh);
                            }
                            if (!minside && !rinside &&
                                ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT) ||
                                 e.type == SDL_EVENT_FINGER_DOWN)) {
                                ProfilePage::Embed::clearFocus();
                            }
                        }
                    } else if (ExamConfig::Embed::isOpen()) {
                        if (phoneEv && TypingTestSetup::isParagraphOpen()) {
                            int rw = 0, rh = 0; float rxp = 0, ryp = 0; bool rinside = false;
                            coordsFor(rightPanelRect, rw, rh, rxp, ryp, rinside);
                            TypingTestSetup::onEventParagraph(e, rxp, ryp, rinside, rw, rh);
                        } else {
                            int mw = 0, mh = 0; float mxp = 0, myp = 0; bool minside = false;
                            coordsFor(midPanelRect, mw, mh, mxp, myp, minside);
                            ExamConfig::Embed::onEvent(e, mxp, myp, minside, mw, mh);
                            if (!phoneEv && TypingTestSetup::isParagraphOpen()) {
                                int rw = 0, rh = 0; float rxp = 0, ryp = 0; bool rinside = false;
                                coordsFor(rightPanelRect, rw, rh, rxp, ryp, rinside);
                                TypingTestSetup::onEventParagraph(e, rxp, ryp, rinside, rw, rh);
                            }
                        }
                    } else if (TypingTestSetup::isConfigOpen()) {
                        if (phoneEv && TypingTestSetup::isParagraphOpen()) {
                            int rw = 0, rh = 0; float rxp = 0, ryp = 0; bool rinside = false;
                            coordsFor(rightPanelRect, rw, rh, rxp, ryp, rinside);
                            TypingTestSetup::onEventParagraph(e, rxp, ryp, rinside, rw, rh);
                        } else {
                            int mw = 0, mh = 0; float mxp = 0, myp = 0; bool minside = false;
                            coordsFor(midPanelRect, mw, mh, mxp, myp, minside);
                            TypingTestSetup::onEventConfig(e, mxp, myp, minside, mw, mh);
                            if (!phoneEv && TypingTestSetup::isParagraphOpen()) {
                                int rw = 0, rh = 0; float rxp = 0, ryp = 0; bool rinside = false;
                                coordsFor(rightPanelRect, rw, rh, rxp, ryp, rinside);
                                TypingTestSetup::onEventParagraph(e, rxp, ryp, rinside, rw, rh);
                            }
                        }
                    }
                }
            }
            const bool phoneScrollable = isPhoneUi() && !isLandscapeOnlyScreenActive() &&
                !ReviewPage::Embed::isOpen() && !gamePanelOpen() && !ProfilePage::Embed::isOpen() &&
                !TypingTestSetup::isConfigOpen() && !ExamConfig::Embed::isOpen() &&
                !CustomTypingConfig::isOpen() && !calOpenT;
            switch (e.type) {
            case SDL_EVENT_QUIT: running = false; break;
            case SDL_EVENT_MOUSE_MOTION:
                if (hudSeenFinger && e.motion.which == SDL_TOUCH_MOUSEID) break;
                mx = e.motion.x; my = e.motion.y;
                if (gPhoneDragging && phoneScrollable) {
                    if (!gPhoneDragMoved && std::hypot(mx - gPhoneDownX, my - gPhoneDownY) > 8.f * SC) {
                        gPhoneDragMoved = true; pressedId = -1;
                    }
                    if (gPhoneDragMoved) {
                        float dy = my - gPhoneLastY;
                        Uint64 ns = SDL_GetTicksNS();
                        float mdt = gPhoneLastMoveNs ? clampf((float)(ns - gPhoneLastMoveNs) / 1e9f, 0.004f, 0.1f) : 0.016f;
                        gPhoneDragVel = lerpf(gPhoneDragVel, clampf(-dy / mdt, -2400.f, 2400.f), 0.45f);
                        gPhoneLastMoveNs = ns;
                        gPhoneScrollY[gPhoneTab] = clampf(gPhoneScrollY[gPhoneTab] - dy, 0.f, gPhoneScrollMax[gPhoneTab]);
                    }
                    gPhoneLastY = my;
                }
                break;
            case SDL_EVENT_MOUSE_WHEEL:
                if (phoneScrollable && gPhoneScrollMax[gPhoneTab] > 1.f) {
                    float wy = (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED) ? -e.wheel.y : e.wheel.y;
                    gPhoneScrollY[gPhoneTab] = clampf(gPhoneScrollY[gPhoneTab] - wy * 48.f * SC, 0.f, gPhoneScrollMax[gPhoneTab]);
                    gPhoneScrollVel[gPhoneTab] = 0.f;
                }
                break;
            case SDL_EVENT_WINDOW_MOUSE_LEAVE: mx = my = -9999; gPhoneDragging = false; break;
            case SDL_EVENT_RENDER_TARGETS_RESET: case SDL_EVENT_RENDER_DEVICE_RESET:   // GPU context lost: drop every cached texture, they are rebuilt on demand
                resetAllRenderAssets(); break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
                if (hudSeenFinger && e.button.which == SDL_TOUCH_MOUSEID) break;
                if (e.button.button == SDL_BUTTON_LEFT) {
                    mx = e.button.x; my = e.button.y; mouseDown = true; pressedId = topHit(mx, my);
                    if (phoneScrollable && my < H - 72.f * SC) {
                        gPhoneDragging = true; gPhoneDragMoved = false; gPhoneFingerId = 0;
                        gPhoneDownX = mx; gPhoneDownY = gPhoneLastY = my; gPhoneDragVel = 0.f; gPhoneLastMoveNs = SDL_GetTicksNS();
                        gPhoneScrollVel[gPhoneTab] = 0.f;
                    }
                }
                break;
            case SDL_EVENT_MOUSE_BUTTON_UP: {
                if (hudSeenFinger && e.button.which == SDL_TOUCH_MOUSEID) break;
                if (e.button.button == SDL_BUTTON_LEFT) {
                    mx = e.button.x; my = e.button.y; mouseDown = false;
                    int id = topHit(mx, my);
                    bool match = !gPhoneDragMoved && (id >= 0 && (id == pressedId || ((id == ID_PROFILE || id == ID_PROFILE_BTN) && (pressedId == ID_PROFILE || pressedId == ID_PROFILE_BTN))));
                    if (match) activate(id);
                    if (gPhoneDragMoved) {
                        bool stale = (SDL_GetTicksNS() - gPhoneLastMoveNs) > 80000000ULL;
                        gPhoneScrollVel[gPhoneTab] = stale ? 0.f : clampf(gPhoneDragVel, -1800.f, 1800.f);
                    }
                    gPhoneDragging = false; gPhoneDragMoved = false; gPhoneDragVel = 0.f; pressedId = -1;
                }
                break;
            }
            case SDL_EVENT_FINGER_DOWN:
                hudSeenFinger = true;
                if (gPhoneDragging) break;
                gPhoneFingerId = e.tfinger.fingerID;
                mx = e.tfinger.x; my = e.tfinger.y; mouseDown = true; pressedId = topHit(mx, my);
                if (phoneScrollable && my < H - 72.f * SC) {
                    gPhoneDragging = true; gPhoneDragMoved = false;
                    gPhoneDownX = mx; gPhoneDownY = gPhoneLastY = my; gPhoneDragVel = 0.f; gPhoneLastMoveNs = SDL_GetTicksNS();
                    gPhoneScrollVel[gPhoneTab] = 0.f;
                }
                break;
            case SDL_EVENT_FINGER_MOTION:
                hudSeenFinger = true;
                if (gPhoneDragging && e.tfinger.fingerID != gPhoneFingerId) break;
                mx = e.tfinger.x; my = e.tfinger.y;
                if (gPhoneDragging && phoneScrollable) {
                    if (!gPhoneDragMoved && std::hypot(mx - gPhoneDownX, my - gPhoneDownY) > 8.f * SC) {
                        gPhoneDragMoved = true; pressedId = -1;
                    }
                    if (gPhoneDragMoved) {
                        float dy = my - gPhoneLastY;
                        Uint64 ns = SDL_GetTicksNS();
                        float mdt = gPhoneLastMoveNs ? clampf((float)(ns - gPhoneLastMoveNs) / 1e9f, 0.004f, 0.1f) : 0.016f;
                        gPhoneDragVel = lerpf(gPhoneDragVel, clampf(-dy / mdt, -2400.f, 2400.f), 0.45f);
                        gPhoneLastMoveNs = ns;
                        gPhoneScrollY[gPhoneTab] = clampf(gPhoneScrollY[gPhoneTab] - dy, 0.f, gPhoneScrollMax[gPhoneTab]);
                    }
                    gPhoneLastY = my;
                }
                break;
            case SDL_EVENT_FINGER_UP: case SDL_EVENT_FINGER_CANCELED:
                hudSeenFinger = true;
                if (gPhoneDragging && e.tfinger.fingerID != gPhoneFingerId) break;
                mx = e.tfinger.x; my = e.tfinger.y; mouseDown = false;
                if (e.type == SDL_EVENT_FINGER_UP) {
                    int id = topHit(mx, my);
                    bool match = !gPhoneDragMoved && (id >= 0 && (id == pressedId || ((id == ID_PROFILE || id == ID_PROFILE_BTN) && (pressedId == ID_PROFILE || pressedId == ID_PROFILE_BTN))));
                    if (match) activate(id);
                    if (gPhoneDragMoved) {
                        bool stale = (SDL_GetTicksNS() - gPhoneLastMoveNs) > 80000000ULL;
                        gPhoneScrollVel[gPhoneTab] = stale ? 0.f : clampf(gPhoneDragVel, -1800.f, 1800.f);
                    }
                }
                mx = my = -9999; // clear sticky hover after touch release
                gPhoneDragging = false; gPhoneDragMoved = false; gPhoneDragVel = 0.f; pressedId = -1;
                break;
            case SDL_EVENT_KEY_DOWN:
                if (!e.key.repeat) {
                    if ((e.key.key == SDLK_LSHIFT || e.key.key == SDLK_RSHIFT) && !shiftOn) { shiftOn = true; resetInspect(); }
                    if (e.key.key == SDLK_ESCAPE && calOpenT) calOpenT = false;
                }
                break;
            case SDL_EVENT_KEY_UP: if ((e.key.key == SDLK_LSHIFT || e.key.key == SDLK_RSHIFT) && shiftOn) { shiftOn = false; resetInspect(); } break;
            case SDL_EVENT_DISPLAY_ORIENTATION: case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
                if (fitDisplay) fitWindowToDisplay();
                break;
            // Resize needs no special handling: the whole layout is recomputed from the live output size every frame.
            case SDL_EVENT_WINDOW_RESIZED: case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: break;
            default: break;
            }
        }
        if (!running) break;
        if (inBackground) continue;
        Uint64 now = SDL_GetPerformanceCounter();
        float dt = std::min(0.05f, (float)(now - last) / (float)freq); last = now;
        static double accFrame = 0, accPresent = 0; static int accN = 0, frameNo = 0; static int geom0 = 0;
        if (deferredInitDone) FirebaseClient::pollCallbacks();
        // Hold rendering (and keep the transition backdrop on screen) until the
        // Android activity confirms the target orientation/surface is settled.
#if defined(SDL_PLATFORM_ANDROID)
        static int dbgLoop = 0;
        if (dbgLoop < 3) androidDebugLog(dbgLoop == 0 ? "main loop first syncDisplayMode" : "main loop syncDisplayMode again");
#endif
        if (syncDisplayMode()) {
            SDL_Delay(6);
            last = SDL_GetPerformanceCounter();
            continue;
        }
#if defined(SDL_PLATFORM_ANDROID)
        if (dbgLoop < 3) androidDebugLog("main loop before frame");
#endif
        animTime += dt;
        if (gSplashActive && !gSplashFreeze) {
            gSplashT += dt;
            if (gSplashT >= SPLASH_TOTAL) gSplashActive = false;
        }
        if (gNamePromptOpen && !gSplashActive && !gNamePromptAutoFocusDone && !shotPath) {
            gNamePromptAutoFocusDone = true;
            focusNamePrompt(true);
        }
        Uint64 f0 = SDL_GetPerformanceCounter();
        frame((float)animTime, dt);
        Uint64 f1 = SDL_GetPerformanceCounter();
#if defined(SDL_PLATFORM_ANDROID)
        if (dbgLoop < 3) { androidDebugLog("main loop after frame"); dbgLoop++; }
#endif
        // A screen can open or close inside frame() (embedded session start,
        // engine close/finish). If that changed the display mode, drop this
        // stale-orientation frame; syncDisplayMode() already showed the clean
        // backdrop and the new screen will render after rotation settles.
        if (syncDisplayMode()) {
            last = SDL_GetPerformanceCounter();
            continue;
        }
        if (shotPath && ++frameNo == shotFrame) { if (SDL_Surface* sf = SDL_RenderReadPixels(REN, nullptr)) { SDL_SaveBMP(sf, shotPath); SDL_DestroySurface(sf); } running = false; }
        SDL_RenderPresent(REN);
        if (!deferredInitDone) {
            runDeferredStartupInit();
            last = SDL_GetPerformanceCounter();
        }
        Uint64 f2 = SDL_GetPerformanceCounter();
        if (perf) {   // --perf: average CPU ms per frame (draw submit / present) and geometry batches per frame, logged every 120 frames
            accFrame += (double)(f1 - f0) * 1000.0 / (double)freq; accPresent += (double)(f2 - f1) * 1000.0 / (double)freq;
            if (++accN == 120) { SDL_Log("perf: frame() %.2f ms | present %.2f ms | geometry batches/frame %d", accFrame / accN, accPresent / accN, (gGeomCalls - geom0) / accN); accFrame = accPresent = 0; accN = 0; geom0 = gGeomCalls; }
        }
        if (vncMode) {
            SDL_Delay(25);   // yield CPU to Xvnc so RFB pointer events and screen updates remain responsive
        } else if (!vsync) { float ms = (float)(f2 - f0) * 1000.f / (float)freq; if (ms < 16.f) SDL_Delay((Uint32)(16.f - ms)); }
    }
    TypingArcade::Embed::close();
    TypingArcade::Embed::resetAssets();
    LearnTyping::Embed::close();
    LearnTyping::Embed::resetAssets();
    TestHistoryPage::Embed::close();
    TestHistoryPage::Embed::resetAssets();
    TypingRace::Embed::close();
    InstantSprint::Embed::close();
    TypingTestSession::close();
    NotebookSession::Embed::close();
    NotebookSession::Embed::resetAssets();
    CustomTypingConfig::close();
    CustomTypingConfig::resetAssets();
    OnlineTestHub::close();
    OnlineTestHub::resetAssets();
    ExamTyping::Embed::close();
    ExamTyping::Embed::resetAssets();
    ReviewPage::Embed::close();
    ReviewPage::Embed::resetAssets();
    ExamConfig::Embed::close();
    ExamConfig::Embed::resetAssets();
    ProfilePage::Embed::close();
    ProfilePage::Embed::resetAssets();
    TypingTestSetup::close();
    TypingTestSetup::resetAssets();
    FirebaseClient::shutdown();
    if (gamePanelTex) SDL_DestroyTexture(gamePanelTex);
    if (midPanelTex) SDL_DestroyTexture(midPanelTex);
    if (rightPanelTex) SDL_DestroyTexture(rightPanelTex);
    freePhoneTransAssets();
    tcacheClear();
    for (int i = 0; i < 4; i++) FF[i].closeAll();
    if (gBgTex) SDL_DestroyTexture(gBgTex);
    cardCacheClear();
    modeArtCacheClear();
    keyDeckCacheClear();
    SDL_DestroyRenderer(REN); SDL_DestroyWindow(WIN);
    TTF_Quit(); SDL_Quit();
    return 0;
}
