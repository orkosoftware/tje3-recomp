// First start on Windows: the download holds the game's program and none of its
// files, so a setup window asks for the player's own disc image or extracted
// folder, checks that it is the supported release, and copies the files beside
// the program. Downloadable content folders can be added the same way.
// (android_import.cpp does the same job on Android, with that system's own screens.)
#ifdef _WIN32
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "window.h"

namespace tje {
void hle_log(const char* fmt, ...);
}

namespace tje::gpu {

namespace {

namespace fs = std::filesystem;

constexpr char kXbeSha1[] = "eb00994059d1b7d357810a1d80c8878e8f14d10b";     // USA release
// The European release: its default.xbe only asks for a language and starts one of five programs.
constexpr char kEuropeSha1[] = "05ec81b370b86447c523555334693ac114d10275";
struct EuropeProgram { const wchar_t* file; const char* sha1; };
constexpr EuropeProgram kEuropePrograms[] = {
    {L"tjeiii_releasebritish.xbe", "bfe019a4ab53f15af4b1111835a58b629a2defc4"},
    {L"tjeiii_releasefrench.xbe", "3c6d0e8d2e00dde93f3e654c98c3b5ae8754255b"},
    {L"tjeiii_releasegerman.xbe", "10731e033564ee3309b2bbb93b56d6d2b9def61f"},
    {L"tjeiii_releaseitalian.xbe", "0bd84a41783ecaac36eaf98ef154c8381ee691cc"},
    {L"tjeiii_releasespanish.xbe", "41a79241ff78b5fc4a71ae21a24caf9e61b76702"},
};
constexpr uint32_t kTitleId = 0x5345000F;
constexpr uint64_t kSector = 2048;
// Where the game partition starts: extracted-style images, then full disc dumps.
constexpr uint64_t kIsoOffsets[] = {0, 0x18300000, 0xFD90000, 0x2080000};
constexpr char kIsoMagic[] = "MICROSOFT*XBOX*MEDIA";
constexpr uint64_t kSpare = 256ull << 20;       // free space to leave on the drive
const wchar_t kTitle[] = L"ToeJam & Earl III setup";

// ---------------------------------------------------------------- SHA-1

struct Sha1 {
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    uint8_t block[64];
    uint64_t total = 0;
    size_t used = 0;

    static uint32_t rol(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }

    void compress() {
        uint32_t w[80];
        for (int i = 0; i < 16; i++)
            w[i] = (uint32_t)block[i * 4] << 24 | (uint32_t)block[i * 4 + 1] << 16 | (uint32_t)block[i * 4 + 2] << 8 | block[i * 4 + 3];
        for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6; }
            uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }

    void add(const uint8_t* p, size_t n) {
        total += n;
        while (n) {
            size_t take = std::min(n, sizeof block - used);
            std::memcpy(block + used, p, take);
            used += take; p += take; n -= take;
            if (used == sizeof block) { compress(); used = 0; }
        }
    }

    std::string hex() {
        uint64_t bits = total * 8;
        uint8_t pad = 0x80;
        add(&pad, 1);
        pad = 0;
        while (used != 56) add(&pad, 1);
        uint8_t len[8];
        for (int i = 0; i < 8; i++) len[i] = (uint8_t)(bits >> (56 - 8 * i));
        add(len, 8);
        char out[41];
        for (int i = 0; i < 5; i++) std::snprintf(out + i * 8, 9, "%08x", h[i]);
        return out;
    }
};

// ---------------------------------------------------------------- files

struct Piece { std::wstring rel; uint64_t offset, size; };    // rel uses '/'; offset: into the disc image
struct Source {
    fs::path path;
    bool iso = false;
    bool europe = false;                        // the European release: five programs, files in data_eu
    uint64_t size = 0;
    std::vector<Piece> files;
};

std::wstring lower(std::wstring s) {
    for (wchar_t& c : s) c = (wchar_t)std::towlower(c);
    return s;
}

bool read_at(FILE* f, uint64_t offset, void* out, size_t n) {
    return _fseeki64(f, (long long)offset, SEEK_SET) == 0 && std::fread(out, 1, n, f) == n;
}

uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

std::string sha1_range(FILE* f, uint64_t offset, uint64_t size) {
    Sha1 s;
    std::vector<uint8_t> buf(1 << 20);
    if (_fseeki64(f, (long long)offset, SEEK_SET) != 0) return "";
    while (size) {
        size_t n = std::fread(buf.data(), 1, (size_t)std::min<uint64_t>(size, buf.size()), f);
        if (!n) return "";
        s.add(buf.data(), n);
        size -= n;
    }
    return s.hex();
}

uint64_t size_of(const fs::path& p) {
    std::error_code ec;
    const uint64_t n = fs::file_size(p, ec);
    return ec ? 0 : n;
}

// Every file in a disc image. False for anything that isn't a sound Xbox image.
bool iso_files(FILE* f, uint64_t image_size, std::vector<Piece>& out) {
    uint8_t vd[kSector];
    uint64_t base = 0;
    bool found = false;
    for (uint64_t offset : kIsoOffsets) {
        if (read_at(f, offset + 32 * kSector, vd, sizeof vd) && !std::memcmp(vd, kIsoMagic, 20) &&
            !std::memcmp(vd + 0x7EC, kIsoMagic, 20)) {
            base = offset;
            found = true;
            break;
        }
    }
    if (!found) return false;
    struct Dir { std::wstring path; uint32_t sector, size; };
    std::vector<Dir> dirs{{L"", le32(vd + 20), le32(vd + 24)}};
    size_t dirs_seen = 0;
    while (!dirs.empty()) {
        Dir d = dirs.back();
        dirs.pop_back();
        if (!d.size) continue;
        if (d.size > (16u << 20) || ++dirs_seen > 20000) return false;
        std::vector<uint8_t> buf(d.size);
        if (!read_at(f, base + d.sector * kSector, buf.data(), buf.size())) return false;
        // Directory entries form a binary tree linked by dword offsets.
        std::vector<uint32_t> stack{0};
        std::vector<bool> seen(buf.size() / 4 + 1);
        while (!stack.empty()) {
            uint32_t o = stack.back();
            stack.pop_back();
            if (o + 14 > buf.size() || seen[o / 4]) continue;
            seen[o / 4] = true;
            const uint8_t* e = buf.data() + o;
            uint32_t left = e[0] | e[1] << 8, right = e[2] | e[3] << 8, start = le32(e + 4), size = le32(e + 8);
            if (left == 0xFFFF && right == 0xFFFF && start == 0xFFFFFFFF) continue;     // padding
            uint8_t attr = e[12], nlen = e[13];
            if (o + 14 + nlen > buf.size()) return false;
            std::wstring name;
            for (int i = 0; i < nlen; i++) {
                const uint8_t ch = e[14 + i];
                if (ch < 0x20 || ch > 0x7e || std::strchr("/\\:*?\"<>|", ch)) return false;
                name += (wchar_t)ch;
            }
            if (name.empty() || name == L"." || name == L"..") return false;
            std::wstring rel = d.path.empty() ? name : d.path + L"/" + name;
            if (attr & 0x10) {
                dirs.push_back({rel, start, size});
            } else {
                uint64_t at = base + start * kSector;
                if (at + size > image_size) return false;
                out.push_back({rel, at, size});
                if (out.size() > 200000) return false;
            }
            if (left && left != 0xFFFF) stack.push_back(left * 4);
            if (right && right != 0xFFFF) stack.push_back(right * 4);
        }
    }
    return true;
}

void folder_files(const fs::path& root, std::vector<Piece>& out, uint64_t& total) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (!it->is_regular_file(e2)) continue;
        const uint64_t size = it->file_size(e2);
        if (e2) continue;
        out.push_back({fs::relative(it->path(), root, e2).generic_wstring(), 0, size});
        total += size;
    }
}

// Whether a file of the game is one of the programs that mark a finished copy: they are copied last.
bool is_program(const Source& s, const std::wstring& rel) {
    const std::wstring name = lower(rel);
    if (!s.europe) return name == L"default.xbe";
    for (const EuropeProgram& p : kEuropePrograms)
        if (name == p.file) return true;
    return false;
}

// Checks that path is a supported copy of the game. Fills source, or returns the reason it isn't.
std::wstring inspect_source(const fs::path& path, Source& s) {
#ifdef TJE_ENTRY
    const std::wstring wrong = L"This isn't a supported copy of the game. The USA and European Xbox releases work.";
#else
    const std::wstring wrong = L"This isn't the supported copy of the game. Only the USA Xbox release works.";
#endif
    std::error_code ec;
    s = Source();
    s.path = path;
    FILE* f = nullptr;                          // the disc image, when it is one
    if (fs::is_directory(path, ec)) {
        folder_files(path, s.files, s.size);
    } else {
        f = _wfopen(path.c_str(), L"rb");
        if (!f) return L"That file can't be read.";
        s.iso = true;
        if (!iso_files(f, size_of(path), s.files)) {
            std::fclose(f);
            return L"That file isn't an Xbox disc image. It must be an uncompressed .iso.";
        }
        for (const Piece& p : s.files) s.size += p.size;
    }
    // The SHA-1 of a file in the top folder of the copy, or "" when it isn't there.
    auto sha1_of = [&](const std::wstring& name) -> std::string {
        for (const Piece& p : s.files) {
            if (lower(p.rel) != name) continue;
            if (f) return sha1_range(f, p.offset, p.size);
            const fs::path file = path / p.rel;
            FILE* one = _wfopen(file.c_str(), L"rb");
            if (!one) return "";
            const std::string h = sha1_range(one, 0, size_of(file));
            std::fclose(one);
            return h;
        }
        return "";
    };
    std::wstring problem;
    const std::string xbe = sha1_of(L"default.xbe");
    if (xbe.empty()) {
        problem = s.iso ? L"That disc image has no default.xbe." : L"That folder has no default.xbe, so it isn't an extracted copy of the game.";
    } else if (xbe == kXbeSha1) {
    }
#ifdef TJE_ENTRY
    else if (xbe == kEuropeSha1) {
        s.europe = true;
        for (const EuropeProgram& p : kEuropePrograms)
            if (sha1_of(p.file) != p.sha1) problem = wrong;
    }
#endif
    else problem = wrong;
    if (f) std::fclose(f);
    return problem;
}

// Downloadable content packs at or under folder: offer id -> pack folder.
void find_packs(const fs::path& folder, std::map<uint32_t, fs::path>& packs, int depth = 0) {
    std::error_code ec;
    std::vector<fs::path> subdirs;
    fs::path meta;
    for (fs::directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (it->is_directory(e2)) subdirs.push_back(it->path());
        else if (lower(it->path().filename().wstring()) == L"contentmeta.xbx") meta = it->path();
    }
    if (!meta.empty()) {
        uint8_t header[0x6c];
        FILE* f = _wfopen(meta.c_str(), L"rb");
        const bool ok = f && std::fread(header, 1, sizeof header, f) == sizeof header;
        if (f) std::fclose(f);
        if (ok && !std::memcmp(header + 0x14, "XCSF", 4) && le32(header + 0x24) == kTitleId) packs[le32(header + 0x28)] = folder;
        return;
    }
    if (depth < 8)
        for (const fs::path& d : subdirs) find_packs(d, packs, depth + 1);
}

const wchar_t* offer_name(uint32_t offer) {
    return offer == 1 ? L"Suteki" : offer == 2 ? L"EarlBot" : offer == 3 ? L"GeekJam" : offer == 0x10 ? L"Hades Environment" :
           offer == 0x20 ? L"Funkadelic Environment" : L"other content";
}

// ---------------------------------------------------------------- the window

enum { ID_ISO = 101, ID_FOLDER, ID_ADD_DLC, ID_CLEAR_DLC, ID_INSTALL, ID_SAVES, ID_ISO2, ID_FOLDER2, ID_CLEAR2,
       WM_SOURCE_CHECKED = WM_APP + 1, WM_DLC_CHECKED, WM_PROGRESS, WM_FINISHED, WM_SOURCE2_CHECKED };

#ifdef TJE_ENTRY
const bool kTwoDiscs = true;                    // this program runs both releases, so a first install can take both discs
#else
const bool kTwoDiscs = false;
#endif

HWND g_win, g_source_box, g_source_status, g_dlc_box, g_dlc_status, g_install, g_bar, g_status;
HWND g_iso_btn, g_folder_btn, g_add_btn, g_clear_btn, g_saves_btn, g_saves_box, g_saves_status;
HFONT g_font;
fs::path g_home;                                // the folder holding the program
Source g_source;
// The other release, chosen as well on a first install: optional, and only needed for its languages.
Source g_source2;
HWND g_source2_box, g_source2_status, g_iso2_btn, g_folder2_btn, g_clear2_btn;
bool g_source2_ok = false, g_source2_checking = false;
int g_source2_check = 0;
std::wstring g_source2_text;                    // what its check said
std::vector<fs::path> g_dlc_folders;
std::map<uint32_t, fs::path> g_packs;
bool g_source_ok = false, g_source_checking = false, g_dlc_checking = false, g_copying = false, g_done = false;
fs::path g_old_user;                            // an older install's userdata folder, to bring its saved games over
bool g_adding = false;                          // a disc is installed already; this run adds the other one
bool g_saves_ok = false;                        // one was chosen and holds saved games
std::atomic<bool> g_saves_failed{false};
std::atomic<bool> g_cancel{false};
int g_source_check = 0, g_dlc_check = 0;        // only the newest check's answer counts

struct Checked { int id; Source source; std::wstring problem; std::map<uint32_t, fs::path> packs; size_t files = 0; };

// Both boxes hold the same release: there is nothing for the second one to add.
bool same_release_twice() { return g_source_ok && g_source2_ok && g_source.europe == g_source2.europe; }

void update_controls() {
    EnableWindow(g_install, g_source_ok && !g_source_checking && !g_source2_checking && !same_release_twice() && !g_dlc_checking && !g_copying);
    for (HWND h : {g_iso_btn, g_folder_btn, g_add_btn, g_clear_btn, g_saves_btn, g_iso2_btn, g_folder2_btn, g_clear2_btn})
        if (h) EnableWindow(h, !g_copying);
}

void show_second_status() {
    if (!g_source2_status || g_source2_checking) return;
    const wchar_t* twice = g_source2.europe ? L"That is the European release again. Choose your USA disc here, or press Clear to install one disc."
                                            : L"That is the USA release again. Choose your European disc here, or press Clear to install one disc.";
    SetWindowTextW(g_source2_status, same_release_twice() ? twice : g_source2_text.c_str());
    InvalidateRect(g_source2_status, nullptr, TRUE);
}

// Saved games sit in <userdata>/E/UDATA/<title id>, one folder each.
size_t count_saves(const fs::path& user) {
    std::error_code ec;
    size_t n = 0;
    for (fs::directory_iterator it(user / L"E" / L"UDATA" / L"5345000f", ec), end; !ec && it != end; it.increment(ec))
        if (it->is_directory(ec)) n++;
    return n;
}

// The userdata folder of an install at or around the chosen folder: the player may point at the old
// install, at its "game" folder (versions before 2.0), at userdata itself or at the game files inside.
fs::path find_userdata(const fs::path& chosen) {
    const fs::path up = chosen.parent_path();
    for (const fs::path& c : {chosen / L"game" / L"userdata", chosen / L"userdata", chosen, up / L"userdata", up})
        if (count_saves(c)) return c;
    return {};
}

// Saved games as an Xbox keeps them (E:\UDATA\5345000f\<save>\SaveMeta.xbx), copied off a console:
// the folder holding the save folders, at or around the chosen one.
size_t count_xbox_saves(const fs::path& folder) {
    std::error_code ec;
    size_t n = 0;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_directory(ec) && fs::exists(it->path() / L"SaveMeta.xbx", ec)) n++;
    return n;
}
fs::path find_xbox_saves(const fs::path& chosen) {
    const fs::path up = chosen.parent_path();
    for (const fs::path& c : {chosen, chosen / L"5345000f", chosen / L"UDATA" / L"5345000f", chosen / L"E" / L"UDATA" / L"5345000f"})
        if (count_xbox_saves(c)) return c;
    if (lower(up.filename().wstring()) == L"5345000f" && count_xbox_saves(up)) return up;      // one save's own folder
    return {};
}

void choose_saves(const fs::path& chosen, bool asked) {
    fs::path user = find_userdata(chosen);
    const bool xbox = user.empty() && asked && !find_xbox_saves(chosen).empty();
    if (xbox) user = find_xbox_saves(chosen);
    std::error_code ec;
    if (!user.empty() && fs::equivalent(user, g_home / L"userdata", ec)) return;      // this install's own
    if (user.empty() && !asked) return;
    g_saves_ok = !user.empty();
    g_old_user = user;
    SetWindowTextW(g_saves_box, g_saves_ok ? user.c_str() : chosen.c_str());
    const size_t n = !g_saves_ok ? 0 : xbox ? count_xbox_saves(user) : count_saves(user);
    const std::wstring text = !g_saves_ok ? L"No saved games found there. Choose the older version's folder, or an Xbox's 5345000f saves folder."
                              : xbox ? std::to_wstring(n) + (n == 1 ? L" saved game from an Xbox found. It is" : L" saved games from an Xbox found. They are") +
                                       L" copied; the folder is left as it is."
                              : std::to_wstring(n) + (n == 1 ? L" saved game found. It is" : L" saved games found. They are") +
                                L" copied along with your options; the old folder is left as it is.";
    SetWindowTextW(g_saves_status, text.c_str());
    InvalidateRect(g_saves_status, nullptr, TRUE);
}

// Brings an older install's saved games and options into this one. Nothing already here is replaced.
bool copy_saves(const fs::path& from) {
    const fs::path to = g_home / L"userdata";
    std::error_code ec;
    fs::create_directories(to, ec);
    bool ok = !ec;
    const auto opts = fs::copy_options::recursive | fs::copy_options::skip_existing;
    if (!fs::exists(from / L"E", ec) && count_xbox_saves(from)) {      // an Xbox's saves folder: the game signs them for itself when it starts
        const fs::path slot = to / L"E" / L"UDATA" / L"5345000f";
        fs::create_directories(slot, ec);
        fs::copy(from, slot, opts, ec);
        hle_log("[import] saved games from an Xbox: %s", ec ? "failed" : "copied");
        return !ec;
    }
    for (const wchar_t* part : {L"E", L"save_backups"}) {
        if (!fs::exists(from / part, ec)) continue;
        fs::copy(from / part, to / part, opts, ec);
        ok = ok && !ec;
    }
    // Options: settings.ini since 2.0, tje3.ini beside the userdata folder before that.
    for (const fs::path& ini : {from / L"settings.ini", from.parent_path() / L"tje3.ini"})
        if (fs::exists(ini, ec)) {
            fs::copy_file(ini, to / L"settings.ini", fs::copy_options::skip_existing, ec);
            break;
        }
    hle_log("[import] saved games from an older install: %s", ok ? "copied" : "failed");
    return ok;
}

std::wstring pick_folder(const wchar_t* title) {
    BROWSEINFOW bi{};
    bi.hwndOwner = g_win;
    bi.lpszTitle = title;
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    wchar_t path[MAX_PATH * 2] = L"";
    if (PIDLIST_ABSOLUTE id = SHBrowseForFolderW(&bi)) {
        SHGetPathFromIDListW(id, path);
        CoTaskMemFree(id);
    }
    return path;
}

std::wstring pick_iso() {
    wchar_t path[MAX_PATH * 2] = L"";
    OPENFILENAMEW o{sizeof o};
    o.hwndOwner = g_win;
    o.lpstrFilter = L"Xbox disc image (*.iso)\0*.iso\0All files\0*.*\0";
    o.lpstrFile = path;
    o.nMaxFile = MAX_PATH * 2;
    o.lpstrTitle = L"Choose your disc image";
    o.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    GetOpenFileNameW(&o);
    return path;
}

void check_source(const std::wstring& path) {
    g_source_ok = false;
    g_source_checking = true;
    SetWindowTextW(g_source_box, path.c_str());
    SetWindowTextW(g_source_status, L"Checking...");
    update_controls();
    const int id = ++g_source_check;
    std::thread([id, path] {
        auto* r = new Checked{id};
        r->problem = inspect_source(path, r->source);
        PostMessageW(g_win, WM_SOURCE_CHECKED, 0, (LPARAM)r);
    }).detach();
}

void check_source2(const std::wstring& path) {
    g_source2_ok = false;
    g_source2_checking = true;
    SetWindowTextW(g_source2_box, path.c_str());
    SetWindowTextW(g_source2_status, L"Checking...");
    update_controls();
    const int id = ++g_source2_check;
    std::thread([id, path] {
        auto* r = new Checked{id};
        r->problem = inspect_source(path, r->source);
        PostMessageW(g_win, WM_SOURCE2_CHECKED, 0, (LPARAM)r);
    }).detach();
}

void check_dlc() {
    SendMessageW(g_dlc_box, LB_RESETCONTENT, 0, 0);
    for (auto& p : g_dlc_folders) SendMessageW(g_dlc_box, LB_ADDSTRING, 0, (LPARAM)p.c_str());
    g_packs.clear();
    const int id = ++g_dlc_check;
    g_dlc_checking = !g_dlc_folders.empty();
    SetWindowTextW(g_dlc_status, g_dlc_checking ? L"Checking..." : L"");
    update_controls();
    if (!g_dlc_checking) return;
    std::vector<fs::path> folders = g_dlc_folders;
    std::thread([id, folders] {
        auto* r = new Checked{id};
        for (const fs::path& f : folders) find_packs(f, r->packs);
        for (const auto& [offer, path] : r->packs) {
            std::vector<Piece> files;
            uint64_t total = 0;
            folder_files(path, files, total);
            r->files += files.size();
        }
        PostMessageW(g_win, WM_DLC_CHECKED, 0, (LPARAM)r);
    }).detach();
}

// Copies one file, or a range of the disc image, to target. An interrupted file is left as .part.
bool copy_piece(FILE* in, uint64_t offset, uint64_t size, const fs::path& target, std::vector<uint8_t>& buf, uint64_t& done) {
    if (size && size_of(target) == size) {    // from an earlier, interrupted run
        done += size;
        return true;
    }
    std::error_code ec;
    fs::create_directories(target.parent_path(), ec);
    fs::path part = target;
    part += L".part";
    FILE* out = _wfopen(part.c_str(), L"wb");
    if (!out) return false;
    bool ok = _fseeki64(in, (long long)offset, SEEK_SET) == 0;
    while (ok && size && !g_cancel) {
        size_t n = std::fread(buf.data(), 1, (size_t)std::min<uint64_t>(size, buf.size()), in);
        ok = n && std::fwrite(buf.data(), 1, n, out) == n;
        size -= n;
        done += n;
    }
    ok = std::fclose(out) == 0 && ok && !g_cancel;
    if (!ok) {
        fs::remove(part, ec);
        return false;
    }
    fs::remove(target, ec);
    fs::rename(part, target, ec);
    return !ec;
}

// The worker: content packs, then the game's files with default.xbe last, whose presence marks a finished copy.
// second is the other release when both discs are installed at once; it has no files otherwise.
void copy_everything(Source source, Source second, std::map<uint32_t, fs::path> packs, fs::path old_user) {
    struct Job { fs::path from; uint64_t offset, size; fs::path to; };
    std::vector<Job> jobs;
    uint64_t need = 0;
    for (const auto& [offer, path] : packs) {
        wchar_t name[20];
        std::swprintf(name, 20, L"%08X%08X", kTitleId, offer);
        std::vector<Piece> files;
        uint64_t total = 0;
        folder_files(path, files, total);
        for (const Piece& p : files) jobs.push_back({path / p.rel, 0, p.size, g_home / L"DLC" / name / p.rel});
    }
    const fs::path data = g_home / (source.europe ? L"data_eu" : L"data");
    for (const Source* one : {&source, &second}) {
        const Source& src = *one;
        const fs::path into = g_home / (src.europe ? L"data_eu" : L"data");
        for (int last = 0; last < 2; last++)    // the programs last: their presence marks a finished copy
            for (const Piece& p : src.files) {
                if (is_program(src, p.rel) != (last == 1)) continue;
                // The names the programs are looked for by, whatever the copy's own capitals.
                std::wstring rel = p.rel;
                if (last) {
                    for (wchar_t& ch : rel) ch = (wchar_t)std::towupper(ch);
                    rel = src.europe ? rel.substr(0, rel.size() - 4) + L".xbe" : L"default.xbe";
                }
                jobs.push_back({src.iso ? src.path : src.path / p.rel, p.offset, p.size, into / rel});
            }
    }
    for (const Job& j : jobs) need += j.size;

    auto finish = [](const wchar_t* problem) {
        g_done = problem == nullptr;
        if (problem && *problem) hle_log("[import] %ls", problem);
        if (g_win) PostMessageW(g_win, WM_FINISHED, problem == nullptr, (LPARAM)problem);
    };
    std::error_code ec;
    fs::create_directories(data, ec);
    fs::create_directories(g_home / L"DLC", ec);
    if (ec) return finish(L"Windows won't allow writing to the game's folder. Move the folder out of Program Files, "
                          L"for example to Documents or another drive, and start the game again.");
    ULARGE_INTEGER free_bytes{};
    if (GetDiskFreeSpaceExW(g_home.c_str(), &free_bytes, nullptr, nullptr) && free_bytes.QuadPart < need + kSpare) {
        static wchar_t text[200];
        std::swprintf(text, 200, L"The drive needs about %.1f GB free and has %.1f GB. Free some space, or move the game's folder to "
                      L"another drive, then try again.", (double)(need + kSpare) / (1 << 30), (double)free_bytes.QuadPart / (1 << 30));
        return finish(text);
    }
    if (!old_user.empty() && !copy_saves(old_user)) g_saves_failed = true;      // told at the end; the game still installs
    std::vector<uint8_t> buf(1 << 20);
    uint64_t done = 0;
    std::map<fs::path, FILE*> images;           // each disc image is opened once
    bool ok = true;
    for (const Source* one : {&source, &second})
        if (one->iso && !one->files.empty()) ok = (images[one->path] = _wfopen(one->path.c_str(), L"rb")) != nullptr && ok;
    DWORD shown = 0;
    for (size_t i = 0; ok && i < jobs.size(); i++) {
        const Job& j = jobs[i];
        const auto image = images.find(j.from);
        FILE* in = image != images.end() ? image->second : _wfopen(j.from.c_str(), L"rb");
        ok = in && copy_piece(in, j.offset, j.size, j.to, buf, done);
        if (in && image == images.end()) std::fclose(in);
        if (!ok) hle_log("[import] failed on file %zu of %zu", i + 1, jobs.size());
        const DWORD now = GetTickCount();
        if (g_win && (now - shown > 100 || i + 1 == jobs.size())) {
            shown = now;
            PostMessageW(g_win, WM_PROGRESS, (WPARAM)(need ? done * 1000 / need : 1000), 0);
        }
    }
    for (const auto& [path, f] : images)
        if (f) std::fclose(f);
    if (g_cancel) return finish(L"");
    finish(ok ? nullptr : L"A file couldn't be read or written. Check that the drive has free space and that your copy of "
                          L"the game is complete, then press Install again.");
}

HWND add(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id = 0, DWORD ex = 0) {
    HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, g_win, (HMENU)(INT_PTR)id,
                             GetModuleHandleW(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
    return c;
}

// A first install can take the other release as well; adding a disc later has only the one to choose.
const int kSecondRow = 100;
bool second_disc_row() { return kTwoDiscs && !g_adding; }

void build_ui() {
    const DWORD tab = WS_TABSTOP;
    add(L"STATIC", g_adding ? L"Add your other disc. Its files are copied into this program's folder, beside the copy of the game "
                              L"that is already installed. Close this window to go back to the game without adding it."
                            : L"This download holds none of the game's files. To play, it needs your own copy of the game, "
                              L"which is copied into this program's folder.", 0, 16, 14, 610, 36);
#ifdef TJE_ENTRY
    add(L"STATIC", L"Your copy of the game (USA or European Xbox disc):", 0, 16, 60, 400, 20);
#else
    add(L"STATIC", L"Your copy of the game (USA Xbox disc):", 0, 16, 60, 400, 20);
#endif
    g_source_box = add(L"EDIT", L"", ES_READONLY | ES_AUTOHSCROLL, 16, 82, 610, 24, 0, WS_EX_CLIENTEDGE);
    g_iso_btn = add(L"BUTTON", L"Choose disc image (.iso)...", tab, 16, 114, 200, 30, ID_ISO);
    g_folder_btn = add(L"BUTTON", L"Choose extracted folder...", tab, 226, 114, 200, 30, ID_FOLDER);
    g_source_status = add(L"STATIC", L"", 0, 16, 150, 610, 20);

    int d = 0;                                  // how far the rest is moved down by the second disc's row
    if (second_disc_row()) {
        add(L"STATIC", L"Your other disc (optional). One disc is all the game needs: add the European disc only for its "
                       L"other languages (French, German, Italian, Spanish and UK English).", 0, 16, 180, 610, 36);
        g_source2_box = add(L"EDIT", L"", ES_READONLY | ES_AUTOHSCROLL, 16, 220, 290, 24, 0, WS_EX_CLIENTEDGE);
        g_iso2_btn = add(L"BUTTON", L"Disc image...", tab, 316, 217, 110, 30, ID_ISO2);
        g_folder2_btn = add(L"BUTTON", L"Folder...", tab, 432, 217, 110, 30, ID_FOLDER2);
        g_clear2_btn = add(L"BUTTON", L"Clear", tab, 548, 217, 78, 30, ID_CLEAR2);
        g_source2_status = add(L"STATIC", L"", 0, 16, 252, 610, 20);
        d = kSecondRow;
    }

    add(L"STATIC", L"Downloadable content folders (optional):", 0, 16, 180 + d, 400, 20);
    g_dlc_box = add(L"LISTBOX", L"", WS_VSCROLL | LBS_NOSEL, 16, 202 + d, 610, 62, 0, WS_EX_CLIENTEDGE);
    g_add_btn = add(L"BUTTON", L"Add DLC folder...", tab, 16, 270 + d, 200, 30, ID_ADD_DLC);
    g_clear_btn = add(L"BUTTON", L"Clear list", tab, 226, 270 + d, 120, 30, ID_CLEAR_DLC);
    g_dlc_status = add(L"STATIC", L"", 0, 16, 306 + d, 610, 36);

    add(L"STATIC", L"Saved games from an older version in another folder, or from an Xbox (optional):", 0, 16, 348 + d, 610, 20);
    g_saves_box = add(L"EDIT", L"", ES_READONLY | ES_AUTOHSCROLL, 16, 370 + d, 400, 24, 0, WS_EX_CLIENTEDGE);
    g_saves_btn = add(L"BUTTON", L"Choose saves folder...", tab, 426, 367 + d, 200, 30, ID_SAVES);
    g_saves_status = add(L"STATIC", L"", 0, 16, 402 + d, 610, 36);

    add(L"STATIC", L"The game is copied to:", 0, 16, 444 + d, 400, 20);
    add(L"EDIT", g_home.c_str(), ES_READONLY | ES_AUTOHSCROLL, 16, 466 + d, 610, 24, 0, WS_EX_CLIENTEDGE);
    g_status = add(L"STATIC", L"", 0, 16, 502 + d, 610, 36);
    g_bar = add(PROGRESS_CLASSW, L"", PBS_SMOOTH, 16, 542 + d, 480, 24);
    SendMessageW(g_bar, PBM_SETRANGE32, 0, 1000);
    g_install = add(L"BUTTON", L"Install", tab | BS_DEFPUSHBUTTON, 506, 537 + d, 120, 34, ID_INSTALL);
    update_controls();
}

LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_ISO: {
            std::wstring p = pick_iso();
            if (!p.empty()) check_source(p);
            break;
        }
        case ID_FOLDER: {
            std::wstring p = pick_folder(L"Choose the folder that holds default.xbe");
            if (!p.empty()) check_source(p);
            break;
        }
        case ID_ISO2: {
            std::wstring p = pick_iso();
            if (!p.empty()) check_source2(p);
            break;
        }
        case ID_FOLDER2: {
            std::wstring p = pick_folder(L"Choose the folder that holds your other disc's default.xbe");
            if (!p.empty()) check_source2(p);
            break;
        }
        case ID_CLEAR2:
            ++g_source2_check;                  // an answer still on its way no longer counts
            g_source2_ok = g_source2_checking = false;
            g_source2 = Source();
            g_source2_text.clear();
            SetWindowTextW(g_source2_box, L"");
            show_second_status();
            update_controls();
            break;
        case ID_ADD_DLC: {
            std::wstring p = pick_folder(L"Choose a DLC folder, or the folder that holds several");
            if (!p.empty()) { g_dlc_folders.push_back(p); check_dlc(); }
            break;
        }
        case ID_CLEAR_DLC: g_dlc_folders.clear(); check_dlc(); break;
        case ID_SAVES: {
            std::wstring p = pick_folder(L"Choose the older version's folder, or the 5345000f folder copied from an Xbox's E:\\UDATA");
            if (!p.empty()) choose_saves(p, true);
            break;
        }
        case ID_INSTALL:
            g_copying = true;
            g_cancel = false;
            update_controls();
            SendMessageW(g_bar, PBM_SETPOS, 0, 0);
            SetWindowTextW(g_status, L"Copying the game files. This takes a few minutes.");
            std::thread(copy_everything, g_source, g_source2_ok ? g_source2 : Source(), g_packs, g_saves_ok ? g_old_user : fs::path()).detach();
            break;
        }
        return 0;
    case WM_CTLCOLORSTATIC: {
        HWND c = (HWND)lp;
        if (c != g_source_status && c != g_dlc_status && c != g_saves_status && c != g_source2_status) break;
        wchar_t text[16] = L"";
        GetWindowTextW(c, text, 16);
        const bool ok = c == g_source_status ? g_source_ok : c == g_saves_status ? g_saves_ok :
                        c == g_source2_status ? g_source2_ok && !same_release_twice() : !g_packs.empty();
        const bool checking = !wcsncmp(text, L"Checking", 8);
        SetTextColor((HDC)wp, checking ? RGB(90, 90, 90) : ok ? RGB(0, 120, 0) : RGB(190, 0, 0));
        SetBkMode((HDC)wp, TRANSPARENT);
        return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
    }
    case WM_SOURCE_CHECKED: {
        auto* r = (Checked*)lp;
        if (r->id == g_source_check) {
            g_source_ok = r->problem.empty();
            std::error_code ec;
            if (g_source_ok && g_adding && fs::exists(g_home / (r->source.europe ? L"data_eu" : L"data") / L"default.xbe", ec)) {
                g_source_ok = false;
                r->problem = r->source.europe ? L"The European release is already installed. Choose your USA Xbox disc."
                                              : L"The USA release is already installed. Choose your European Xbox disc.";
            }
            wchar_t good[96];
            std::swprintf(good, 96, r->source.europe ? L"Good: this is the European Xbox release, with five languages (%.1f GB)."
                                                    : L"Good: this is the USA Xbox release (%.1f GB).", (double)r->source.size / (1 << 30));
            SetWindowTextW(g_source_status, g_source_ok ? good : r->problem.c_str());
            if (g_source_ok) g_source = std::move(r->source);
            // The game files of an older install were chosen: its saved games are right beside them.
            if (g_source_ok && !g_source.iso && !g_saves_ok) choose_saves(g_source.path, false);
            g_source_checking = false;
            InvalidateRect(g_source_status, nullptr, TRUE);
            show_second_status();
            update_controls();
        }
        delete r;
        return 0;
    }
    case WM_SOURCE2_CHECKED: {
        auto* r = (Checked*)lp;
        if (r->id == g_source2_check) {
            g_source2_ok = r->problem.empty();
            wchar_t good[96];
            std::swprintf(good, 96, r->source.europe ? L"Good: this is the European Xbox release, with five languages (%.1f GB)."
                                                    : L"Good: this is the USA Xbox release (%.1f GB).", (double)r->source.size / (1 << 30));
            g_source2_text = g_source2_ok ? good : r->problem;
            g_source2 = g_source2_ok ? std::move(r->source) : Source();
            g_source2_checking = false;
            show_second_status();
            update_controls();
        }
        delete r;
        return 0;
    }
    case WM_DLC_CHECKED: {
        auto* r = (Checked*)lp;
        if (r->id != g_dlc_check) { delete r; return 0; }
        g_dlc_checking = false;
        g_packs = std::move(r->packs);
        std::wstring text = L"No DLC packs found there.";
        if (!g_packs.empty()) {
            text = std::to_wstring(g_packs.size()) + (g_packs.size() == 1 ? L" DLC pack found, " : L" DLC packs found, ") +
                   std::to_wstring(r->files) + L" files: ";
            bool first = true;
            for (const auto& [offer, path] : g_packs) {
                text += (first ? L"" : L", ") + std::wstring(offer_name(offer));
                first = false;
            }
            text += L".";
        }
        SetWindowTextW(g_dlc_status, text.c_str());
        InvalidateRect(g_dlc_status, nullptr, TRUE);
        update_controls();
        delete r;
        return 0;
    }
    case WM_PROGRESS:
        SendMessageW(g_bar, PBM_SETPOS, wp, 0);
        return 0;
    case WM_FINISHED:
        g_copying = false;
        if (wp) {
            if (g_saves_failed)
                MessageBoxW(h, L"The game is installed, but the saved games from the older version couldn't all be copied.\n\n"
                            L"You can copy them by hand: put the old userdata folder's contents into the userdata folder "
                            L"beside TJE3.exe.", kTitle, MB_OK | MB_ICONWARNING);
            else if (g_adding)
                MessageBoxW(h, g_source.europe ? L"The European disc is added.\n\nIts five languages are under Options > Settings > Language."
                                               : L"The USA disc is added.\n\nIts English is under Options > Settings > Language.",
                            kTitle, MB_OK | MB_ICONINFORMATION);
            DestroyWindow(h);
            return 0;
        }
        SetWindowTextW(g_status, lp ? (const wchar_t*)lp : L"");
        if (g_cancel) DestroyWindow(h);
        else update_controls();
        return 0;
    case WM_CLOSE:
        if (g_copying) {
            if (MessageBoxW(h, L"The game files are still being copied. Stop and close?", kTitle, MB_YESNO | MB_ICONQUESTION) == IDYES)
                g_cancel = true;                // the window closes once the worker has stopped
            return 0;
        }
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

bool windows_import_game(const std::string& from) {
    wchar_t exe[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
    g_home = fs::path(exe).parent_path();
    {
        std::error_code ec;
        g_adding = fs::exists(g_home / L"data" / L"default.xbe", ec) || fs::exists(g_home / L"data_eu" / L"default.xbe", ec);
    }
    hle_log(g_adding ? "[import] adding another disc" : "[import] no game files yet: starting setup");
    if (!from.empty()) {                        // --import: no questions and no window
        Source source;
        const std::wstring problem = inspect_source(fs::path(from), source);
        if (!problem.empty()) {
            hle_log("[import] %ls", problem.c_str());
            return false;
        }
        std::map<uint32_t, fs::path> packs;
        copy_everything(source, Source(), packs, source.iso ? fs::path() : find_userdata(source.path));     // an older install's files: its saves too
        hle_log("[import] %s", g_done ? "done" : "failed");
        return g_done;
    }
    SetProcessDPIAware();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX cc{sizeof cc, ICC_PROGRESS_CLASS};
    InitCommonControlsEx(&cc);
    NONCLIENTMETRICSW nm{sizeof nm};
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof nm, &nm, 0);
    g_font = CreateFontIndirectW(&nm.lfMessageFont);

    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"tje3setup";
    RegisterClassW(&wc);
    RECT r{0, 0, 642, 586 + (second_disc_row() ? kSecondRow : 0)};
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&r, style, FALSE);
    g_win = CreateWindowExW(0, wc.lpszClassName, kTitle, style, CW_USEDEFAULT, CW_USEDEFAULT,
                            r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    if (!g_win) return false;
    build_ui();
    {   // For tests: TJE_WINDOW_AT=x,y shows the window there without making it active, and
        // TJE_SETUP_SOURCE / TJE_SETUP_SOURCE2 / TJE_SETUP_SAVES choose the copies of the game and a saves folder as the buttons would.
        wchar_t v[MAX_PATH * 2];
        int ax = 0, ay = 0;
        if (GetEnvironmentVariableW(L"TJE_WINDOW_AT", v, 32) && std::swscanf(v, L"%d,%d", &ax, &ay) == 2) {
            SetWindowPos(g_win, nullptr, ax, ay, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            ShowWindow(g_win, SW_SHOWNOACTIVATE);
        } else {
            ShowWindow(g_win, SW_SHOW);
        }
        if (GetEnvironmentVariableW(L"TJE_SETUP_SOURCE", v, MAX_PATH * 2)) check_source(v);
        if (g_source2_box && GetEnvironmentVariableW(L"TJE_SETUP_SOURCE2", v, MAX_PATH * 2)) check_source2(v);
        if (GetEnvironmentVariableW(L"TJE_SETUP_SAVES", v, MAX_PATH * 2)) choose_saves(v, true);
    }
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(g_win, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    UnregisterClassW(wc.lpszClassName, inst);
    g_win = nullptr;
    hle_log("[import] %s", g_done ? "done" : "closed before the game was copied");
    return g_done;
}

void windows_add_disc() {
    SetEnvironmentVariableW(L"TJE_ADD_DISC", L"1");
    restart_program();
}

void restart_program() {
    SetEnvironmentVariableW(L"TJE_INPUT", nullptr);        // a test's scripted buttons are for one run
    std::wstring cmd = GetCommandLineW();
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    TerminateProcess(GetCurrentProcess(), 0);
}

void windows_add_dlc(const std::string& dlc_root) {
    static const wchar_t title[] = L"ToeJam & Earl III";
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    g_win = FindWindowW(L"tje3", nullptr);      // the game's window owns the dialogs
    const HWND owner = g_win;
    const std::wstring folder = pick_folder(L"Choose a DLC folder, or the folder that holds several");
    g_win = nullptr;                            // the copy below reports to nobody
    if (!folder.empty()) {
        std::map<uint32_t, fs::path> packs;
        find_packs(folder, packs);
        std::wstring text;
        UINT icon = MB_ICONINFORMATION;
        bool restart = false;
        if (packs.empty()) {
            text = L"No downloadable content for this game was found in that folder.\n\n"
                   L"Choose a pack's own folder (it holds ContentMeta.xbx) or a folder that contains several.";
            icon = MB_ICONWARNING;
        } else {
            const HCURSOR before = SetCursor(LoadCursor(nullptr, IDC_WAIT));
            std::vector<uint8_t> buf(1 << 20);
            uint64_t done = 0;
            bool ok = true;
            g_cancel = false;
            for (const auto& [offer, path] : packs) {
                wchar_t name[20];
                std::swprintf(name, 20, L"%08X%08X", kTitleId, offer);
                std::vector<Piece> files;
                uint64_t total = 0;
                folder_files(path, files, total);
                for (const Piece& p : files) {
                    FILE* in = _wfopen((path / p.rel).c_str(), L"rb");
                    ok = in && copy_piece(in, 0, p.size, fs::path(dlc_root) / name / p.rel, buf, done) && ok;
                    if (in) std::fclose(in);
                }
            }
            SetCursor(before);
            hle_log("[import] %zu content pack(s) added from the menu: %s", packs.size(), ok ? "ok" : "failed");
            if (ok) {
                text = std::to_wstring(packs.size()) + (packs.size() == 1 ? L" pack added: " : L" packs added: ");
                bool first = true;
                for (const auto& [offer, path] : packs) {
                    text += (first ? L"" : L", ") + std::wstring(offer_name(offer));
                    first = false;
                }
                text += L".\n\nThe game has to restart to use the new content. Restart it now?";
                restart = true;
            } else {
                text = L"A file couldn't be copied. Check that the drive has free space, then try again.";
                icon = MB_ICONERROR;
            }
        }
        if (!restart) {
            MessageBoxW(owner, text.c_str(), title, MB_OK | icon);
        } else if (MessageBoxW(owner, text.c_str(), title, MB_YESNO | MB_ICONQUESTION) == IDYES) {
            // The same program with the same options, started afresh; this one then ends.
            std::wstring cmd = GetCommandLineW();
            STARTUPINFOW si{sizeof si};
            PROCESS_INFORMATION pi{};
            if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
                hle_log("[import] restarting for the new content");
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                TerminateProcess(GetCurrentProcess(), 0);
            }
            MessageBoxW(owner, L"The game couldn't restart itself. Close it and start it again.", title, MB_OK | MB_ICONWARNING);
        }
    }
    if (owner) SetForegroundWindow(owner);
    if (SUCCEEDED(com)) CoUninitialize();
}

}  // namespace tje::gpu
#endif
