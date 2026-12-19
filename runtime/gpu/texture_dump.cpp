// --dump-textures <folder>: every texture the game draws with is written there once as a
// PNG, named by a fingerprint of its original bytes, so the same texture gets the same
// name on every run. For people making texture packs.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "texture.h"

namespace tje {
void hle_log(const char* fmt, ...);
}

namespace tje::gpu {

namespace {

std::string g_dir;
uint32_t g_written = 0;

uint32_t crc32(const uint8_t* p, size_t n, uint32_t crc = 0) {
    static uint32_t table[256];
    if (!table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
    crc = ~crc;
    while (n--) crc = table[(crc ^ *p++) & 0xff] ^ (crc >> 8);
    return ~crc;
}

void be32(std::vector<uint8_t>& v, uint32_t x) {
    for (int s = 24; s >= 0; s -= 8) v.push_back((uint8_t)(x >> s));
}

void chunk(FILE* f, const char* type, const std::vector<uint8_t>& data) {
    std::vector<uint8_t> head, body(type, type + 4);
    body.insert(body.end(), data.begin(), data.end());
    be32(head, (uint32_t)data.size());
    std::fwrite(head.data(), 1, 4, f);
    std::fwrite(body.data(), 1, body.size(), f);
    head.clear();
    be32(head, crc32(body.data(), body.size()));
    std::fwrite(head.data(), 1, 4, f);
}

// An RGBA picture as a PNG. The pixel data is stored without compression: simple, and any editor reads it.
bool write_png(const std::filesystem::path& path, const uint8_t* rgba, uint32_t w, uint32_t h) {
#ifdef _WIN32
    FILE* f = _wfopen(path.c_str(), L"wb");
#else
    FILE* f = std::fopen(path.c_str(), "wb");
#endif
    if (!f) return false;
    static const uint8_t magic[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    std::fwrite(magic, 1, 8, f);
    std::vector<uint8_t> ihdr;
    be32(ihdr, w);
    be32(ihdr, h);
    ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0});              // 8 bits, RGBA
    chunk(f, "IHDR", ihdr);
    std::vector<uint8_t> raw;
    raw.reserve((size_t)h * (w * 4 + 1));
    for (uint32_t y = 0; y < h; y++) {
        raw.push_back(0);                                   // no filter
        raw.insert(raw.end(), rgba + (size_t)y * w * 4, rgba + (size_t)(y + 1) * w * 4);
    }
    std::vector<uint8_t> z{0x78, 0x01};
    uint32_t a = 1, b = 0;
    for (size_t at = 0; at < raw.size();) {
        const size_t n = std::min<size_t>(65535, raw.size() - at);
        z.push_back(at + n == raw.size());                  // last block?
        z.insert(z.end(), {(uint8_t)n, (uint8_t)(n >> 8), (uint8_t)~n, (uint8_t)(~n >> 8)});
        z.insert(z.end(), raw.begin() + at, raw.begin() + at + n);
        for (size_t i = 0; i < n; i++) {
            a = (a + raw[at + i]) % 65521;
            b = (b + a) % 65521;
        }
        at += n;
    }
    be32(z, b << 16 | a);
    chunk(f, "IDAT", z);
    chunk(f, "IEND", {});
    return std::fclose(f) == 0;
}

}  // namespace

void texture_dump_to(const std::string& dir) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::u8path(dir), ec);
    if (ec) {
        hle_log("[gpu] texture dump: can't make the folder %s", dir.c_str());
        return;
    }
    g_dir = dir;
    hle_log("[gpu] texture dump: every texture drawn is written once to %s", dir.c_str());
}

bool texture_dumping() { return !g_dir.empty(); }

void texture_dump(const TextureRef& t, uint64_t hash, const std::vector<uint8_t>& rgba, const std::vector<DecodedLevel>& levels) {
    if (g_dir.empty()) return;
    for (const DecodedLevel& lv : levels) {
        if (lv.level != 0 || lv.offset + (size_t)lv.width * lv.height * 4 > rgba.size()) continue;      // the full-size picture of each face
        char name[80];
        if (t.cube) std::snprintf(name, sizeof name, "%016llx_%ux%u_face%u.png", (unsigned long long)hash, lv.width, lv.height, lv.face);
        else std::snprintf(name, sizeof name, "%016llx_%ux%u.png", (unsigned long long)hash, lv.width, lv.height);
        const std::filesystem::path path = std::filesystem::u8path(g_dir) / name;
        std::error_code ec;
        if (std::filesystem::exists(path, ec)) continue;
        if (write_png(path, rgba.data() + lv.offset, lv.width, lv.height) && ++g_written % 100 == 0)
            hle_log("[gpu] texture dump: %u textures written", g_written);
    }
}

}  // namespace tje::gpu
