// The Android app: a NativeActivity with no Java of its own. android_main pumps
// the system's events; the game runs on a thread of its own with a large stack.
#ifdef __ANDROID__
#include <android/log.h>
#include <android/native_window.h>
#include <android/window.h>
#include <android_native_app_glue.h>
#include <jni.h>
#include <pthread.h>
#include <unistd.h>

#include <android/asset_manager.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <vector>

#include "window.h"

// The game: one of several in the app (multi/all_languages.cpp starts the one that fits), or the only one.
#ifdef TJE_ENTRY
int TJE_ENTRY(int argc, char** argv);
#define TJE_GAME_MAIN TJE_ENTRY
#else
int tje_main(int argc, char** argv);
#define TJE_GAME_MAIN tje_main
#endif

namespace tje {
void hle_log(const char* fmt, ...);
std::string android_files_dir();

namespace {
std::string g_files;
}
std::string android_files_dir() { return g_files; }
}  // namespace tje

namespace tje::gpu {

namespace {

std::mutex g_m;
std::condition_variable g_cv;
ANativeWindow* g_window = nullptr;
bool g_resumed = false;
AAssetManager* g_assets = nullptr;
std::atomic<bool> g_resized{false};
// One per Xbox port. A controller takes the lowest free port the first time it sends
// anything, and keeps it until Android no longer knows the device. Port 0 also gets
// keys from anything that is not a controller.
constexpr int32_t kNoDevice = INT32_MIN;
struct Pad {
    std::atomic<int32_t> device{kNoDevice};
    std::atomic<uint32_t> keys{0}, hat{0};
    std::atomic<float> lx{0}, ly{0}, rx{0}, ry{0}, lt{0}, rt{0};
    void release() { keys = 0; hat = 0; lx = 0; ly = 0; rx = 0; ry = 0; lt = 0; rt = 0; }
};
Pad g_pads[4];

void release_all_keys() {
    for (Pad& p : g_pads) p.keys = 0;
}

Pad& pad_for(const AInputEvent* e) {
    int32_t source = AInputEvent_getSource(e);
    bool controller = (source & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD ||
                      (source & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK;
    if (!controller) return g_pads[0];
    int32_t id = AInputEvent_getDeviceId(e);
    for (Pad& p : g_pads)
        if (p.device == id) return p;
    for (Pad& p : g_pads)
        if (p.device == kNoDevice) {
            p.release();
            p.device = id;
            hle_log("[input] controller (device %d) is player %d", id, (int)(&p - g_pads) + 1);
            return p;
        }
    return g_pads[0];
}
std::atomic<float> g_tap_x{0}, g_tap_y{0};
std::atomic<bool> g_tapped{false};
std::atomic<uint32_t> g_pressed{0};
ANativeActivity* g_activity = nullptr;

uint32_t key_bit(int32_t code) {
    switch (code) {
    case AKEYCODE_DPAD_UP: return KEY_UP;
    case AKEYCODE_DPAD_DOWN: return KEY_DOWN;
    case AKEYCODE_DPAD_LEFT: return KEY_LEFT;
    case AKEYCODE_DPAD_RIGHT: return KEY_RIGHT;
    case AKEYCODE_BUTTON_START: return KEY_START;
    case AKEYCODE_BUTTON_SELECT: case AKEYCODE_BACK: return KEY_BACK;
    case AKEYCODE_BUTTON_THUMBL: return 64;
    case AKEYCODE_BUTTON_THUMBR: return 128;
    case AKEYCODE_BUTTON_A: return KEY_A;
    case AKEYCODE_BUTTON_B: return KEY_B;
    case AKEYCODE_BUTTON_X: return KEY_X;
    case AKEYCODE_BUTTON_Y: return KEY_Y;
    case AKEYCODE_BUTTON_L1: return KEY_WHITE;
    case AKEYCODE_BUTTON_R1: return KEY_BLACK;
    case AKEYCODE_BUTTON_L2: return KEY_LT;
    case AKEYCODE_BUTTON_R2: return KEY_RT;
    default: return 0;
    }
}

int32_t on_input(android_app*, AInputEvent* e) {
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) {
        uint32_t bit = key_bit(AKeyEvent_getKeyCode(e));
        if (!bit) return 0;                 // volume and so on stay with the system
        Pad& pad = pad_for(e);
        if (AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_DOWN) { pad.keys |= bit; g_pressed |= bit; }
        else if (AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_UP) pad.keys &= ~bit;
        return 1;
    }
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_MOTION && (AInputEvent_getSource(e) & AINPUT_SOURCE_JOYSTICK)) {
        auto axis = [&](int32_t a) { return AMotionEvent_getAxisValue(e, a, 0); };
        Pad& pad = pad_for(e);
        pad.lx = axis(AMOTION_EVENT_AXIS_X);
        pad.ly = axis(AMOTION_EVENT_AXIS_Y);
        pad.rx = axis(AMOTION_EVENT_AXIS_Z);
        pad.ry = axis(AMOTION_EVENT_AXIS_RZ);
        pad.lt = std::max(axis(AMOTION_EVENT_AXIS_LTRIGGER), axis(AMOTION_EVENT_AXIS_BRAKE));
        pad.rt = std::max(axis(AMOTION_EVENT_AXIS_RTRIGGER), axis(AMOTION_EVENT_AXIS_GAS));
        float hx = axis(AMOTION_EVENT_AXIS_HAT_X), hy = axis(AMOTION_EVENT_AXIS_HAT_Y);
        pad.hat = (hy < -0.5f ? KEY_UP : 0) | (hy > 0.5f ? KEY_DOWN : 0) | (hx < -0.5f ? KEY_LEFT : 0) | (hx > 0.5f ? KEY_RIGHT : 0);
        return 1;
    }
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_MOTION && (AInputEvent_getSource(e) & AINPUT_SOURCE_TOUCHSCREEN) &&
        (AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK) == AMOTION_EVENT_ACTION_UP) {
        g_tap_x = AMotionEvent_getX(e, 0);
        g_tap_y = AMotionEvent_getY(e, 0);
        g_tapped = true;
        return 1;
    }
    return 0;
}

void set_resumed(bool resumed) {
    std::lock_guard<std::mutex> lk(g_m);
    g_resumed = resumed;
    g_cv.notify_all();
}

void on_command(android_app* app, int32_t cmd) {
    switch (cmd) {
    case APP_CMD_INIT_WINDOW: {
        android_surface_ready(app->window);
        std::lock_guard<std::mutex> lk(g_m);
        g_window = app->window;
        g_resized = true;
        g_cv.notify_all();
        break;
    }
    case APP_CMD_WINDOW_RESIZED: case APP_CMD_CONFIG_CHANGED:
        g_resized = true;
        break;
    case APP_CMD_TERM_WINDOW: {
        {
            std::lock_guard<std::mutex> lk(g_m);
            g_window = nullptr;
        }
        android_surface_lost();         // must finish before this handler returns
        break;
    }
    case APP_CMD_RESUME:
        hle_log("[window] back in the app");
        set_resumed(true);
        break;
    case APP_CMD_PAUSE:
        hle_log("[window] paused");
        release_all_keys();
        set_resumed(false);
        break;
    case APP_CMD_DESTROY:
        hle_log("[window] closed by the system");
        _exit(0);
    case APP_CMD_LOST_FOCUS:
        release_all_keys();
        break;
    }
}

// Hides the status and navigation bars. Must run on the system's UI thread.
void go_immersive(ANativeActivity* activity) {
    JNIEnv* env = activity->env;
    jclass cls = env->GetObjectClass(activity->clazz);
    jobject window = env->CallObjectMethod(activity->clazz, env->GetMethodID(cls, "getWindow", "()Landroid/view/Window;"));
    jclass wcls = env->GetObjectClass(window);
    jobject decor = env->CallObjectMethod(window, env->GetMethodID(wcls, "getDecorView", "()Landroid/view/View;"));
    jclass vcls = env->GetObjectClass(decor);
    // IMMERSIVE_STICKY | FULLSCREEN | HIDE_NAVIGATION | LAYOUT_* | LAYOUT_STABLE
    env->CallVoidMethod(decor, env->GetMethodID(vcls, "setSystemUiVisibility", "(I)V"), 0x1000 | 4 | 2 | 0x400 | 0x200 | 0x100);
    if (env->ExceptionCheck()) env->ExceptionClear();
}

void (*g_glue_focus)(ANativeActivity*, int);

void on_focus(ANativeActivity* activity, int focused) {
    if (focused) go_immersive(activity);
    g_glue_focus(activity, focused);
}

// Everything in TJE_* debugging comes from the environment; files/env.txt sets it here.
void load_env() {
    FILE* f = std::fopen((tje::android_files_dir() + "/env.txt").c_str(), "r");
    if (!f) return;
    char line[1024];
    while (std::fgets(line, sizeof line, f)) {
        line[std::strcspn(line, "\r\n")] = 0;
        if (char* eq = std::strchr(line, '=')) { *eq = 0; setenv(line, eq + 1, 1); }
    }
    std::fclose(f);
}

}  // namespace

bool window_create(int, int, bool, const char*, NativeWindow* out) {
    std::unique_lock<std::mutex> lk(g_m);
    g_cv.wait(lk, [] { return g_window != nullptr; });
    out->instance = nullptr;
    out->hwnd = g_window;
    return true;
}

void window_set_title(const std::string&) {}

void window_client_size(int* w, int* h) {
    std::lock_guard<std::mutex> lk(g_m);
    *w = g_window ? ANativeWindow_getWidth(g_window) : 0;
    *h = g_window ? ANativeWindow_getHeight(g_window) : 0;
}

void window_set_fullscreen(bool) {}
bool window_take_resized() { return g_resized.exchange(false); }
uint32_t window_keys() {                // every controller together (menus, first-launch setup)
    uint32_t keys = 0;
    for (const Pad& p : g_pads) keys |= p.keys.load() | p.hat.load();
    return keys;
}
uint32_t window_port_keys(int port) { return g_pads[port & 3].keys.load() | g_pads[port & 3].hat.load(); }
HandheldPad window_pad(int port) {
    const Pad& p = g_pads[port & 3];
    return {p.lx, p.ly, p.rx, p.ry, p.lt, p.rt};
}

// Frees the port of a controller Android no longer knows (InputDevice.getDevice(id) == null).
// Called from the game's thread, once a second at most.
static void drop_missing_pads() {
    static auto next = std::chrono::steady_clock::now();
    auto now = std::chrono::steady_clock::now();
    if (now < next || !g_activity) return;
    next = now + std::chrono::seconds(1);
    bool any = false;
    for (int i = 1; i < 4; i++) any |= g_pads[i].device != kNoDevice;
    if (!any) return;                                   // the usual case: one controller
    JavaVM* vm = g_activity->vm;
    JNIEnv* env = nullptr;
    if (vm->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK && vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
    jclass cls = env->FindClass("android/view/InputDevice");
    jmethodID get = cls ? env->GetStaticMethodID(cls, "getDevice", "(I)Landroid/view/InputDevice;") : nullptr;
    if (!get) { env->ExceptionClear(); return; }
    for (int i = 0; i < 4; i++) {
        int32_t id = g_pads[i].device;
        if (id == kNoDevice) continue;
        jobject dev = env->CallStaticObjectMethod(cls, get, id);
        if (env->ExceptionCheck()) { env->ExceptionClear(); continue; }
        if (dev) { env->DeleteLocalRef(dev); continue; }
        hle_log("[input] controller (device %d) of player %d has gone", id, i + 1);
        g_pads[i].release();
        g_pads[i].device = kNoDevice;
    }
    env->DeleteLocalRef(cls);
}

// Android has one strength per vibrator, so the stronger motor decides. A controller's own
// vibrator is used when it has one; player one otherwise gets the device's.
void window_rumble(int port, uint16_t left, uint16_t right) {
    if (!g_activity) return;
    const int strength = std::max(left, right) >> 8;       // 0..255
    JavaVM* vm = g_activity->vm;
    JNIEnv* env = nullptr;
    if (vm->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK && vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
    if (env->PushLocalFrame(24) != 0) return;
    jclass vc = env->FindClass("android/os/Vibrator");
    jmethodID has = env->GetMethodID(vc, "hasVibrator", "()Z");
    jobject vib = nullptr;
    const int32_t id = g_pads[port & 3].device;
    if (id != kNoDevice) {
        jclass dc = env->FindClass("android/view/InputDevice");
        jobject dev = env->CallStaticObjectMethod(dc, env->GetStaticMethodID(dc, "getDevice", "(I)Landroid/view/InputDevice;"), id);
        jobject v = dev ? env->CallObjectMethod(dev, env->GetMethodID(dc, "getVibrator", "()Landroid/os/Vibrator;")) : nullptr;
        if (v && !env->ExceptionCheck() && env->CallBooleanMethod(v, has)) vib = v;
    }
    if (!vib && port == 0 && !env->ExceptionCheck()) {
        jclass ac = env->GetObjectClass(g_activity->clazz);
        jobject v = env->CallObjectMethod(g_activity->clazz, env->GetMethodID(ac, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;"),
                                          env->NewStringUTF("vibrator"));
        if (v && !env->ExceptionCheck() && env->CallBooleanMethod(v, has)) vib = v;
    }
    static bool told[4];
    if (!told[port & 3]) {
        told[port & 3] = true;
        hle_log("[input] player %d: %s", port + 1, vib ? "has a vibrator" : "no vibrator");
    }
    if (vib && !env->ExceptionCheck()) {
        if (!strength) {
            env->CallVoidMethod(vib, env->GetMethodID(vc, "cancel", "()V"));
        } else {
            // Runs until the game changes it, or for ten seconds at most.
            jclass ec = env->FindClass("android/os/VibrationEffect");
            jobject effect = env->CallStaticObjectMethod(ec, env->GetStaticMethodID(ec, "createOneShot", "(JI)Landroid/os/VibrationEffect;"),
                                                         (jlong)10000, (jint)strength);
            if (effect && !env->ExceptionCheck())
                env->CallVoidMethod(vib, env->GetMethodID(vc, "vibrate", "(Landroid/os/VibrationEffect;)V"), effect);
        }
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->PopLocalFrame(nullptr);
}

uint32_t window_ports() {
    drop_missing_pads();
    uint32_t mask = 1;
    for (int i = 1; i < 4; i++)
        if (g_pads[i].device != kNoDevice) mask |= 1u << i;
    return mask;
}

bool window_foreground() {
    std::lock_guard<std::mutex> lk(g_m);
    return g_resumed && g_window;
}

void* android_activity() { return g_activity; }

// Asks Android to close the activity; the process ends when it says the activity is gone.
void android_finish() {
    ANativeActivity_finish(g_activity);
    for (int i = 0; i < 50; i++) usleep(100000);
    _exit(0);
}
uint32_t android_take_pressed() { return g_pressed.exchange(0); }

bool android_take_tap(float* x, float* y) {
    if (!g_tapped.exchange(false)) return false;
    *x = g_tap_x;
    *y = g_tap_y;
    return true;
}

void window_wait_foreground() {
    std::unique_lock<std::mutex> lk(g_m);
    g_cv.wait(lk, [] { return g_resumed && g_window; });
}

// An APK built with tools/android/build_apk.py carries the game's files. They are unpacked once into
// the app's own folder, where the kernel layer reads them like any other files.
bool android_unpack_game_files() {
    AAsset* list = AAssetManager_open(g_assets, "game_files.txt", AASSET_MODE_BUFFER);
    if (!list) return true;                     // a development build: the files were copied over by hand
    const std::string text((const char*)AAsset_getBuffer(list), (size_t)AAsset_getLength(list));
    AAsset_close(list);
    const std::string root = android_files_dir(), marker = root + "/unpacked.txt";
    {
        std::ifstream in(marker, std::ios::binary);
        std::string have((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (have == text) return true;
    }
    struct Item { uint64_t size; std::string path; };
    std::vector<Item> items;
    uint64_t total = 0, done = 0;
    for (size_t at = 0; at < text.size();) {
        size_t tab = text.find('\t', at), end = text.find('\n', at);
        if (tab == std::string::npos || end == std::string::npos) break;
        items.push_back({std::strtoull(text.c_str() + at, nullptr, 10), text.substr(tab + 1, end - tab - 1)});
        total += items.back().size;
        at = end + 1;
    }
    hle_log("[unpack] %zu files, %llu MB", items.size(), (unsigned long long)(total >> 20));
    std::vector<char> buf(1 << 20);
    auto shown = std::chrono::steady_clock::now();
    auto show = [&](bool force) {
        auto now = std::chrono::steady_clock::now();
        if (!force && now - shown < std::chrono::milliseconds(200)) return;
        shown = now;
        android_show_progress(total ? (float)((double)done / total) : 1.0f);
    };
    show(true);
    namespace fs = std::filesystem;
    for (const Item& item : items) {
        const std::string target = root + "/" + item.path, part = target + ".part";
        std::error_code ec;
        fs::create_directories(fs::path(target).parent_path(), ec);
        if (fs::exists(target, ec) && fs::file_size(target, ec) == item.size) {   // from an earlier, interrupted run
            done += item.size;
            show(false);
            continue;
        }
        AAsset* a = AAssetManager_open(g_assets, ("game/" + item.path).c_str(), AASSET_MODE_STREAMING);
        FILE* out = a ? std::fopen(part.c_str(), "wb") : nullptr;
        if (!out) {
            hle_log("[unpack] cannot write %s", item.path.c_str());
            if (a) AAsset_close(a);
            return false;
        }
        int n;
        bool ok = true;
        while (ok && (n = AAsset_read(a, buf.data(), buf.size())) > 0) {
            ok = std::fwrite(buf.data(), 1, (size_t)n, out) == (size_t)n;
            done += (uint64_t)n;
            show(false);
        }
        std::fclose(out);
        AAsset_close(a);
        if (!ok || n < 0) {
            hle_log("[unpack] failed on %s (is the device full?)", item.path.c_str());
            fs::remove(part, ec);
            return false;
        }
        fs::rename(part, target, ec);
    }
    show(true);
    if (FILE* f = std::fopen(marker.c_str(), "wb")) {
        std::fwrite(text.data(), 1, text.size(), f);
        std::fclose(f);
    }
    hle_log("[unpack] done");
    return true;
}

void android_start(android_app* app) {
    g_files = app->activity->externalDataPath ? app->activity->externalDataPath : app->activity->internalDataPath;
    g_assets = app->activity->assetManager;
    g_activity = app->activity;
    load_env();
    app->onAppCmd = on_command;
    app->onInputEvent = on_input;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256u << 20);
    pthread_t game;
    pthread_create(&game, &attr, [](void*) -> void* {
        char name[] = "tje3";
        char* argv[] = {name, nullptr};
        _exit(TJE_GAME_MAIN(1, argv));
    }, nullptr);
    pthread_attr_destroy(&attr);
    for (;;) {
        int events;
        android_poll_source* source;
        if (ALooper_pollOnce(-1, nullptr, &events, (void**)&source) >= 0 && source) source->process(app, source);
        if (app->destroyRequested) _exit(0);
    }
}

// After the standard start of the activity: the screen stays on and the system bars are hidden.
void android_activity_created(ANativeActivity* activity) {
    g_glue_focus = activity->callbacks->onWindowFocusChanged;
    activity->callbacks->onWindowFocusChanged = on_focus;
    ANativeActivity_setWindowFlags(activity, AWINDOW_FLAG_KEEP_SCREEN_ON, 0);
    go_immersive(activity);
}

}  // namespace tje::gpu

#ifndef TJE_ENTRY
void android_main(android_app* app) { tje::gpu::android_start(app); }

// The entry the manifest names.
extern "C" JNIEXPORT void tje_activity_create(ANativeActivity* activity, void* saved, size_t size) {
    ANativeActivity_onCreate(activity, saved, size);
    tje::gpu::android_activity_created(activity);
}
#endif
#endif
