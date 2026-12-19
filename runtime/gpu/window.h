// Platform window (window_win32.cpp; Android will get its own).
#pragma once
#include <cstdint>
#include <string>

namespace tje::gpu {

struct NativeWindow {
    void* instance = nullptr;   // HINSTANCE
    void* hwnd = nullptr;       // HWND
};

bool window_create(int width, int height, bool fullscreen, const char* title, NativeWindow* out);
void window_set_title(const std::string& t);
void window_client_size(int* w, int* h);
bool window_take_resized();
void window_set_fullscreen(bool on);    // Windows; elsewhere the app always fills the screen

// Keyboard as a gamepad (until real controller input).
enum : uint32_t {
    KEY_UP = 1, KEY_DOWN = 2, KEY_LEFT = 4, KEY_RIGHT = 8, KEY_START = 16, KEY_BACK = 32,
    KEY_A = 1 << 8, KEY_B = 1 << 9, KEY_X = 1 << 10, KEY_Y = 1 << 11, KEY_BLACK = 1 << 12, KEY_WHITE = 1 << 13,
    KEY_LT = 1 << 14, KEY_RT = 1 << 15,
};
uint32_t window_keys();

#ifdef _WIN32
// import_win32.cpp: first-start setup from the player's own disc. Shows a window, or with a
// disc image or folder named in from, copies from there without one. False if it wasn't finished.
bool windows_import_game(const std::string& from);
// Asks for a folder of downloadable content, copies the packs in it to dlc_root, says what it
// found, and offers to restart the game, which it needs to use them.
void windows_add_dlc(const std::string& dlc_root);
void windows_add_disc();                               // from the Language page: the program starts again in setup, for the disc not yet installed
void restart_program();                                // Windows: starts the program again as it was started; this one ends
#endif

#ifdef __ANDROID__
struct HandheldPad { float lx, ly, rx, ry, lt, rt; };      // sticks -1..1 (y down), triggers 0..1
HandheldPad window_pad(int port);       // port 0..3
uint32_t window_port_keys(int port);    // KEY_* bits held on that port's controller
uint32_t window_ports();                // ports with a controller (bit per port)
void window_rumble(int port, uint16_t left, uint16_t right);   // that port's motors, 0..65535 each
bool window_foreground();
void window_wait_foreground();          // returns once the player is back in the app
void android_surface_lost();            // vulkan.cpp
void android_surface_ready(void* window);
void android_show_progress(float fraction);
bool android_screen_size(uint32_t* w, uint32_t* h);
bool android_show_pixels(const uint8_t* rgba, uint32_t w, uint32_t h);
void* android_activity();               // the ANativeActivity
bool android_take_tap(float* x, float* y);      // a finished touch, in screen pixels
void android_finish();                  // closes the app the way Android expects; does not return
void android_restart();                 // android_import.cpp: starts the app again; does not return
uint32_t android_take_pressed();        // KEY_* bits pressed since the last call
bool android_import_game(const std::string& files);     // android_import.cpp: first-launch setup from the player's disc
void android_add_disc(const std::string& user_root);    // from the Language page: the player's other disc is found and copied in
void android_add_dlc(const std::string& dlc_root);      // the player picks a folder of content packs, from the game's menu
#endif

}  // namespace tje::gpu
