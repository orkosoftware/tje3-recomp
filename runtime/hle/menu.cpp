// Additions to the game's own menus, built with the game's menu code so they
// look and sound like the rest:
//   - "Exit Game" at the bottom of the main menu (the Xbox had a power button);
//   - "Add DLC Content" in place of Options' "Download Content", which needed Xbox Live: a page
//     that shows how many content packs are installed and, on Windows, lets the player add more
//     from a folder;
//   - "Settings" at the bottom of Options: every option there is, in five
//     pages (Video, Camera Controls, Volume and Shadows, Gameplay, Cheats). A page shows five
//     rows and scrolls when it has more. They apply while the game runs. A opens a page or changes the selected option (an option with
//     a long name lists its choices on a page of its own), B goes back.
//   - in the pause menu, one "Settings" entry in place of its three option entries:
//     it lists the game's three option pages and then those (the cheats on one page).
// The highlight also wraps around: up from the first entry goes to the last, and
// down from the last to the first.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../gpu/gpu.h"
#include "../gpu/window.h"
#include "../guest.h"
#include "../settings.h"
#include "../language.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace tje {

extern FILE* g_log;
void input_stop_rumble();          // input.cpp
void input_script_at_menu();

int kernel_dlc_installed();
const std::string& kernel_dlc_root();
const std::string& kernel_user_root();

namespace {

const uint32_t kOptionsLabel = 0x1d04b8;        // "Options", the main menu's last entry
const uint32_t kDownloadLabel = 0x1d04c0;       // "Download Content", the Options page's first entry
const uint32_t kPlayerOptionsLabel = 0x1d04e8;  // "Player Options", its last
const uint32_t kMainMenuPage = 1, kOptionsPage = 5;
const uint32_t kMenuItem = 0x40, kMenuPage = 0x80;      // menu: selected item, page shown
const uint32_t kOptionsCursor = 0x98;                   // menu: selected row of the Options page
const uint32_t kMenuTop = 0x8c;                         // menu: how far down its first row is; each row is 64 below the last
const uint32_t kItemLabel = 0x54, kItemTextX = 0xd4;    // item: its text, and where the text starts
const uint32_t kFontGlobal = 0x23c658;
const uint32_t kSelectReturn = 0x57aac;         // where the menu's "A pressed" code calls its sound
const char kExitText[] = "Exit Game";
const char kSettingsText[] = "Settings";
const char kAddDlcText[] = "Add DLC Content";

struct Choice { int value; const char* name; };
struct Row {
    const char* key;
    const char* title;
    const Choice* choices;
    int count;
    bool list = false;      // a long name: the row shows the name alone, and A opens a page listing the choices
};

const Choice kDisplay[] = {{0, "Original 4:3"}, {1, "Widescreen"}, {2, "Stretch"}, {3, "Sharp Pixels"}};
const Choice kResolution[] = {{0, "Match Screen"}, {1, "Original"}, {2, "2x"}, {3, "3x"}, {4, "4x"}};
const Choice kOnOff[] = {{1, "On"}, {0, "Off"}};
const Choice kCamera[] = {{1, "Modern"}, {0, "Original"}};
const Choice kVolume[] = {{100, "100%"}, {75, "75%"}, {50, "50%"}, {25, "25%"}, {0, "Off"}};
const Choice kShadow[] = {{0, "Original"}, {20, "Light"}, {35, "Medium"}, {50, "Strong"}};
const Choice kBucks[] = {{99, "99"}, {999, "999"}};
const Choice kBoogeymen[] = {{0, "Come Back"}, {1, "Stay Gone"}};

const Row kVideoRows[] = {
    {"display_mode", "Display Mode", kDisplay, 4, true},
    {"resolution", "Render Resolution", kResolution, 5, true},
    {"smoothing", "Smoothing", kOnOff, 2},
#ifndef __ANDROID__
    {"vsync", "V-Sync", kOnOff, 2},
    {"fullscreen", "Fullscreen", kOnOff, 2},
#endif
};
const Row kCameraRows[] = {
    {"invert_camera_x", "Camera Turn", kCamera, 2},
    {"invert_look_y", "Look Up/Down", kCamera, 2},
};
const Row kLookRows[] = {
    {"master_volume", "Volume", kVolume, 5, true},
    {"shadow_enhance", "Shadow Overlap", kShadow, 4, true},
};
// A main menu page shows six rows at a time and scrolls when it has more.
const Choice kLoading[] = {{1, "Full"}, {0, "Original"}};
const Row kGameplayRows[] = {
    {"bucks_limit", "Max Bucks", kBucks, 2},
    {"boogeymen_stay_converted", "Boogeymen", kBoogeymen, 2},
    {"ghost_cows_stay_converted", "Ghost Cows", kBoogeymen, 2},
    {"loading_screens_full", "Loading Screens", kLoading, 2},
};
const Row kCheatRows[] = {
    {"cheat_infinite_health", "Infinite Health", kOnOff, 2},
    {"cheat_infinite_lives", "Infinite Lives", kOnOff, 2},
    {"cheat_infinite_money", "Infinite Money", kOnOff, 2},
    {"cheat_infinite_presents", "Infinite Presents", kOnOff, 2},
    {"cheat_infinite_notes", "Infinite Notes", kOnOff, 2},
    {"cheat_identify_presents", "Identify Presents", kOnOff, 2},
    {"cheat_no_randomizing", "No Randomizing", kOnOff, 2},
    {"cheat_no_risky_presents", "No Risky Presents", kOnOff, 2},
};

// The settings are a list of pages; each page is a list of options.
struct Group { const char* title; const Row* rows; int count; };
#define TJE_GROUP(title, rows) {title, rows, (int)(sizeof rows / sizeof rows[0])}
const Group kGroups[] = {
    TJE_GROUP("Video", kVideoRows),
    TJE_GROUP("Camera Controls", kCameraRows),
    TJE_GROUP("Volume and Shadows", kLookRows),
    TJE_GROUP("Gameplay", kGameplayRows),
    TJE_GROUP("Cheats", kCheatRows),
};
const int kGroupCount = (int)(sizeof kGroups / sizeof kGroups[0]);
const int kMainGroupCount = 5;                  // the main menu lists them all
const int kLanguagePage = 101;      // as a page number: the list of languages, after those in the main menu
const int kPauseGroups[] = {0, 1, 2, 3, 4};     // and so does the pause menu
const int kPauseGroupCount = 5;
const int kMaxRows = 12;             // the most options on a page
const int kShownRows = 6;           // how many of them the main menu shows at once
// The game's own pages have four rows and a fifth still fits below them. A sixth fits when the rows
// start higher and sit a little closer together, so six-row pages are laid out that way.
const int kSixRowsUp = 47, kSixRowsApart = 60;
const int kDlcPage = 100;           // as a page number: the "Add DLC Content" page
#if defined(_WIN32) || defined(__ANDROID__)
const int kDlcRows = 1;             // "Choose DLC Folder"
#else
const int kDlcRows = 0;             // there is no folder chooser: the entry only shows the count
#endif
const int kDlcPacks = 5;

// The Options entry that opens that page: it says how many packs are installed once any is.
const char* dlc_entry_text() {
    static char text[64];
    const int n = kernel_dlc_installed();
    if (n <= 0) std::snprintf(text, sizeof text, "%s", tr(kAddDlcText));
    else std::snprintf(text, sizeof text, tr("%d/%d DLC Installed"), n, kDlcPacks);
    return text;
}
bool is_dlc_entry(const char* label) { return !std::strcmp(label, dlc_entry_text()); }

// The languages the player's discs give (the US disc one, the European disc five), when the program
// holds more than one: all_languages.cpp says which are installed and which is running. Choosing
// another starts the program again in it, so the list is offered in the main menu only.
struct Languages {
    std::vector<std::string> ids;
    int current = 0;
    bool can_add = false;           // one of the two discs is not installed: the page ends with a row that adds it
    Languages() {
#if defined(_WIN32) || defined(__ANDROID__)
        const char* all = std::getenv("TJE_LANGUAGES");
        const char* now = std::getenv("TJE_LANGUAGE");
        for (const char* p = all; p && *p;) {
            const char* comma = std::strchr(p, ',');
            ids.emplace_back(p, comma ? (size_t)(comma - p) : std::strlen(p));
            if (now && ids.back() == now) current = (int)ids.size() - 1;
            p = comma ? comma + 1 : nullptr;
        }
#endif
        can_add = !ids.empty() && ids.size() < 6;
        if (ids.size() < 2 && !can_add) ids.clear();
    }
};
const Languages& languages() {
    static const Languages l;
    return l;
}
int main_rows() { return kMainGroupCount + (languages().ids.empty() ? 0 : 1); }

void choose_language(int row) {
    const Languages& l = languages();
    if (row < 0 || row >= (int)l.ids.size() || row == l.current) return;
    if (FILE* f = std::fopen((kernel_user_root() + "/language.txt").c_str(), "w")) {
        std::fprintf(f, "%s\n", l.ids[row].c_str());
        std::fclose(f);
    }
    hle_log("[menu] language: %s chosen; starting again", l.ids[row].c_str());
    input_stop_rumble();
    std::fflush(g_log);
#ifdef _WIN32
    gpu::restart_program();
#elif defined(__ANDROID__)
    gpu::android_restart();
#endif
}

enum class Page { None, Opening, Shown };
Page g_page = Page::None;
uint32_t g_menu = 0;                // the menu showing (or about to show) a settings page
uint32_t g_items[kShownRows] = {};  // its items, by place on the screen
int g_scroll = 0;                   // the page's row shown in the first place
int g_group = -1;                   // which page: -1 the list of pages, else an index into kGroups
int g_pick = -1;                    // on that page, the option whose choices are listed; -1: the options themselves
uint32_t g_start_row = 0;           // the row highlighted when the page appears

// A page's name in the list of pages. Cheats says how many are on, as a reminder.
int cheats_on() {
    int on = 0;
    for (const Row& r : kCheatRows) on += setting_bool(r.key) ? 1 : 0;
    return on;
}
const char* group_title(int g) {
    static char text[64];
    if (kGroups[g].rows != kCheatRows) return tr(kGroups[g].title);
    const int on = cheats_on();
    if (!on) return tr(kGroups[g].title);
    std::snprintf(text, sizeof text, tr("%s (%d On)"), tr(kGroups[g].title), on);
    return text;
}

int page_rows() { return g_group == kDlcPage ? kDlcRows : g_group == kLanguagePage ? (int)languages().ids.size() + languages().can_add : g_group < 0 ? main_rows() : g_pick >= 0 ? kGroups[g_group].rows[g_pick].count : kGroups[g_group].count; }

int shown_rows() { return std::min(page_rows(), kShownRows); }
// Scrolls the page so that a row is on the screen, with a row after it in view when there is one;
// returns the row's place.
uint32_t place_of(uint32_t row) {
    const int rows = page_rows();
    g_scroll = std::clamp((int)row - (kShownRows - 2), 0, std::max(rows - kShownRows, 0));
    return row - (uint32_t)g_scroll;
}

int choice_index(const Row& r) {
    const int v = setting_int(r.key);
    for (int i = 0; i < r.count; i++)
        if (r.choices[i].value == v) return i;
    return -1;                      // a value from an edited options file that is not one of the choices
}

// A row's text in guest memory: a page's name, or an option and its value ("Display: Widescreen").
uint32_t row_label(int row) {
    static const uint32_t buf = guest_alloc(kMaxRows * 128);
    char* p = gptr(buf + row * 128);
    if (g_group == kDlcPage) {
        std::snprintf(p, 127, "%s", tr(kernel_dlc_installed() >= kDlcPacks ? "All DLC Installed" : "Choose DLC Folder"));
    }
    else if (g_group == kLanguagePage && row >= (int)languages().ids.size())      // the US disc alone gives one language
        std::snprintf(p, 127, "%s", tr(languages().ids.size() == 1 ? "Add European Disc" : "Add USA Disc"));
    else if (g_group == kLanguagePage) std::snprintf(p, 127, "%s", language_name(languages().ids[row].c_str()));
    else if (g_group < 0) std::snprintf(p, 127, "%s", row < kMainGroupCount ? group_title(row) : tr("Language"));
    else if (g_pick >= 0) std::snprintf(p, 127, "%s", tr(kGroups[g_group].rows[g_pick].choices[row].name));
    else {
        const Row& r = kGroups[g_group].rows[row];
        const int i = choice_index(r);
        char custom[48];
        std::snprintf(custom, sizeof custom, tr("Custom (%d)"), setting_int(r.key));
        if (r.list) std::snprintf(p, 127, "%s", tr(r.title));
        else std::snprintf(p, 127, "%s: %s", tr(r.title), i >= 0 ? tr(r.choices[i].name) : custom);
    }
    return buf + row * 128;
}

uint32_t fixed_label(const char* text) {
    uint32_t p = guest_alloc((uint32_t)std::strlen(text) + 1);
    std::strcpy(gptr(p), text);
    return p;
}

// Calls a lifted function the way the game would: return address, then stack arguments.
void call(Cpu* c, uint32_t fn, std::initializer_list<uint32_t> stack_args = {}) {
    c->esp -= 4 * ((uint32_t)stack_args.size() + 1);
    W32(c->esp, 0);
    uint32_t at = c->esp + 4;
    for (uint32_t a : stack_args) { W32(at, a); at += 4; }
    lookup(fn)(c);
}

// The game centres an item's text when it creates the item; do the same after changing it.
void set_item_text(Cpu* c, uint32_t item, uint32_t label) {
    std::strncpy(gptr(item + kItemLabel), gptr(label), 0x7f);
    uint32_t font = R32(kFontGlobal);
    if (!font) return;
    font += 0x14;
    const Cpu saved = *c;
    c->ecx = font;
    call(c, 0x4daf0, {0x3fc00000});             // menu text is 1.5 times the font's size
    c->ecx = font;
    c->edx = label;
    call(c, 0x4d9d0);                           // width of the text
    const int32_t width = (int32_t)c->eax;
    c->ecx = font;
    call(c, 0x4daf0, {0x3f800000});
    *c = saved;
    W16(item + kItemTextX, (uint16_t)(int16_t)((400 - width) / 2));
}

void apply(const Row& r, int value) {
    setting_set(r.key, value);
#ifdef _WIN32
    if (!std::strcmp(r.key, "fullscreen")) gpu::window_set_fullscreen(value != 0);
#endif
}

void quit() {
    hle_log("[menu] exit game");
    input_stop_rumble();
    std::fflush(g_log);
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(), 0);
#elif defined(__ANDROID__)
    gpu::android_finish();          // a process that just stops is restarted by Android
#else
    std::_Exit(0);
#endif
}

// ---- wrap-around ----
// The menu keeps its items in a list: next at +0, previous at +4, with an empty
// node at each end. Items with bit 1 of +0x38 set can't be selected.
const uint32_t kMenuUpdate = 0x579d0;           // the menu's every-frame function (menu in ecx)
const uint32_t kMenuBusy = 0x70, kMenuBusy2 = 0x74, kMenuRepeat = 0x7c, kMenuPlayer = 0x90;
const uint32_t kMenuSticks = 0x50;              // per player (12 bytes apart): the up/down input, value at +0x14
const uint32_t kMainCursor = 0x94;              // menu: selected row of the main menu
const uint32_t kRepeatDelay = 0x3df5c28f;       // 0.12 s, set whenever up or down is acted on
const uint32_t kStickThreshold = 0x1b2308;
GuestFn g_menu_update = nullptr;

uint32_t next_item(uint32_t item) {
    const uint32_t n = R32(item);
    return n && R32(n) ? n : 0;
}
uint32_t prev_item(uint32_t item) {
    const uint32_t p = R32(item + 4);
    return p && R32(p + 4) ? p : 0;
}
bool selectable(uint32_t item) { return !(R8(item + 0x38) & 2); }
float guest_float(uint32_t addr) { float v; uint32_t u = R32(addr); std::memcpy(&v, &u, 4); return v; }

void menu_update(Cpu* c) {
    const uint32_t menu = c->ecx, item = R32(menu + kMenuItem), repeat = R32(menu + kMenuRepeat);
    g_menu_update(c);
    const bool ours = g_page == Page::Shown && menu == g_menu;
    const uint32_t now = R32(menu + kMenuItem);
    // A settings page with more rows than fit: when the highlight reaches the last place (or the
    // first) and there are rows beyond it, the rows move instead and the highlight steps back, so
    // the next row is always in view.
    if (ours && item && now && now != item && page_rows() > kShownRows) {
        const int last = kShownRows - 1;
        const bool down = now == g_items[last] && item == g_items[last - 1] && g_scroll + kShownRows < page_rows();
        const bool up = now == g_items[0] && item == g_items[1] && g_scroll > 0;
        if (down || up) {
            g_scroll += down ? 1 : -1;
            for (int v = 0; v < kShownRows; v++) set_item_text(c, g_items[v], row_label(g_scroll + v));
            W32(menu + kOptionsCursor, (uint32_t)(down ? last - 1 : 1));
            const Cpu saved = *c;
            c->eax = 0; c->ecx = now;
            call(c, 0x57240, {menu});
            c->eax = 1; c->ecx = item;
            call(c, 0x57240, {menu});
            *c = saved;
            if (log_enabled("menu")) hle_log("[menu] settings: scrolled %s, first row shown is %d", down ? "down" : "up", g_scroll);
        }
        return;
    }
    // Up or down was acted on this frame, and the highlight had nowhere to go.
    if (!item || R32(menu + kMenuItem) != item || repeat == kRepeatDelay || R32(menu + kMenuRepeat) != kRepeatDelay) return;
    if (R32(menu + kMenuBusy) || R32(menu + kMenuBusy2) || (R8(menu + 0x38) & 2)) return;
    float push = 0;
    for (uint32_t player = 0; player < 2 && push == 0; player++) {
        const uint32_t who = R32(menu + kMenuPlayer);
        if (who != player && who != 0xffffffff) continue;
        const uint32_t input = R32(menu + kMenuSticks + 12 * player);
        if (!input) continue;
        const float v = guest_float(input + 0x14);
        if (std::fabs(v) > guest_float(kStickThreshold)) push = v;
    }
    if (push == 0) return;
    const bool down = push > 0;
    if (down ? next_item(item) : prev_item(item)) {         // only from the very end of the list
        for (uint32_t i = down ? next_item(item) : prev_item(item); i; i = down ? next_item(i) : prev_item(i))
            if (selectable(i)) return;
    }
    uint32_t first = item, target = 0;
    for (int guard = 0; prev_item(first) && guard < 64; guard++) first = prev_item(first);
    int rows = 0, target_row = 0;
    for (uint32_t i = first; i && rows < 64; i = next_item(i)) {
        if (!selectable(i)) continue;
        if (down ? !target : true) { target = i; target_row = rows; }      // down: the first; up: the last
        rows++;
    }
    if (!target || target == item) return;
    const uint32_t page = R32(menu + kMenuPage);
    if (page == kMainMenuPage) W32(menu + kMainCursor, (uint32_t)target_row);
    if (page == kOptionsPage) W32(menu + kOptionsCursor, (uint32_t)target_row);
    if (log_enabled("menu")) hle_log("[menu] wrapped %s to row %d (page %u)", down ? "down" : "up", target_row, page);
    if (ours && page_rows() > kShownRows) {     // and a scrolling page shows its other end
        g_scroll = down ? 0 : page_rows() - kShownRows;
        for (int v = 0; v < kShownRows; v++) set_item_text(c, g_items[v], row_label(g_scroll + v));
    }
    const Cpu saved = *c;
    c->ecx = 0x43; c->edx = 0x148;
    call(c, 0xd57d0);                           // the menu's "moved" sound
    c->eax = 0; c->ecx = item;
    call(c, 0x57240, {menu});                   // un-highlight
    c->eax = 1; c->ecx = target;
    call(c, 0x57240, {menu});                   // highlight and select
    *c = saved;
}

// ---- the pause menu ----
// Its "Options" panel has seven fixed rows, three of them option pages, and no room for
// more. Here it shows five: the three become one "Settings" row, which opens a list of
// the game's three pages and ours. The panel draws rows 0-6 from fixed texts, so the
// texts are changed (the last two rows get empty ones) and the panel's row number is
// kept in step: what it calls row 4 is its row 6, "Quit".
// The new pages are the game's own option-list panels (the kind its Display Options
// page is), built and filled here; the game draws them, scrolls them, closes them on B
// and frees them.
const uint32_t kPauseUpdate = 0x70a90;
const uint32_t kPauseTexts[] = {0x1d5d98, 0x1d5db8, 0x1d5dc8, 0x1d5dd8, 0x1d5de0};
// The game's own words for those five, kept from before they are changed: its three option pages, "Quit"
// and "Leave Game", in whichever language this program is.
char g_pause_was[5][64];
uint32_t g_pause_room[5];                       // how many characters each of the game's texts has room for
const uint32_t kPauseChild = 0x40, kPauseA = 0x48, kPauseStick = 0x4c, kPauseRow = 0x60;
const uint32_t kPanelFlags = 0x38, kPanelVtbl = 0x44;
const uint32_t kListSelected = 0x40, kListChild = 0x60, kListRepeat = 0x6c, kListPlayer = 0x78, kListA = 0x7c;
const uint32_t kListKind = 0x80;                // ours: -1 the list of pages, else an index into kGroups
const uint32_t kRowIndex = 0x50, kRowValue = 0xe0;
const uint32_t kPanelUpdate = 0xfe900000;       // addresses of our own, for the panels' "update" and "draw" entries
const uint32_t kPanelDraw = 0xfe900010;
const uint32_t kGamePages[] = {0x73f10, 0x60220, 0x73af0};      // the game's Display, Player and Sound Options
const int kGamePageCount = 3;
GuestFn g_pause_update = nullptr;
bool g_pause_ready = false;

// Writes one of the pause panel's row texts. A text longer than the game left room for loses its
// last words (French's "leave game" is longer than the "player options" it takes the place of).
void put_pause_text(int i, const char* text) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%s", text);
    while (std::strlen(buf) > g_pause_room[i]) {
        char* space = std::strrchr(buf, ' ');
        if (space) *space = 0;
        else buf[g_pause_room[i]] = 0;
    }
    std::strcpy(gptr(kPauseTexts[i]), buf);
}

uint32_t gcall(Cpu* c, uint32_t fn, uint32_t ecx, uint32_t edx, std::initializer_list<uint32_t> stack_args = {}) {
    const Cpu saved = *c;
    c->ecx = ecx;
    c->edx = edx;
    call(c, fn, stack_args);
    const uint32_t result = c->eax;
    *c = saved;
    return result;
}

void set_row_value(uint32_t row, const Row& r) {
    const int i = choice_index(r);
    char* p = gptr(row + kRowValue);
    if (i >= 0) std::snprintf(p, 0x40, "%s", tr(r.choices[i].name));
    else std::snprintf(p, 0x40, tr("Custom (%d)"), setting_int(r.key));
}

uint32_t make_panel(Cpu* c, uint32_t parent, uint32_t player, int kind) {
    static const uint32_t settings_title = fixed_label(tr(kSettingsText));
    static uint32_t titles[kGroupCount] = {};
    static const uint32_t scratch = guest_alloc(128);
    static uint32_t vtbl = 0;
    if (!vtbl) {
        // Display Options' entries, with our update and the base class's "a page I opened has closed".
        const uint32_t fns[7] = {0x73e70, kPanelDraw, 0x6e350, kPanelUpdate, 0x55c20, 0x6e3d0, 0x6e410};
        vtbl = guest_alloc(sizeof fns);
        for (int i = 0; i < 7; i++) W32(vtbl + 4 * i, fns[i]);
    }
    const bool list = kind < 0;
    if (!list && !titles[kind]) titles[kind] = fixed_label(tr(kGroups[kind].title));
    const uint32_t panel = gcall(c, 0x4cd50, 0x90, 0);
    if (!panel) return 0;
    std::memset(gptr(panel), 0, 0x90);
    // player, panel type, title, row width and height, top, row spacing, footer text, left/right arrows.
    // A row is a box for its value with its name under the box. A page of options uses the game's
    // own measurements; the list of pages has no values, so its rows have no box and sit close together.
    gcall(c, 0x6e780, panel, parent, {player, 0x17, list ? settings_title : titles[kind], 0xf0, list ? 2u : 0x36u,
                                      list ? 0x50u : 0x5eu, list ? 0x30u : 0x6au, list ? 0xfu : 0x10u, list ? 0u : 1u});
    W32(panel + kPanelVtbl, vtbl);
    W32(panel + kListA, gcall(c, 0x43940, 0x1d6310, player));       // "UI Button A"
    W32(panel + kListKind, (uint32_t)kind);
    const int rows = list ? kGamePageCount + kPauseGroupCount : kGroups[kind].count;
    uint32_t row = 0;
    for (int i = 0; i < rows; i++) {
        const char* text = !list ? tr(kGroups[kind].rows[i].title) : i < kGamePageCount ? g_pause_was[i] : group_title(kPauseGroups[i - kGamePageCount]);
        std::snprintf(gptr(scratch), 127, "%s", text);
        row = gcall(c, 0x6f070, panel, row, {(uint32_t)i, list ? 0u : 2u, scratch, (uint32_t)i});
        if (!row) break;
        if (!list) set_row_value(row, kGroups[kind].rows[i]);
        gcall(c, 0x6e420, panel, row, {i == 0 ? 1u : 0u});
    }
    return panel;
}

// A panel's draw function (panel in ecx). The base class draws its own title and footer under a
// page it has opened; here the opened page is drawn alone.
void panel_draw(Cpu* c) {
    const uint32_t panel = c->ecx, child = R32(panel + kListChild);
    if (!child) gcall(c, 0x6e960, panel, c->edx);
    else if (!(R8(panel + kPanelFlags) & 1)) gcall(c, R32(R32(child + kPanelVtbl) + 4), child, 0);
    c->esp += 4;
}

// A panel's every-frame function (panel in ecx): the base class moves the highlight and
// handles B; A, and left or right on a page of options, are handled here.
void panel_update(Cpu* c) {
    const uint32_t panel = c->ecx;
    gcall(c, 0x6ed10, panel, c->edx);
    c->esp += 4;
    if ((R8(panel + kPanelFlags) & 2) || R32(panel + kListChild)) return;
    const uint32_t selected = R32(panel + kListSelected), a_input = R32(panel + kListA);
    if (!selected) return;
    const int kind = (int)R32(panel + kListKind), index = (int)R32(selected + kRowIndex);
    const uint32_t player = (uint32_t)(int32_t)(int8_t)R8(panel + kListPlayer);
    const bool a = a_input && guest_float(a_input + 0x14) != 0;
    if (kind < 0) {
        if (!a || index < 0 || index >= kGamePageCount + kPauseGroupCount) return;
        gcall(c, 0x441a0, player, 4);
        const uint32_t child = index < kGamePageCount ? gcall(c, kGamePages[index], 0, panel, {player})
                                                      : make_panel(c, panel, player, kPauseGroups[index - kGamePageCount]);
        if (log_enabled("menu")) hle_log("[menu] pause settings: opened row %d (%08x)", index, child);
        if (!child) return;
        W32(panel + kListChild, child);
        W32(panel + kPanelFlags, R32(panel + kPanelFlags) | 0x80);
        gcall(c, 0xd57d0, 0x43, 0x13d);
        return;
    }
    if (kind >= kGroupCount || index < 0 || index >= kGroups[kind].count) return;
    int step = a ? 1 : 0;
    if (!step && guest_float(panel + kListRepeat) <= 0) {
        const uint32_t sideways = gcall(c, 0x43940, 0x1d623c, player);     // "UI Left/Right"
        const float v = sideways ? guest_float(sideways + 0x14) : 0;
        if (std::fabs(v) > guest_float(kStickThreshold)) {
            step = v > 0 ? 1 : -1;
            W32(panel + kListRepeat, kRepeatDelay);
        }
    }
    if (!step) return;
    const Row& r = kGroups[kind].rows[index];
    const int now = choice_index(r);
    apply(r, r.choices[((now < 0 ? 0 : now + step) + r.count) % r.count].value);
    set_row_value(selected, r);
    if (log_enabled("menu")) hle_log("[menu] pause settings: %s: %s", r.title, gptr(selected + kRowValue));
    if (a) gcall(c, 0x441a0, player, 4);
    gcall(c, 0xd57d0, 0x43, 0x148);
}

// The pause panel's every-frame function (panel in ecx).
void pause_update(Cpu* c) {
    const uint32_t panel = c->ecx;
    if (!g_pause_ready || R32(panel + kPauseChild) || (R8(panel + kPanelFlags) & 2)) { g_pause_update(c); return; }
    // The last row is "Leave Game" for a second player who can drop out, as in the original.
    bool leave = false;
    if (R32(0x23d874) != 1) {
        const uint32_t level = gcall(c, 0x23450, 0, 0);
        leave = level && gcall(c, 0x27940, R32(level + 0xc), 0x2000000) != 0;
    }
    put_pause_text(1, g_pause_was[leave ? 4 : 3]);
    int row = (int8_t)R8(panel + kPauseRow);
    if (row < 0 || row > 4) { row = row < 0 ? 0 : 4; W8(panel + kPauseRow, (uint8_t)row); }
    if (log_enabled("menu")) {
        static int logged = -1;
        if (row != logged) hle_log("[menu] pause: row %d", row);
        logged = row;
    }
    const uint32_t a_input = R32(panel + kPauseA), stick = R32(panel + kPauseStick);
    if (a_input && guest_float(a_input + 0x14) != 0) {
        if (row == 2) {                         // "Settings"
            const uint32_t player = gcall(c, R32(R32(panel + kPanelVtbl) + 0x18), panel, 0);
            gcall(c, 0x441a0, player, 4);
            const uint32_t child = make_panel(c, panel, player, -1);
            if (log_enabled("menu")) hle_log("[menu] pause: opened settings (%08x)", child);
            if (child) {
                W32(panel + kPauseChild, child);
                W32(panel + kPanelFlags, R32(panel + kPanelFlags) | 0x80);
                gcall(c, 0xd57d0, 0x43, 0x13d);
            }
            c->esp += 4;
            return;
        }
        if (row == 4) W8(panel + kPauseRow, 6);     // the panel's own number for "Quit"
        g_pause_update(c);
        if (row == 4) W8(panel + kPauseRow, 4);
        return;
    }
    // Moving off either end: start from the row that makes the panel's own step land right.
    const float push = stick ? guest_float(stick + 0x14) : 0;
    const bool moving = std::fabs(push) > guest_float(kStickThreshold);
    const int from = moving && push > 0 && row == 4 ? 6 : moving && push < 0 && row == 0 ? 5 : row;
    if (from != row) W8(panel + kPauseRow, (uint8_t)from);
    g_pause_update(c);
    if (from != row && (int8_t)R8(panel + kPauseRow) == from) W8(panel + kPauseRow, (uint8_t)row);
}

}  // namespace

void menu_install() {
    // "Download Content" started a second program on the disc that fetched content from Xbox Live, a
    // service that closed in 2010; starting it here just ended the game. The menu finds what to do by
    // comparing the chosen entry's text, so spoiling its copy of this text makes the entry do nothing.
    const uint32_t kDownloadCompare = 0x1d0448;
    if (*gptr(kDownloadCompare) && !std::strcmp(gptr(kDownloadCompare), gptr(kDownloadLabel))) *gptr(kDownloadCompare) = 1;
    g_menu_update = lookup(kMenuUpdate);
    if (g_menu_update) register_fn(kMenuUpdate, menu_update);
    g_pause_update = lookup(kPauseUpdate);
    g_pause_ready = g_pause_update != nullptr;
    // The five texts sit one after another. Anything else there means this is not the program these
    // addresses were worked out for.
    for (int i = 0; i < 5; i++) {
        const char* was = gptr(kPauseTexts[i]);
        const size_t n = strnlen(was, 64);
        const uint32_t room = i < 4 ? kPauseTexts[i + 1] - kPauseTexts[i] : (uint32_t)((n + 4) & ~3u);
        g_pause_ready &= n > 0 && n < 64 && n < room && room <= 64;
        std::snprintf(g_pause_was[i], sizeof g_pause_was[i], "%s", n < 64 ? was : "");
        g_pause_room[i] = room ? room - 1 : 0;
    }
#if TJE_LANG == 0
    g_pause_ready = g_pause_ready && !std::strcmp(g_pause_was[0], "Display Options") && !std::strcmp(g_pause_was[4], "Leave Game");
#endif
    if (g_pause_ready) {
        put_pause_text(0, tr(kSettingsText));
        put_pause_text(1, g_pause_was[3]);
        for (int i = 2; i < 5; i++) *gptr(kPauseTexts[i]) = 0;
        register_fn(kPauseUpdate, pause_update);
        register_fn(kPanelUpdate, panel_update);
        register_fn(kPanelDraw, panel_draw);
    }
    hle_log("[menu] pause menu settings: %s", g_pause_ready ? "installed" : "not installed (unexpected menu texts)");
}

// Adds one menu item: previous item, row and text on the stack (popped by the
// callee), the menu in ebx; returns the item. Rows are 64 pixels apart, and a
// fifth row still fits on the screen.
void wrap_00057330(Cpu* c) {
    static const GuestFn add_item = lookup(0x57330);
    static const uint32_t exit_label = fixed_label(tr(kExitText)), settings_label = fixed_label(tr(kSettingsText));
    static const uint32_t add_dlc_label = guest_alloc(64);
    const uint32_t row = R32(c->esp + 8), label = R32(c->esp + 12), menu = c->ebx;
    auto add = [&](uint32_t r, uint32_t text) {
        c->esp -= 16;
        W32(c->esp, 0);                 // return address, unused by a direct call
        W32(c->esp + 4, c->eax);        // the item before it
        W32(c->esp + 8, r);
        W32(c->esp + 12, text);
        add_item(c);
    };
    if (row == 0 && label != kDownloadLabel) g_page = Page::None;       // some other page is being built
    const bool settings = g_page == Page::Opening && menu == g_menu && row < 4 &&
                          (row != 0 || label == kDownloadLabel);
    if (settings) {                     // the Options page's four rows become the first four of ours
        const int rows = shown_rows();
        const uint32_t top = R32(menu + kMenuTop);
        // What to add to the top for a row to land where a six-row page has it.
        auto lift = [rows](int r) { return rows < 6 ? 0u : (uint32_t)(r * (kSixRowsApart - 64) - kSixRowsUp); };
        if (row == 0) {
            if (log_enabled("menu")) hle_log("[menu] settings page: %d rows shown, top %d", rows, (int)top);
            std::memset(g_items, 0, sizeof g_items);
            W32(menu + kOptionsCursor, place_of(g_start_row));
        }
        if ((int)row < rows) {
            W32(c->esp + 12, row_label(g_scroll + (int)row));
            W32(menu + kMenuTop, top + lift((int)row));
            add_item(c);
            W32(menu + kMenuTop, top);
            g_items[row] = c->eax;
        } else {                        // our page is shorter: this row is left out
            c->eax = R32(c->esp + 4);   // "the item just added" stays the one before
            c->esp += 16;
        }
        if (row == 3) {
            for (int r = 4; r < rows; r++) {
                W32(menu + kMenuTop, top + lift(r));
                add((uint32_t)r, row_label(g_scroll + r));
                W32(menu + kMenuTop, top);
                g_items[r] = c->eax;
            }
            g_page = Page::Shown;
        }
        return;
    }
    if (row == 0 && label == kDownloadLabel) {      // "Download Content" needed Xbox Live
        std::strcpy(gptr(add_dlc_label), dlc_entry_text());
        W32(c->esp + 12, add_dlc_label);
    }
    add_item(c);
    if (row == 3 && label == kOptionsLabel) add(4, exit_label);
    if (row == 3 && label == kPlayerOptionsLabel) add(4, settings_label);
}

// Opens a menu page (menu in eax, page on the stack). Any main menu entry the
// original doesn't recognise opens the Options page, "Exit Game" included.
// Leaving a settings page (B asks for the main menu) goes back one step: from a
// page of options to the list of pages, and from that list to Options.
void wrap_00057440(Cpu* c) {
    static const GuestFn open_page = lookup(0x57440);
    const uint32_t menu = c->eax, page = R32(c->esp + 4);
    if (page == kOptionsPage && R32(menu + kMenuPage) == kMainMenuPage) {
        const uint32_t item = R32(menu + kMenuItem);
        if (item && !std::strcmp(gptr(item + kItemLabel), tr(kExitText))) quit();
    }
    if (g_page == Page::Shown && menu == g_menu) {
        W32(c->esp + 4, kOptionsPage);
        if (g_group == kDlcPage) {      // back to Options, on "Add DLC Content"
            g_group = -1;
            g_page = Page::None;
            W32(menu + kOptionsCursor, 0);
        } else if (g_group == kLanguagePage) {      // from the languages back to the list of pages
            g_start_row = kMainGroupCount;
            g_group = -1;
            g_page = Page::Opening;
            W32(menu + kOptionsCursor, place_of(g_start_row));
        } else if (g_pick >= 0) {       // from a list of choices back to its option
            g_start_row = (uint32_t)g_pick;
            g_pick = -1;
            g_page = Page::Opening;
            W32(menu + kOptionsCursor, place_of(g_start_row));
        } else if (g_group >= 0) {      // from a page of options back to the list of pages
            g_start_row = (uint32_t)g_group;
            g_group = -1;
            g_page = Page::Opening;
            W32(menu + kOptionsCursor, place_of(g_start_row));
        } else {
            g_page = Page::None;
            W32(menu + kOptionsCursor, 4);  // back on "Settings"
        }
    }
    if (log_enabled("menu")) hle_log("[menu] page %u (settings page %d)", R32(c->esp + 4), g_page == Page::Opening ? g_group : -2);
    if (R32(c->esp + 4) == 1) input_script_at_menu();
    open_page(c);
}

// The menu's "A pressed" sound (player in ecx): the one place every selection passes.
void wrap_000441a0(Cpu* c) {
    static const GuestFn select_sound = lookup(0x441a0);
    const bool from_menu = R32(c->esp) == kSelectReturn;
    const uint32_t menu = c->esi;
    select_sound(c);
    if (!from_menu || R32(menu + kMenuPage) != kOptionsPage) return;
    const uint32_t item = R32(menu + kMenuItem);
    if (!item) return;
    auto open = [&](int group, int pick, uint32_t start_row) {     // the page is built once the current one has slid away
        g_group = group;
        g_pick = pick;
        g_start_row = start_row;
        g_page = Page::Opening;
        g_menu = menu;
        const Cpu saved = *c;
        c->eax = menu;
        call(c, 0x57440, {kOptionsPage});
        *c = saved;
    };
    if (g_page == Page::Shown && menu == g_menu) {
        for (int v = 0; v < shown_rows(); v++) {
            if (g_items[v] != item) continue;
            const int r = g_scroll + v;
            if (g_group == kDlcPage) {
#if defined(_WIN32) || defined(__ANDROID__)
                if (r == 0 && kernel_dlc_installed() < kDlcPacks) {
#ifdef _WIN32
                    gpu::windows_add_dlc(kernel_dlc_root());
#else
                    gpu::android_add_dlc(kernel_dlc_root());
#endif
                    set_item_text(c, g_items[0], row_label(0));
                    if (log_enabled("menu")) hle_log("[menu] DLC: %s", dlc_entry_text());
                }
#endif
                return;
            }
            if (g_group == kLanguagePage && r >= (int)languages().ids.size()) {
                hle_log("[menu] language: adding the other disc");
                input_stop_rumble();
                std::fflush(g_log);
#ifdef _WIN32
                gpu::windows_add_disc();
#elif defined(__ANDROID__)
                gpu::android_add_disc(kernel_user_root());
#endif
                return;
            }
            if (g_group == kLanguagePage) {
                choose_language(r);
                return;
            }
            if (g_group < 0 && r >= kMainGroupCount) {      // the highlight starts on the language in use
                if (log_enabled("menu")) hle_log("[menu] settings: opening the languages");
                open(kLanguagePage, -1, (uint32_t)languages().current);
                return;
            }
            if (g_group < 0) {
                if (log_enabled("menu")) hle_log("[menu] settings: opening %s", kGroups[r].title);
                open(r, -1, 0);
                return;
            }
            if (g_pick >= 0) {          // a choice from the list: take it and go back to the option
                const Row& row = kGroups[g_group].rows[g_pick];
                apply(row, row.choices[r].value);
                if (log_enabled("menu")) hle_log("[menu] settings: %s: %s", row.title, row.choices[r].name);
                open(g_group, -1, (uint32_t)g_pick);
                return;
            }
            const Row& row = kGroups[g_group].rows[r];
            if (row.list) {             // the highlight starts on the choice in use
                if (log_enabled("menu")) hle_log("[menu] settings: listing %s", row.title);
                open(g_group, r, (uint32_t)std::max(choice_index(row), 0));
                return;
            }
            apply(row, row.choices[(choice_index(row) + 1) % row.count].value);
            set_item_text(c, item, row_label(r));
            if (log_enabled("menu")) hle_log("[menu] settings: %s", gptr(row_label(r)));
            return;
        }
        return;
    }
    if (g_page == Page::None && is_dlc_entry(gptr(item + kItemLabel))) {
        if (log_enabled("menu")) hle_log("[menu] opening the DLC page (%s)", gptr(item + kItemLabel));
        if (kDlcRows) open(kDlcPage, -1, 0);
        return;
    }
    if (g_page == Page::None && !std::strcmp(gptr(item + kItemLabel), tr(kSettingsText))) {
        if (log_enabled("menu")) hle_log("[menu] settings: opening the list of pages");
        open(-1, -1, 0);
    }
}

}  // namespace tje
