// tje3: boots the recompiled ToeJam & Earl III.
//
// Windows: with no game files beside the program, the first start asks for the
// player's own disc image or folder and copies the files in (gpu/import_win32.cpp).
//
//   tje3 [--data <dir containing default.xbe>] [--user <save dir>] [--dlc <dir>] [--log <file>]
//        [--import <disc image or folder>]   (first start: set up from there without asking)
//        [--headless] [--scale <n>] [--vsync] [--window <w>x<h>]
//
// The log goes to <user dir>/tje3.log unless --log names another file.
//
// Loads default.xbe into guest memory (headers at 0x10000, every section at its
// virtual address), installs the kernel HLE into the kernel thunk table,
// registers lifted and HLE functions, and runs the entry point.
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "gpu/gpu.h"
#include "gpu/texture.h"
#include "gpu/window.h"
#include "settings.h"
#include "kobj.h"

#ifdef _WIN32
#include <windows.h>
#include <timeapi.h>
#endif

namespace tje {
int kernel_install(uint32_t thunk_table);
void kernel_tick();
void kernel_set_paths(const std::string& data, const std::string& user);
// Signs saved games copied from an Xbox for this program. Returns how many saves it
// converted; *failed is how many it could not write.
int kernel_adopt_xbox_saves(int* failed);
void register_hle_libs();
void install_gameplay_options();
void kernel_set_dlc(const std::string& dir);
std::string android_files_dir();
void trace_init();
void start_watchdog();
void start_preemption_timer();
void start_profiler();
void report_threads(const char* why, bool backtraces);
void crash_capture_init(const std::string& dump_path);
extern std::atomic<uint32_t> g_swaps;
}

using namespace tje;

// The US disc's one program is default.xbe. The European disc has a program per language (its
// default.xbe only asks which); its files differ a little from the US disc's, so an installed
// copy keeps them in a folder of their own beside the US ones.
#if TJE_LANG == 0
static const char kDataDir[] = "data", kProgram[] = "default.xbe";
#else
static const char kDataDir[] = "data_eu";
static const char* const kProgram = TJE_LANG == 1 ? "TJEIII_RELEASEBRITISH.xbe" : TJE_LANG == 2 ? "TJEIII_RELEASEFRENCH.xbe" :
                               TJE_LANG == 3 ? "TJEIII_RELEASEGERMAN.xbe" : TJE_LANG == 4 ? "TJEIII_RELEASEITALIAN.xbe" :
                                               "TJEIII_RELEASESPANISH.xbe";
#endif

static std::vector<uint8_t> read_file(const std::string& path) {
    std::vector<uint8_t> d;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return d;
    std::fseek(f, 0, SEEK_END);
    d.resize((size_t)std::ftell(f));
    std::fseek(f, 0, SEEK_SET);
    if (!d.empty() && std::fread(d.data(), 1, d.size(), f) != d.size()) d.clear();
    std::fclose(f);
    return d;
}

// Started by double-clicking, the working directory is the exe's own folder
// (build/game); the default paths are relative to the project folder, so move
// there: the first folder at or above the exe that holds the game files.
static bool enter_project_dir(const std::string& data) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (fs::exists(data + "/default.xbe", ec)) return true;
#ifdef _WIN32
    wchar_t exe[MAX_PATH];
    if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return false;
    for (fs::path dir = fs::path(exe).parent_path(); !dir.empty(); dir = dir.parent_path()) {
        if (fs::exists(dir / data / "default.xbe", ec)) { fs::current_path(dir, ec); return true; }
        if (dir == dir.parent_path()) break;
    }
#endif
    return false;
}

// The game's own folder: its files (data), saves (userdata), options and the optional
// DLC folder. On Windows it is the folder holding the exe.
static std::string exe_dir() {
    namespace fs = std::filesystem;
#ifdef _WIN32
    static const std::string dir = [] {
        wchar_t exe[MAX_PATH];
        if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return std::string(".");
        const fs::path here = fs::path(exe).parent_path();
        // Versions before 2.0 built the game into a "game" folder beside their launcher. Unpacked
        // over one of those, this version carries on with that folder's files and saves.
        std::error_code ec;
        if (!fs::exists(here / "data" / "default.xbe", ec) && fs::exists(here / "game" / "data" / "default.xbe", ec))
            return (here / "game").generic_string();
        return here.generic_string();
    }();
    return dir;
#endif
#ifdef __ANDROID__
    return android_files_dir();                  // the app's own folder in shared storage
#endif
    std::error_code ec;
    return fs::current_path(ec).generic_string();
}

#ifdef TJE_ENTRY
int TJE_ENTRY(int argc, char** argv) {      // one of several programs in the same file (multi/all_languages.cpp)
#elif defined(__ANDROID__)
int tje_main(int argc, char** argv) {
#else
int main(int argc, char** argv) {
#endif
    std::string data = "original/xiso_extracted", user = "userdata", log_path, dlc, import_from;
    bool headless = false, windowed = false, user_given = false, data_given = false, installed = true;
    // An installed copy keeps everything beside the exe: data/ (the player's disc
    // files) and userdata/. A development build uses the project folder instead.
    {
        std::error_code ec;
#ifdef __ANDROID__
        if (true) {                              // always: the game may still be packed inside the app
#else
        if (std::filesystem::exists(exe_dir() + "/" + kDataDir + "/" + kProgram, ec)) {
#endif
            data = exe_dir() + "/" + kDataDir;
            user = exe_dir() + "/userdata";
        } else {
#ifdef TJE_SHARED_BUILD
            installed = false;                       // a download: the first start asks for the player's copy
#else
            installed = enter_project_dir(data);     // a development build finds the project's files
#endif
        }
    }
    gpu::Options gopt;
    std::string dump_textures;                   // --dump-textures <folder>: for texture pack makers
    std::string program = kProgram;              // --xbe <name>: another program file in the data folder
    for (int i = 1; i < argc; i++) {
        bool more = i + 1 < argc;
        if (!std::strcmp(argv[i], "--headless")) headless = true;
        else if (!std::strcmp(argv[i], "--vsync")) gopt.vsync = true;
        else if (!more) break;
        else if (!std::strcmp(argv[i], "--data")) { data = argv[++i]; data_given = true; }
        else if (!std::strcmp(argv[i], "--user")) { user = argv[++i]; user_given = true; }
        else if (!std::strcmp(argv[i], "--log")) log_path = argv[++i];
        else if (!std::strcmp(argv[i], "--dlc")) dlc = argv[++i];
        else if (!std::strcmp(argv[i], "--import")) import_from = argv[++i];
        else if (!std::strcmp(argv[i], "--xbe")) program = argv[++i];
        else if (!std::strcmp(argv[i], "--dump-textures")) { std::error_code ec; dump_textures = std::filesystem::absolute(argv[++i], ec).generic_string(); }
        else if (!std::strcmp(argv[i], "--scale")) { gopt.scale = std::atoi(argv[++i]); gopt.scale_forced = true; }
        else if (!std::strcmp(argv[i], "--window")) { windowed = true; std::sscanf(argv[++i], "%dx%d", &gopt.window_width, &gopt.window_height); }
    }
#ifdef _WIN32
    if (!installed && !data_given) {             // a fresh download: everything goes beside the exe
        data = exe_dir() + "/" + kDataDir;
        if (!user_given) user = exe_dir() + "/userdata";
    }
#endif
    // Without --log the log goes to <user dir>/tje3.log, so a crash leaves a record.
    if (log_path.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(user, ec);
        log_path = user + "/tje3.log";
    }
    g_log = std::fopen(log_path.c_str(), "w");
    if (!g_log) g_log = stderr;
#ifdef _WIN32
    crash_capture_init(user + "/tje3.dmp");
#endif
    if (std::getenv("TJE_TEST_CRASH")) {     // exercise the crash capture
        std::thread([] { volatile int* p = nullptr; *p = 1; }).join();
    }
    std::signal(SIGABRT, [](int) {
        hle_log("[crash] abort");
        std::fflush(g_log);
    });

#ifdef __ANDROID__
    gopt.vsync = true;                           // show each frame on a screen refresh
    gpu::init(gopt);                             // first, so unpacking can show its progress
    if (!gpu::android_unpack_game_files()) return 1;
    if (!gpu::android_import_game(exe_dir())) return 1;     // a shared build: the player's own disc supplies the files
    {   // Setup may have copied the other disc than this program is for: start again, in a program that fits.
        std::error_code ec;
        if (!std::filesystem::exists(data + "/" + program, ec)) gpu::android_restart();
    }
#endif
#ifdef _WIN32
    if (!installed && !data_given && (!headless || !import_from.empty()) && !gpu::windows_import_game(import_from)) return 0;
#endif
    std::vector<uint8_t> xbe = read_file(data + "/" + program);
    hle_log("[main] program: %s", program.c_str());
    if (xbe.size() < 0x1000 || std::memcmp(xbe.data(), "XBEH", 4) != 0) {
        std::fprintf(stderr, "cannot read %s/default.xbe\n", data.c_str());
        hle_log("cannot read %s/default.xbe", data.c_str());
#ifdef _WIN32
        if (!headless) {
            std::string msg = "Cannot read " + data + "/default.xbe\n(working folder: " +
                              std::filesystem::current_path().string() + ")";
            MessageBoxA(nullptr, msg.c_str(), "tje3", MB_ICONERROR);
        }
#endif
        return 1;
    }
    auto u32 = [&](uint32_t o) { uint32_t v; std::memcpy(&v, &xbe[o], 4); return v; };
    uint32_t base = u32(0x104), header_size = u32(0x108);
    uint32_t entry = u32(0x128) ^ 0xA8FC57ABu;            // retail XOR keys
    uint32_t thunks = u32(0x158) ^ 0x5B6D40B6u;

#ifdef _WIN32
    // 1 ms sleeps: the game sleeps in short slices and paces itself on vblank.
    // Windows 11 ignores timeBeginPeriod for throttled (e.g. window-less or
    // occluded) processes unless they opt out.
    PROCESS_POWER_THROTTLING_STATE throttle{};
    throttle.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    throttle.ControlMask = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    throttle.StateMask = 0;
    using SetProcessInformationFn = BOOL(WINAPI*)(HANDLE, PROCESS_INFORMATION_CLASS, LPVOID, DWORD);
    if (auto set_info = (SetProcessInformationFn)GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetProcessInformation"))
        set_info(GetCurrentProcess(), ProcessPowerThrottling, &throttle, sizeof throttle);
    timeBeginPeriod(1);
#endif
    trace_init();
    mem_init();
    std::memcpy(g_mem + base, xbe.data(), header_size);
    uint32_t nsec = u32(0x11c), sec_hdr = u32(0x120) - base;
    for (uint32_t i = 0; i < nsec; i++) {
        uint32_t h = sec_hdr + i * 0x38;
        uint32_t va = u32(h + 4), vsize = u32(h + 8), raw = u32(h + 12), rsize = u32(h + 16);
        std::memset(g_mem + va, 0, vsize);
        std::memcpy(g_mem + va, &xbe[raw], rsize < vsize ? rsize : vsize);
    }
    kernel_set_paths(data, user);
    {
        int failed = 0;
        const int converted = kernel_adopt_xbox_saves(&failed);
#ifdef _WIN32
        // Told before the game's window opens. Not in tests, which must put nothing on screen.
        if ((converted || failed) && !headless && !GetEnvironmentVariableA("TJE_WINDOW_HIDDEN", nullptr, 0)) {
            std::string msg = "Found saved games from an Xbox.\n\n";
            if (converted)
                msg += std::to_string(converted) + (converted == 1 ? " Xbox save was" : " Xbox saves were") +
                       " converted. You'll find " + (converted == 1 ? "it" : "them") + " under Load Game.\n"
                       "The untouched originals are kept in the userdata\\xbox_saves folder.\n";
            if (failed)
                msg += std::string(converted ? "\n" : "") + std::to_string(failed) + (failed == 1 ? " Xbox save" : " Xbox saves") +
                       " could not be converted, because the files could not be written. Check that the userdata folder is not read-only.\n";
            MessageBoxA(nullptr, msg.c_str(), "ToeJam & Earl III", failed ? MB_ICONWARNING : MB_ICONINFORMATION);
        }
#endif
    }
    kernel_set_dlc(dlc.empty() ? exe_dir() + "/DLC" : dlc);
    // Options are kept with the saved games; the Settings menu in the game changes them.
    // Versions before 2.0 kept them in tje3.ini beside the exe: that file moves over once.
    if (!user_given) {
        std::error_code ec;
        const std::string old_ini = exe_dir() + "/tje3.ini", now = user + "/settings.ini";
        if (!std::filesystem::exists(now, ec) && std::filesystem::exists(old_ini, ec)) {
            std::filesystem::rename(old_ini, now, ec);
            if (ec) std::filesystem::copy_file(old_ini, now, ec);
        }
    }
    settings_load(user);
    gopt.fullscreen = !windowed && setting_bool("fullscreen");

    for (unsigned i = 0; i < kLiftedCount; i++) register_fn(kLifted[i].addr, kLifted[i].fn);
    menu_install();
    register_hle_libs();
    install_gameplay_options();
    int missing = kernel_install(thunks);
    {   // The ending message calls its figure "% of the keys", but the game works it out from keys, levels
        // finished and albums together, so it reads 100 with keys still unfound. Same figure, honest words.
        // Only the words that change are written here: 24 characters of the sentence, 35 in, become
        // these 21, and the rest of the game's own sentence moves up to meet them.
        static const char now[] = "have completed %d% of";
        char* at = (char*)g_mem + 0x1ca118;
        uint32_t h = 0x811c9dc5;                       // fingerprint of the sentence it replaces
        for (int i = 0; i < 103; i++) h = (h ^ (uint8_t)at[i]) * 0x01000193u;
        if (h == 0x1bc238f9u && !at[103]) {
            std::memmove(at + 35 + 21, at + 35 + 24, 103 - 35 - 24 + 1);
            std::memcpy(at + 35, now, 21);
        }
        else hle_log("[boot] ending message not where expected; left as it is");
    }
    hle_log("[boot] %u lifted functions, entry %08x, kernel thunks %08x (%d imports without HLE)",
            kLiftedCount, entry, thunks, missing);

    std::atomic<bool> running{true};
    std::thread ticker([&] {
        while (running) { kernel_tick(); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
    });
    ticker.detach();

#ifndef __ANDROID__
    if (!headless && !dump_textures.empty()) gpu::texture_dump_to(dump_textures);
    if (!headless) gpu::init(gopt);
#endif
    // TJE_PEEK=<seconds>:<hex addr>:<hex len>[,...]: hex dump of guest memory at those times;
    // w<seconds>:<addr>:<len> instead watches the range for writes (first write per page).
    if (const char* pk = std::getenv("TJE_PEEK")) {
        std::string spec = pk;
        std::thread([spec] {
            auto t0 = std::chrono::steady_clock::now();
            size_t p = 0;
            while (p < spec.size()) {
                size_t q = spec.find(',', p);
                if (q == std::string::npos) q = spec.size();
                double secs = 0;
                unsigned addr = 0, len = 0;
                char kind = 0;
                std::string item = spec.substr(p, q - p);
                if (!item.empty() && (item[0] == 'w' || item[0] == 'd')) { kind = item[0]; item = item.substr(1); }
                std::sscanf(item.c_str(), "%lf:%x:%x", &secs, &addr, &len);
                std::this_thread::sleep_until(t0 + std::chrono::milliseconds((long long)(secs * 1000)));
                if (kind == 'd') {                   // d<seconds>:<addr>:0: report every write to that dword
                    mem_watch_dword(addr);
                    hle_log("[peek] watching dword %08x", addr);
                    p = q + 1;
                    continue;
                }
                if (kind == 'w') {                   // w<seconds>:<addr>:<len>: report the first write per page
                    mem_watch_writes(addr, len);
                    hle_log("[peek] watching %08x+%x", addr, len);
                    p = q + 1;
                    continue;
                }
                for (unsigned o = 0; o < len; o += 16) {
                    char line[128];
                    int n = std::snprintf(line, sizeof line, "%08x:", addr + o);
                    for (unsigned k = 0; k < 16 && o + k < len; k += 4) n += std::snprintf(line + n, sizeof line - n, " %08x", R32(addr + o + k));
                    hle_log("[peek] %s", line);
                }
                p = q + 1;
            }
        }).detach();
    }
    // Stall detector: once frames have started, a 5 s gap without a Swap logs
    // every thread (state and guest backtrace), then again every 30 s.
    std::thread([] {
        uint32_t last = 0;
        int quiet = 0, next_report = 5;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            uint32_t now = g_swaps.load();
            if (now != last || now == 0) { last = now; quiet = 0; next_report = 5; continue; }
            if (++quiet == next_report) {
                hle_log("[stall] no frame for %d s (after frame %u)", quiet, now);
                report_threads("stall", true);
                std::fflush(g_log);
                next_report += 30;
            }
        }
    }).detach();
    start_watchdog();
    start_preemption_timer();
    start_profiler();
    run_boot_thread(entry);
    wait_for_all_threads();
    hle_log("[boot] all threads finished");
    running = false;
    return 0;
}
