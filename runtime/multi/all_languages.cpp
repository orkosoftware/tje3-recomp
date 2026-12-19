// One program file holding the game translated from each of its programs: the US disc's, and the
// European disc's five (one per language). Each is the whole runtime compiled in a namespace of its
// own (tools/recomp/build_all.py). This file is the start of the program: it looks at which discs'
// files are installed beside it and which language the player chose, and runs that one. With
// nothing installed yet, the setup window asks for the player's disc first.
// Choosing another language in the game's menu writes the choice and starts the program again.
#ifdef _WIN32
#include <windows.h>
#endif
#ifdef __ANDROID__
#include <android_native_app_glue.h>
#include <jni.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

int tje_entry_us(int argc, char** argv);
int tje_entry_british(int argc, char** argv);
int tje_entry_french(int argc, char** argv);
int tje_entry_german(int argc, char** argv);
int tje_entry_italian(int argc, char** argv);
int tje_entry_spanish(int argc, char** argv);

namespace tje_us::gpu {
bool windows_import_game(const std::string& from);
}

#ifdef __ANDROID__
// On Android each program's own start: it runs the game on a thread and pumps the system's events.
#define TJE_ANDROID_PROGRAM(name) namespace tje_##name::gpu { void android_start(android_app*); void android_activity_created(ANativeActivity*); }
TJE_ANDROID_PROGRAM(us) TJE_ANDROID_PROGRAM(british) TJE_ANDROID_PROGRAM(french)
TJE_ANDROID_PROGRAM(german) TJE_ANDROID_PROGRAM(italian) TJE_ANDROID_PROGRAM(spanish)
#endif

namespace {

namespace fs = std::filesystem;

struct Program { const char* name; const char* folder; const char* file; int (*entry)(int, char**); };
const Program kPrograms[] = {
    {"us", "data", "default.xbe", tje_entry_us},
    {"british", "data_eu", "TJEIII_RELEASEBRITISH.xbe", tje_entry_british},
    {"french", "data_eu", "TJEIII_RELEASEFRENCH.xbe", tje_entry_french},
    {"german", "data_eu", "TJEIII_RELEASEGERMAN.xbe", tje_entry_german},
    {"italian", "data_eu", "TJEIII_RELEASEITALIAN.xbe", tje_entry_italian},
    {"spanish", "data_eu", "TJEIII_RELEASESPANISH.xbe", tje_entry_spanish},
};

fs::path home() {
#ifdef _WIN32
    wchar_t exe[MAX_PATH * 2];
    if (GetModuleFileNameW(nullptr, exe, MAX_PATH * 2)) {
        const fs::path here = fs::path(exe).parent_path();
        // Versions before 2.0 kept everything in a "game" folder beside their launcher.
        std::error_code ec;
        if (!fs::exists(here / "data" / "default.xbe", ec) && !fs::exists(here / "data_eu", ec) &&
            fs::exists(here / "game" / "data" / "default.xbe", ec))
            return here / "game";
        return here;
    }
#endif
    std::error_code ec;
    return fs::current_path(ec);
}

std::vector<const Program*> installed(const fs::path& at) {
    std::vector<const Program*> out;
    std::error_code ec;
    for (const Program& p : kPrograms) {
#ifdef __ANDROID__
        // Setup there copies a disc's default.xbe last: without it the copy did not finish.
        if (!fs::exists(at / p.folder / "default.xbe", ec)) continue;
#endif
        if (fs::exists(at / p.folder / p.file, ec)) out.push_back(&p);
    }
    return out;
}

// The player's choice: one word in userdata/language.txt, written by the game's Language menu.
std::string chosen(const fs::path& at) {
    char word[32] = "";
    if (FILE* f = std::fopen((at / "userdata" / "language.txt").string().c_str(), "r")) {
        if (std::fscanf(f, "%31s", word) != 1) word[0] = 0;
        std::fclose(f);
    }
    return word;
}

}  // namespace

#ifdef __ANDROID__
// With nothing installed yet the US program starts; its setup copies the player's disc and,
// if that is the European one, starts the app again.
void android_main(android_app* app) {
    static void (*const starts[])(android_app*) = {tje_us::gpu::android_start, tje_british::gpu::android_start, tje_french::gpu::android_start,
                                                   tje_german::gpu::android_start, tje_italian::gpu::android_start, tje_spanish::gpu::android_start};
    const fs::path at = app->activity->externalDataPath ? app->activity->externalDataPath : app->activity->internalDataPath;
    const std::vector<const Program*> have = installed(at);
    const std::string want = chosen(at);
    const Program* run = have.empty() ? &kPrograms[0] : have[0];
    std::string names;
    for (const Program* p : have) {
        if (want == p->name) run = p;
        names += (names.empty() ? "" : ",") + std::string(p->name);
    }
    setenv("TJE_LANGUAGES", names.c_str(), 1);
    setenv("TJE_LANGUAGE", run->name, 1);
    starts[run - kPrograms](app);
}

// The entry the manifest names.
extern "C" JNIEXPORT void tje_activity_create(ANativeActivity* activity, void* saved, size_t size) {
    ANativeActivity_onCreate(activity, saved, size);
    tje_us::gpu::android_activity_created(activity);
}
#else
int main(int argc, char** argv) {
    std::string import_from, want;
    for (int i = 1; i + 1 < argc; i++) {
        if (!std::strcmp(argv[i], "--import")) import_from = argv[i + 1];
        if (!std::strcmp(argv[i], "--language")) want = argv[i + 1];
    }
    const fs::path at = home();
    std::vector<const Program*> have = installed(at);
#ifdef _WIN32
    // Nothing to play yet: the player's disc is asked for. TJE_ADD_DISC: the Language page asked for the other disc.
    bool unseen = std::getenv("TJE_WINDOW_HIDDEN") != nullptr;          // a test run: no setup window
    for (int i = 1; i < argc; i++) unseen = unseen || !std::strcmp(argv[i], "--headless");
    const bool adding = !have.empty() && std::getenv("TJE_ADD_DISC") && !unseen;
    if (have.empty() || !import_from.empty() || adding) {
        const bool ok = tje_us::gpu::windows_import_game(import_from);
        _putenv_s("TJE_ADD_DISC", "");
        if (!ok && !adding) return 0;                       // setup closed while adding a disc: the game starts as it was
        have = installed(at);
    }
#endif
    if (have.empty()) return 1;
    if (want.empty()) want = chosen(at);
    const Program* run = have[0];
    std::string names;
    for (const Program* p : have) {
        if (want == p->name) run = p;
        names += (names.empty() ? "" : ",") + std::string(p->name);
    }
    // For the game's Language menu: what can be chosen, and what is running.
#ifdef _WIN32
    _putenv_s("TJE_LANGUAGES", names.c_str());
    _putenv_s("TJE_LANGUAGE", run->name);
#else
    setenv("TJE_LANGUAGES", names.c_str(), 1);
    setenv("TJE_LANGUAGE", run->name, 1);
#endif
    return run->entry(argc, argv);
}
#endif
