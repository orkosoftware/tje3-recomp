// Optional changes to the game's rules, all off by default (the Settings menu turns them on).
#include <cstdlib>
#include <cstring>

#include "../guest.h"
#include "../settings.h"
#include "../language.h"

namespace tje {

namespace {

GuestFn g_boogeyman_message;

// Boogeyman message handler (this in ecx, message in edx, three stack arguments).
// In the original, message 0x72 fires 20-45 s after a boogeyman hides: it moves
// next to a player, loses its conversion and attacks. With the option on, one
// that was converted stays hidden; unconverted ones behave as usual.
void boogeyman_message(Cpu* c) {
    const uint32_t self = c->ecx;
    if (c->edx == 0x72 && (R32(self + 0x214) & 0x100) && setting_bool("boogeymen_stay_converted")) {
        W32(self + 0x4a0, 0xffffffff);      // the same timers the original handler stops
        W32(self + 0x34c, 0xffffffff);
        hle_log("[gameplay] converted boogeyman %08x stays gone", self);
        RET(c, 1, 3);
        return;
    }
    g_boogeyman_message(c);
}

// The ghost cow ("Bull Ghost") comes back the same way, through its own handler, and has its own option.
GuestFn g_ghost_message;
void ghost_message(Cpu* c) {
    const uint32_t self = c->ecx;
    if (c->edx == 0x72 && (R32(self + 0x214) & 0x100) && setting_bool("ghost_cows_stay_converted")) {
        W32(self + 0x4a0, 0xffffffff);
        W32(self + 0x34c, 0xffffffff);
        hle_log("[gameplay] converted ghost cow %08x stays gone", self);
        RET(c, 1, 3);
        return;
    }
    g_ghost_message(c);
}

// ---------------------------------------------------------------- extra vibration
// The original only shakes the controller for a few things (rocket skates, a nearby
// stomp, the sixth sense). These add it to losing health and losing a life,
// through the game's own rumble effects, so its Vibration option,
// its pause and its two-player routing all still apply.

GuestFn g_death_state;

// The game's "start a rumble effect": player in ecx, motors in edx, then left and
// right strength, a repeat count, a fade kind and the length in seconds.
void rumble(Cpu* c, uint32_t player, float left, float right, float seconds) {
    if (player > 3) return;
    static const GuestFn start = lookup(0x42f50);
    const Cpu saved = *c;
    uint32_t args[6] = {0, 0, 0, 1, 0, 0};
    std::memcpy(&args[1], &left, 4);
    std::memcpy(&args[2], &right, 4);
    std::memcpy(&args[5], &seconds, 4);
    c->ecx = player;
    c->edx = 3;
    c->esp -= sizeof args;
    for (int i = 0; i < 6; i++) W32(c->esp + 4 * i, args[i]);
    start(c);
    *c = saved;
}

// A player's "lost a life" state (this in ecx, the player in edx, then 1 on entering it).
void death_state(Cpu* c) {
    const uint32_t player = c->edx;
    if (R32(c->esp + 4) && player && (R32(player + 0x74) & 1)) {
        hle_log("[gameplay] player %u lost a life", R32(player + 0x1c0) + 1);
        rumble(c, R32(player + 0x1c0), 1.0f, 1.0f, 1.2f);
    }
    g_death_state(c);
}

// The most health a player can have: the game's own figure, which adds to the amount for
// the player's rank whatever the character has gained.
float full_life(Cpu* c, uint32_t player) {
    static const GuestFn most = lookup(0x75770);
    const Cpu saved = *c;
    c->ecx = player;
    c->edx = 1;
    c->esp -= 4;
    W32(c->esp, 0);
    most(c);
    const float v = (float)c->st[c->ftop];
    *c = saved;
    return v >= 100.0f && v <= 400.0f ? v : 100.0f;
}

float g_life[4] = {-1, -1, -1, -1};
int g_lives[4] = {-1, -1, -1, -1};
int g_down[4] = {};                 // frames in a row without health: a few seconds is a lost life, longer is no game

}  // namespace

// Once a frame, from the game's controller read.
void gameplay_frame(Cpu* c) {
    const uint32_t stats = R32(0x23c81c);
    if (!stats) return;
    for (uint32_t p = 0; p < 4; p++) {
        if (R32(0x1ce2b0 + 4 * p) > 3) { g_life[p] = -1; g_lives[p] = -1; g_down[p] = 0; continue; }    // nobody plays this one
        const uint32_t stat = stats + p * 0x5c + (R8(stats + 0x21a) ? 0xbc : 4);
        float life;
        std::memcpy(&life, gptr(stat + 0x14), 4);
        const float lost = g_life[p] - life;
        if (g_life[p] > 0 && lost >= 1.0f && life > 0) {
            const float strength = lost >= 30 ? 1.0f : 0.45f + lost / 55.0f;
            rumble(c, p, strength, strength, 0.25f);
        }
        if (life <= 0) {
            if (g_down[p] < 100000) g_down[p]++;
            if (g_down[p] > 600) g_lives[p] = -1;
            g_life[p] = life;
            continue;
        }
        g_down[p] = 0;
        // Cheats. Health: back to full whenever it is below that, through the game's own
        // "set health", which also tells the display. Lives: the count never goes down, and never sits at zero, where
        // the next loss would end the game before this runs again.
        if (setting_bool("cheat_infinite_health")) {
            const float full = full_life(c, p);
            if (g_lives[p] < 0) hle_log("[gameplay] player %u: full health is %.0f", p + 1, full);
            if (life < full) {
                static const GuestFn set_life = lookup(0x77d30);
                const Cpu saved = *c;
                uint32_t bits;
                std::memcpy(&bits, &full, 4);
                c->ecx = p;
                c->edx = 0;
                c->esp -= 8;
                W32(c->esp, 0);
                W32(c->esp + 4, bits);
                set_life(c);
                *c = saved;
                std::memcpy(&life, gptr(stat + 0x14), 4);
            }
        }
        int lives = (int8_t)R8(stat + 6);
        if (g_lives[p] < 0) {
            hle_log("[gameplay] player %u: health %.0f, lives %d, rank %d", p + 1, life, lives, (int8_t)R8(stat + 7));
        }
        if (g_lives[p] >= 0 && setting_bool("cheat_infinite_lives")) {
            const int keep = g_lives[p] > 1 ? g_lives[p] : 1;
            if (lives < keep) {
                hle_log("[gameplay] cheat: player %u keeps %d lives (was %d)", p + 1, keep, lives);
                lives = keep;
                *gptr(stat + 6) = (char)lives;
            }
        }
        g_life[p] = life;
        g_lives[p] = lives;
    }
}

// Working out where a model's bones are (model in ecx, the animation's pose in edx, where to put
// the matrices and the model's own place on the stack); every drawing of a skinned model, in play
// and in the scenes that introduce a level, comes through here. On Rabbit Lake's singers the
// animation has nothing for the last bone, so its matrix is made from leftover memory: the corners
// of the model that hang on it land anywhere, and big flat shapes in the fog's colour flash across
// the screen. A matrix that cannot be a bone's (its last row is not 0 0 0 1, or it holds numbers no
// model has) is replaced by one that puts those corners at the bone's joint on its parent, where
// they take up no room.
void wrap_0003ec10(Cpu* c) {
    static const GuestFn build = lookup(0x3ec10);
    const uint32_t mesh = c->ecx, pal = A(c, 0), n = R32(mesh + 0x1c), bones = R32(mesh + 0x20);
    build(c);
    if (n >= 1 && n <= 64 && bones && pal) {
        int parent[64], order[64], count = 0;
        bool reached[64] = {};
        uint32_t stack[64];
        int top = 0;
        parent[0] = -1;
        stack[top++] = 0;
        while (top > 0 && count < 64) {
            const uint32_t i = stack[--top];
            if (i >= n || reached[i]) continue;
            reached[i] = true;
            order[count++] = (int)i;
            const uint32_t sibling = R32(bones + i * 24 + 4), child = R32(bones + i * 24 + 8);
            if (sibling < n && !reached[sibling] && top < 63) parent[sibling] = parent[i], stack[top++] = sibling;
            if (child < n && !reached[child] && top < 63) parent[child] = (int)i, stack[top++] = child;
        }
        static uint32_t told[8];
        static int ntold = 0;
        for (int o = 0; o < count; o++) {
            const uint32_t i = (uint32_t)order[o], slot = pal + (n - 1 - i) * 64;
            float m[16];
            std::memcpy(m, g_mem + slot, 64);
            bool bad = false;
            for (int k = 0; k < 16; k++) bad |= (R32(slot + 4 * k) & 0x7f800000) == 0x7f800000;
            for (int k = 0; k < 12 && !bad; k++) bad = (k & 3) != 3 && !(m[k] > -100.0f && m[k] < 100.0f);
            if (!bad)
                bad = !(m[12] > -1e-3f && m[12] < 1e-3f && m[13] > -1e-3f && m[13] < 1e-3f && m[14] > -1e-3f && m[14] < 1e-3f &&
                        m[15] > 0.999f && m[15] < 1.001f);
            if (!bad) continue;
            bool known = false;
            for (int k = 0; k < ntold; k++) known |= told[k] == mesh + i;
            if (!known && ntold < 8) {
                told[ntold++] = mesh + i;
                hle_log("[gameplay] model %08x: bone %u of %u has no usable matrix (parent %d); folded onto its joint", mesh, i, n,
                        parent[i]);
            }
            float t[3] = {0, 0, 0};
            if (parent[i] >= 0) {
                float pm[16], off[3];
                std::memcpy(pm, g_mem + pal + (n - 1 - (uint32_t)parent[i]) * 64, 64);
                std::memcpy(off, g_mem + bones + i * 24 + 0xc, 12);
                for (int r = 0; r < 3; r++) t[r] = pm[r * 4] * off[0] + pm[r * 4 + 1] * off[1] + pm[r * 4 + 2] * off[2] + pm[r * 4 + 3];
            }
            const float out[16] = {0, 0, 0, t[0], 0, 0, 0, t[1], 0, 0, 0, t[2], 0, 0, 0, 1};
            std::memcpy(g_mem + slot, out, 64);
        }
    }
}

// A loading screen's movie is about to play (its name and options on the stack; the new state comes
// back in eax). With option 1 the game shows "Loading..." while it loads, then the screen's own
// text, and stays until the movie ends or Start is pressed. Without it the screen goes as soon as
// loading is done, which on a console took long enough to see the movie and here cuts it off after
// a moment. So every loading screen gets option 1, with "Press Start to Continue" as its text.
void wrap_00013f60(Cpu* c) {
    static const GuestFn create = lookup(0x13f60);
    create(c);
    {   // one line a loading screen: how full the console's memory is, to tell a slow leak from a full house
        uint32_t used, free_bytes, largest, pieces;
        guest_contiguous_stats(&used, &free_bytes, &largest, &pieces);
        hle_log("[mem] at loading screen: %u KB in use, %u KB free in %u pieces, the largest %u KB", used >> 10, free_bytes >> 10,
                pieces, largest >> 10);
    }
    const uint32_t s = c->eax;
    if (!s || !setting_bool("loading_screens_full")) return;
    const uint32_t options = R32(s + 0x2c);
    if (options & 1) {                                  // already stays: only make sure it has a text
        if (!g_mem[s + 0x130]) std::snprintf((char*)g_mem + s + 0x130, 64, "%s", tr("Press Start to Continue"));
        return;
    }
    // A screen that used to go by itself shows its one text the whole time, and for most that text
    // is a "Loading" of its own, which would stay up after loading is done. With option 1 the game
    // shows its own "Loading..." while it loads and this text after, so the text becomes the prompt.
    hle_log("[gameplay] loading screen '%s' plays to its end or until Start (its text was '%s')", (const char*)g_mem + s + 0x30,
            (const char*)g_mem + s + 0x130);
    W32(s + 0x2c, options | 1);
    std::snprintf((char*)g_mem + s + 0x130, 64, "%s", tr("Press Start to Continue"));
}

// "No Risky Presents" cheat. A risky present is an ordinary one with a mark on it (0x100 in the
// word after its kind); the game lists marked and unmarked presents of one kind apart. With the
// cheat on a present is never given the mark (0x77b80 adds a present: player in ecx, kind in edx,
// the marks first on the stack), and any marked present found when the game starts down a
// player's list (0x753f0: player in ecx, the first present comes back) loses it, so it joins the
// ordinary ones of its kind. That change stays when the cheat is turned off again.
void wrap_00077b80(Cpu* c) {
    static const GuestFn add = lookup(0x77b80);
    if (c->edx <= 0x42 && (A(c, 0) & 0x100) && setting_bool("cheat_no_risky_presents")) W32(c->esp + 4, A(c, 0) & ~0x100u);
    add(c);
}
void wrap_000753f0(Cpu* c) {
    static const GuestFn first = lookup(0x753f0);
    first(c);
    if (!c->eax || !setting_bool("cheat_no_risky_presents")) return;
    int left = 4096;
    for (uint32_t item = c->eax; item && R32(item) && left-- > 0; item = R32(item))
        if (R32(item + 8) <= 0x42 && (R32(item + 0xc) & 0x100)) W32(item + 0xc, R32(item + 0xc) & ~0x100u);
}

// Takes a present out of a player's collection (player in ecx, the present in edx). With the cheat
// on, the present stays when the player opens it: from the presents menu (0x65b20) or from the quick
// list in play (0x6c7d0). Everything else takes it as in the original game: a present that turns
// into another one when opened (0x6c4d0, or there would be two), selling, dropping, trading with an Earthling, an Earthling
// stealing or opening one, and the game moving presents between collections. Keys and the things
// missions ask for (kinds above 0x42) are never kept.
void wrap_000753c0(Cpu* c) {
    static const GuestFn remove = lookup(0x753c0);
    const uint32_t from = R32(c->esp), kind = c->edx ? R32(c->edx + 8) : 0xffffffff;
    const bool opened = from == 0x65c24 || from == 0x65c8e || from == 0x6c859 || from == 0x6c8f4 || from == 0x6c9a5;
    if (opened && kind <= 0x42 && setting_bool("cheat_infinite_presents")) {
        RET(c, 1, 0);
        return;
    }
    remove(c);
}

// The cheats below sit on the game's own "how many" and "set to" functions (player in ecx, the
// new amount in edx), so the counts on screen, the shops and the save all agree: with a cheat
// on, the game is told the most it allows and its changes are dropped; the saved count is untouched.
uint32_t player_stat(uint32_t player) {
    const uint32_t stats = R32(0x23c81c);
    return stats + player * 0x5c + (R8(stats + 0x21a) ? 0xbc : 4);
}

bool shared_wallet() {
    const uint32_t stats = R32(0x23c81c);
    return R8(stats + 0x219) && !R8(stats + 0x21a);
}

// Funkify Notes: the game keeps up to 999 a player.
void wrap_000744c0(Cpu* c) {            // how many Funkify Notes
    static const GuestFn get = lookup(0x744c0);
    if (setting_bool("cheat_infinite_notes")) { RET(c, 999, 0); return; }
    get(c);
}
void wrap_00075800(Cpu* c) {            // set Funkify Notes
    static const GuestFn set = lookup(0x75800);
    if (setting_bool("cheat_infinite_notes")) { RET(c, 0, 0); return; }
    set(c);
}

// Bucks. The game keeps a player's bucks in one byte and stops at 99 (198 in a shared wallet,
// which is a wider number). With "bucks_limit" at 999 the part above 99 is kept here, and the
// file code stores it beside the game's own save file, which has no room for it (kernel.cpp);
// a shared wallet holds it all itself.
int g_bucks_over[4] = {};
void bucks_over_get(int v[4]) { std::memcpy(v, g_bucks_over, sizeof g_bucks_over); }
void bucks_over_set(const int v[4]) {
    for (int i = 0; i < 4; i++) g_bucks_over[i] = v[i] < 0 ? 0 : v[i] > 900 ? 900 : v[i];
}

int bucks_now(uint32_t player) {
    const uint32_t stats = R32(0x23c81c);
    if (shared_wallet()) { int16_t v; std::memcpy(&v, gptr(stats + 0x176), 2); return v; }
    const int v = (int8_t)R8(player_stat(player) + 4);
    return v >= 99 && setting_int("bucks_limit") > 99 ? v + g_bucks_over[player] : v;
}

uint32_t guest_call(Cpu* c, uint32_t fn, uint32_t ecx, uint32_t edx, const uint32_t* arg = nullptr) {
    const Cpu saved = *c;
    c->ecx = ecx;
    c->edx = edx;
    if (arg) { c->esp -= 4; W32(c->esp, *arg); }
    c->esp -= 4;
    W32(c->esp, 0);
    lookup(fn)(c);
    const uint32_t r = c->eax;
    *c = saved;
    return r;
}

void wrap_00074520(Cpu* c) {            // how many bucks
    static const GuestFn get = lookup(0x74520);
    if (c->ecx >= 4 || !R32(0x23c81c)) { get(c); return; }
    const bool more = setting_int("bucks_limit") > 99;
    // The toll asks for a twentieth of what the player carries and never less than 4, which
    // is always 4 in the original; it is shown no more than the original's most, to stay 4.
    const bool toll = R32(c->esp) == 0xc75f6;
    if (setting_bool("cheat_infinite_money")) { RET(c, more && !toll ? 999 : 99, 0); return; }
    if (!more) { get(c); return; }
    int v = bucks_now(c->ecx);
    if (toll && v > 99) v = 99;
    RET(c, (uint32_t)v, 0);
}
void wrap_000758e0(Cpu* c) {            // set bucks
    static const GuestFn set = lookup(0x758e0);
    if (setting_bool("cheat_infinite_money")) { RET(c, 0, 0); return; }
    const uint32_t player = c->ecx;
    if (player >= 4 || !R32(0x23c81c)) { set(c); return; }
    if (setting_int("bucks_limit") <= 99) { g_bucks_over[player] = 0; set(c); return; }
    const bool shared = shared_wallet();
    const int before = bucks_now(player);
    int want = (int32_t)c->edx;
    const int most = shared ? 1998 : 999;
    want = want < 0 ? 0 : want > most ? most : want;
    if (shared) {
        const int16_t v = (int16_t)want;
        std::memcpy(gptr(R32(0x23c81c) + 0x176), &v, 2);
    } else {
        const int low = want > 99 ? 99 : want;
        *gptr(player_stat(player) + 4) = (char)low;
        g_bucks_over[player] = want - low;
    }
    // Spending is announced the way the game does it, which is what moves the counter on screen.
    if (want < before) {
        const uint32_t spent = (uint32_t)(want - before);
        const uint32_t who = guest_call(c, 0x85660, player, 0);
        if (who) {
            if (shared) {
                const uint32_t other = guest_call(c, 0x85640, who, 0);
                if (other) guest_call(c, 0xd5940, 0x8d, R32(other + 0xc), &spent);
            }
            guest_call(c, 0xd5940, 0x8d, R32(who + 0xc), &spent);
        }
    }
    RET(c, 0, 0);
}
// Set health (player in ecx, the amount on the stack): a drop is ignored.
void wrap_00077d30(Cpu* c) {
    static const GuestFn set = lookup(0x77d30);
    if (c->ecx < 4 && R32(0x23c81c) && setting_bool("cheat_infinite_health")) {
        float now, want;
        std::memcpy(&now, gptr(player_stat(c->ecx) + 0x14), 4);
        std::memcpy(&want, gptr(c->esp + 4), 4);
        if (want < now) {
            // The hit is still felt: the controller shakes as it would have for the health lost.
            const float lost = now - want;
            if (lost >= 1.0f && want > 0) {
                const float strength = lost >= 30 ? 1.0f : 0.45f + lost / 55.0f;
                rumble(c, c->ecx, strength, strength, 0.25f);
            }
            RET(c, 0, 1);
            return;
        }
    }
    set(c);
}
// Set lives: a drop is ignored.
void wrap_00075a70(Cpu* c) {
    static const GuestFn set = lookup(0x75a70);
    if (c->ecx < 4 && R32(0x23c81c) && setting_bool("cheat_infinite_lives") && !R8(R32(0x23c81c) + 0x219) &&
        (int32_t)c->edx < (int8_t)R8(player_stat(c->ecx) + 6)) {
        RET(c, 0, 0);
        return;
    }
    set(c);
}

// Is this kind of present identified (kind in ecx)? Kind 10 is the mystery present itself. The
// option answers yes without touching what the saved game records, so turning it off again
// leaves every present as it really was.
void wrap_000742e0(Cpu* c) {
    static const GuestFn known = lookup(0x742e0);
    if (c->ecx <= 0x42 && c->ecx != 10 && setting_bool("cheat_identify_presents")) { RET(c, 1, 0); return; }
    known(c);
}

// Opening a Mini Randomizer, Randomizer or Mega Randomizer (kinds 0x30 to 0x32, in the message
// in edx), or an Earthling doing the same to the player, arrives here.
static GuestFn g_randomize;
static void randomize(Cpu* c) {
    const uint32_t kind = R32(c->edx + 0x10);
    if (kind >= 0x30 && kind <= 0x32 && setting_bool("cheat_no_randomizing")) {
        hle_log("[gameplay] randomizing of presents skipped (kind %x)", kind);
        RET(c, 0, 0);
        return;
    }
    g_randomize(c);
}

// A player's panel (portrait, health, counters) draws itself here (panel in ecx). The renderer is
// told, so that in widescreen the panel sits at the screen's edge and not where 4:3 would end.
void hud_panel(bool drawing);       // d3d.cpp
static GuestFn g_panel_draw;
static void panel_draw(Cpu* c) {
    hud_panel(true);
    g_panel_draw(c);
    hud_panel(false);
}

void install_gameplay_options() {
    g_boogeyman_message = lookup(0xc7940);
    register_fn(0xc7940, boogeyman_message);
    g_ghost_message = lookup(0xc83d0);
    if (g_ghost_message) register_fn(0xc83d0, ghost_message);
    g_randomize = lookup(0x782a0);
    if (g_randomize) register_fn(0x782a0, randomize);
    g_panel_draw = lookup(0x63ab0);
    if (g_panel_draw) register_fn(0x63ab0, panel_draw);
    g_death_state = lookup(0x14c720);
    register_fn(0x14c720, death_state);
}

}  // namespace tje
