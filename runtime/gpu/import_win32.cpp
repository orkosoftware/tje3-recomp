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

// Checks that path is the supported game. Fills source, or returns the reason it isn't.
std::wstring inspect_source(const fs::path& path, Source& s) {
    const std::wstring wrong = L"This isn't the supported copy of the game. Only the USA Xbox release works.";
    std::error_code ec;
    s = Source();
    s.path = path;
    if (fs::is_directory(path, ec)) {
        fs::path xbe;
        for (fs::directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec))
            if (lower(it->path().filename().wstring()) == L"default.xbe") xbe = it->path();
        if (xbe.empty()) return L"That folder has no default.xbe, so it isn't an extracted copy of the game.";
        FILE* f = _wfopen(xbe.c_str(), L"rb");
        if (!f) return L"default.xbe in that folder can't be read.";
        const bool ok = sha1_range(f, 0, size_of(xbe)) == kXbeSha1;
        std::fclose(f);
        if (!ok) return wrong;
        folder_files(path, s.files, s.size);
        return L"";
    }
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return L"That file can't be read.";
    s.iso = true;
    std::wstring problem;
    if (!iso_files(f, size_of(path), s.files)) {
        problem = L"That file isn't an Xbox disc image. It must be an uncompressed .iso.";
    } else {
        const Piece* xbe = nullptr;
        for (const Piece& p : s.files) {
            s.size += p.size;
            if (lower(p.rel) == L"default.xbe") xbe = &p;
        }
        if (!xbe) problem = L"That disc image has no default.xbe.";
        else if (sha1_range(f, xbe->offset, xbe->size) != kXbeSha1) problem = wrong;
    }
    std::fclose(f);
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

enum { ID_ISO = 101, ID_FOLDER, ID_ADD_DLC, ID_CLEAR_DLC, ID_INSTALL,
       WM_SOURCE_CHECKED = WM_APP + 1, WM_DLC_CHECKED, WM_PROGRESS, WM_FINISHED };

HWND g_win, g_source_box, g_source_status, g_dlc_box, g_dlc_status, g_install, g_bar, g_status;
HWND g_iso_btn, g_folder_btn, g_add_btn, g_clear_btn;
HFONT g_font;
fs::path g_home;                                // the folder holding the program
Source g_source;
std::vector<fs::path> g_dlc_folders;
std::map<uint32_t, fs::path> g_packs;
bool g_source_ok = false, g_source_checking = false, g_dlc_checking = false, g_copying = false, g_done = false;
std::atomic<bool> g_cancel{false};
int g_source_check = 0, g_dlc_check = 0;        // only the newest check's answer counts

struct Checked { int id; Source source; std::wstring problem; std::map<uint32_t, fs::path> packs; size_t files = 0; };

void update_controls() {
    EnableWindow(g_install, g_source_ok && !g_source_checking && !g_dlc_checking && !g_copying);
    for (HWND h : {g_iso_btn, g_folder_btn, g_add_btn, g_clear_btn}) EnableWindow(h, !g_copying);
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
void copy_everything(Source source, std::map<uint32_t, fs::path> packs) {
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
    const Piece* xbe = nullptr;
    for (const Piece& p : source.files) {
        if (lower(p.rel) == L"default.xbe") { xbe = &p; continue; }
        jobs.push_back({source.iso ? source.path : source.path / p.rel, p.offset, p.size, g_home / L"data" / p.rel});
    }
    if (xbe) jobs.push_back({source.iso ? source.path : source.path / xbe->rel, xbe->offset, xbe->size, g_home / L"data" / L"default.xbe"});
    for (const Job& j : jobs) need += j.size;

    auto finish = [](const wchar_t* problem) {
        g_done = problem == nullptr;
        if (problem && *problem) hle_log("[import] %ls", problem);
        if (g_win) PostMessageW(g_win, WM_FINISHED, problem == nullptr, (LPARAM)problem);
    };
    std::error_code ec;
    fs::create_directories(g_home / L"data", ec);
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
    std::vector<uint8_t> buf(1 << 20);
    uint64_t done = 0;
    FILE* image = source.iso ? _wfopen(source.path.c_str(), L"rb") : nullptr;
    bool ok = !source.iso || image;
    DWORD shown = 0;
    for (size_t i = 0; ok && i < jobs.size(); i++) {
        const Job& j = jobs[i];
        FILE* in = image && j.from == source.path ? image : _wfopen(j.from.c_str(), L"rb");
        ok = in && copy_piece(in, j.offset, j.size, j.to, buf, done);
        if (in && in != image) std::fclose(in);
        if (!ok) hle_log("[import] failed on file %zu of %zu", i + 1, jobs.size());
        const DWORD now = GetTickCount();
        if (g_win && (now - shown > 100 || i + 1 == jobs.size())) {
            shown = now;
            PostMessageW(g_win, WM_PROGRESS, (WPARAM)(need ? done * 1000 / need : 1000), 0);
        }
    }
    if (image) std::fclose(image);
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

void build_ui() {
    const DWORD tab = WS_TABSTOP;
    add(L"STATIC", L"This download holds none of the game's files. To play, it needs your own copy of the game, "
        L"which is copied into this program's folder.", 0, 16, 14, 610, 36);
    add(L"STATIC", L"Your copy of the game (USA Xbox disc):", 0, 16, 60, 400, 20);
    g_source_box = add(L"EDIT", L"", ES_READONLY | ES_AUTOHSCROLL, 16, 82, 610, 24, 0, WS_EX_CLIENTEDGE);
    g_iso_btn = add(L"BUTTON", L"Choose disc image (.iso)...", tab, 16, 114, 200, 30, ID_ISO);
    g_folder_btn = add(L"BUTTON", L"Choose extracted folder...", tab, 226, 114, 200, 30, ID_FOLDER);
    g_source_status = add(L"STATIC", L"", 0, 16, 150, 610, 20);

    add(L"STATIC", L"Downloadable content folders (optional):", 0, 16, 180, 400, 20);
    g_dlc_box = add(L"LISTBOX", L"", WS_VSCROLL | LBS_NOSEL, 16, 202, 610, 62, 0, WS_EX_CLIENTEDGE);
    g_add_btn = add(L"BUTTON", L"Add DLC folder...", tab, 16, 270, 200, 30, ID_ADD_DLC);
    g_clear_btn = add(L"BUTTON", L"Clear list", tab, 226, 270, 120, 30, ID_CLEAR_DLC);
    g_dlc_status = add(L"STATIC", L"", 0, 16, 306, 610, 36);

    add(L"STATIC", L"The game is copied to:", 0, 16, 348, 400, 20);
    add(L"EDIT", g_home.c_str(), ES_READONLY | ES_AUTOHSCROLL, 16, 370, 610, 24, 0, WS_EX_CLIENTEDGE);
    g_status = add(L"STATIC", L"", 0, 16, 406, 610, 36);
    g_bar = add(PROGRESS_CLASSW, L"", PBS_SMOOTH, 16, 446, 480, 24);
    SendMessageW(g_bar, PBM_SETRANGE32, 0, 1000);
    g_install = add(L"BUTTON", L"Install", tab | BS_DEFPUSHBUTTON, 506, 441, 120, 34, ID_INSTALL);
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
        case ID_ADD_DLC: {
            std::wstring p = pick_folder(L"Choose a DLC folder, or the folder that holds several");
            if (!p.empty()) { g_dlc_folders.push_back(p); check_dlc(); }
            break;
        }
        case ID_CLEAR_DLC: g_dlc_folders.clear(); check_dlc(); break;
        case ID_INSTALL:
            g_copying = true;
            g_cancel = false;
            update_controls();
            SendMessageW(g_bar, PBM_SETPOS, 0, 0);
            SetWindowTextW(g_status, L"Copying the game files. This takes a few minutes.");
            std::thread(copy_everything, g_source, g_packs).detach();
            break;
        }
        return 0;
    case WM_CTLCOLORSTATIC: {
        HWND c = (HWND)lp;
        if (c != g_source_status && c != g_dlc_status) break;
        wchar_t text[16] = L"";
        GetWindowTextW(c, text, 16);
        const bool ok = c == g_source_status ? g_source_ok : !g_packs.empty();
        const bool checking = !wcsncmp(text, L"Checking", 8);
        SetTextColor((HDC)wp, checking ? RGB(90, 90, 90) : ok ? RGB(0, 120, 0) : RGB(190, 0, 0));
        SetBkMode((HDC)wp, TRANSPARENT);
        return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
    }
    case WM_SOURCE_CHECKED: {
        auto* r = (Checked*)lp;
        if (r->id == g_source_check) {
            g_source_ok = r->problem.empty();
            wchar_t good[96];
            std::swprintf(good, 96, L"Good: this is the USA Xbox release (%.1f GB).", (double)r->source.size / (1 << 30));
            SetWindowTextW(g_source_status, g_source_ok ? good : r->problem.c_str());
            if (g_source_ok) g_source = std::move(r->source);
            g_source_checking = false;
            InvalidateRect(g_source_status, nullptr, TRUE);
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
    hle_log("[import] no game files yet: starting setup");
    if (!from.empty()) {                        // --import: no questions and no window
        Source source;
        const std::wstring problem = inspect_source(fs::path(from), source);
        if (!problem.empty()) {
            hle_log("[import] %ls", problem.c_str());
            return false;
        }
        std::map<uint32_t, fs::path> packs;
        copy_everything(source, packs);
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
    RECT r{0, 0, 642, 490};
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&r, style, FALSE);
    g_win = CreateWindowExW(0, wc.lpszClassName, kTitle, style, CW_USEDEFAULT, CW_USEDEFAULT,
                            r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    if (!g_win) return false;
    build_ui();
    ShowWindow(g_win, SW_SHOW);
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
