/* Game-profile resolver — see profile.h. Pure C, no PS5 headers; deterministic and host-tested. */
#include "profile.h"

#include <string.h>

/* ---- signature matching -------------------------------------------------------------------------- */

/* hex digit value, or -1 if `c` is not one */
static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int shvi_sig_parse(const char *pat, uint8_t *bytes, uint8_t *mask, int max) {
    if (!pat || !bytes || !mask || max <= 0) return -1;
    int n = 0;
    const char *p = pat;
    while (*p) {
        /* skip separators */
        if (*p == ' ' || *p == '\t') { ++p; continue; }
        if (n >= max) return -1;
        if (*p == '?') {
            bytes[n] = 0;
            mask[n] = 0;
            ++n;
            ++p;
            if (*p == '?') ++p; /* accept "?" or "??" */
            continue;
        }
        int hi = hexval(p[0]);
        if (hi < 0) return -1;
        int lo = hexval(p[1]);
        if (lo < 0) return -1; /* a single hex nibble is malformed; bytes are "xx" */
        bytes[n] = (uint8_t)((hi << 4) | lo);
        mask[n] = 0xFF;
        ++n;
        p += 2;
    }
    return n ? n : -1;
}

long shvi_sig_find(const uint8_t *buf, size_t len, const uint8_t *bytes, const uint8_t *mask, int n) {
    if (!buf || !bytes || !mask || n <= 0 || (size_t)n > len) return -1;
    size_t last = len - (size_t)n;
    for (size_t i = 0; i <= last; ++i) {
        int j = 0;
        for (; j < n; ++j) {
            if (mask[j] && buf[i + (size_t)j] != bytes[j]) break;
        }
        if (j == n) return (long)i;
    }
    return -1;
}

long shvi_sig_scan(const uint8_t *buf, size_t len, const char *pat) {
    uint8_t bytes[SHVI_SIG_MAX], mask[SHVI_SIG_MAX];
    int n = shvi_sig_parse(pat, bytes, mask, SHVI_SIG_MAX);
    if (n < 0) return -2;
    return shvi_sig_find(buf, len, bytes, mask, n);
}

/* ---- profile fill -------------------------------------------------------------------------------- */

/* game_base + rva, but keep an unresolved RVA (0) as a 0 field rather than "base". */
static uintptr_t at(uint64_t game_base, uint64_t rva) {
    return rva ? (uintptr_t)(game_base + rva) : 0;
}

void shvi_profile_fill(shvi_ps5_game_profile *p, uint64_t game_base) {
    if (!p) return;
    memset(p, 0, sizeof(*p));
    p->abi = SHVI_PS5_PROFILE_ABI;
    p->build = SHVI_PS5_BUILD_SUBSTORY;

    p->gfx_create_object = at(game_base, SHVI_PS5_RVA_GFX_CREATE_OBJECT);
    p->gfx_set_member = at(game_base, SHVI_PS5_RVA_GFX_SET_MEMBER);
    p->gfx_get_member = at(game_base, SHVI_PS5_RVA_GFX_GET_MEMBER);
    p->gfx_invoke = at(game_base, SHVI_PS5_RVA_GFX_INVOKE);
    p->hud_movie_root = at(game_base, SHVI_PS5_RVA_HUD_MOVIE_ROOT);
    p->txd_store = at(game_base, SHVI_PS5_RVA_TXD_STORE);

    p->native_disable_control = at(game_base, SHVI_PS5_RVA_DISABLE_CONTROL);
    p->native_play_sound = at(game_base, SHVI_PS5_RVA_PLAY_SOUND);

    p->hud_manager_ptr = at(game_base, SHVI_PS5_RVA_HUD_MANAGER_PTR);
    p->hud_help = at(game_base, SHVI_PS5_RVA_HUD_HELP);
    p->hud_feed = at(game_base, SHVI_PS5_RVA_HUD_FEED);
    p->hud_big_message = at(game_base, SHVI_PS5_RVA_HUD_BIG_MESSAGE);

    p->frame_count = at(game_base, SHVI_PS5_RVA_FRAME_COUNT);

    p->pad_got_slot = at(game_base, SHVI_PS5_RVA_PAD_GOT_SLOT);
    /* tick_callsite / tick_return / flip_hook_slot are resolved by a later scan (0 for now). */

    p->flip_buffer_table = at(game_base, SHVI_PS5_RVA_FLIP_BUFFER_TABLE);
    p->flip_buffer_count = at(game_base, SHVI_PS5_RVA_FLIP_BUFFER_COUNT);
    p->flip_current_index = at(game_base, SHVI_PS5_RVA_FLIP_CURRENT_INDEX);
    p->flip_dims = at(game_base, SHVI_PS5_RVA_FLIP_DIMS);
}

int shvi_profile_resolve_tick(shvi_ps5_game_profile *p, uint64_t game_base, shvi_reader rd, void *ctx) {
    uint64_t cs = 0, ret = 0, callee = 0;
    int rc;
    if (!p || !rd) return -3;
    rc = shvi_profile_find_callsite(game_base + SHVI_PS5_RVA_TICK_ANCHOR, SHVI_PS5_TICK_ANCHOR_WIN,
                                    game_base + SHVI_PS5_RVA_TICK_EXPECTED_CALLEE, rd, ctx, &cs, &ret,
                                    &callee);
    if (rc != 0) return rc;
    p->tick_callsite = (uintptr_t)cs;
    p->tick_return = (uintptr_t)ret;
    return 0;
}

unsigned shvi_profile_ready(const shvi_ps5_game_profile *p) {
    unsigned f = 0;
    if (!p) return 0;
    if (p->gfx_create_object && p->gfx_set_member && p->gfx_get_member && p->gfx_invoke && p->hud_movie_root)
        f |= SHVI_PROF_DRAW;
    if (p->pad_got_slot && p->native_disable_control) f |= SHVI_PROF_PAD;
    if (p->tick_callsite && p->tick_return) f |= SHVI_PROF_TICK;
    if (p->hud_manager_ptr && (p->hud_help || p->hud_feed || p->hud_big_message)) f |= SHVI_PROF_NOTIFY;
    return f;
}

int shvi_profile_check(const shvi_ps5_game_profile *p, uint32_t expect_build) {
    if (!p || p->abi != SHVI_PS5_PROFILE_ABI) return -1;
    if (p->build && expect_build && p->build != expect_build) return -2;
    return 0;
}

/* ---- build verification -------------------------------------------------------------------------- */

/* The canonical "did the game move under us?" set: the expected first bytes at every hardcoded RVA the
 * profile relies on. A function prologue (16+ bytes incl. a RIP displacement left wild) is distinctive
 * enough to catch a build change without a full re-scan. Keep in sync with game_profile.h. */
static const shvi_sig_check k_default_checks[] = {
    /* PLAYER_PED_ID — the tick anchor. push rbp; mov rbp,rsp; push r15/r14; push rbx; sub rsp,18;
     * mov r15,[rip+disp]; mov rbx,rdi; mov rax,[r15]. */
    {"PLAYER_PED_ID (tick anchor)", SHVI_PS5_RVA_TICK_ANCHOR,
     "55 48 89 E5 41 57 41 56 53 48 83 EC 18 4C 8B 3D ?? ?? ?? ?? 48 89 FB 49 8B 07"},
    /* DISABLE_CONTROL_ACTION handler. */
    {"DISABLE_CONTROL_ACTION", SHVI_PS5_RVA_DISABLE_CONTROL,
     "55 48 89 E5 41 57 41 56 41 55 41 54 53 48 83 EC 18 48 8B 05"},
    /* GET_FRAME_COUNT — guards the frame-count global RVA (cmp dword [rdi+10h],0; js; movsxd rax,[rip+disp]). */
    {"GET_FRAME_COUNT", 0x6BC4A40ull, "83 7F 10 00 78 0F 48 63 05"},
    /* GFx CreateObject prologue. */
    {"GFx CreateObject", SHVI_PS5_RVA_GFX_CREATE_OBJECT,
     "55 48 89 E5 41 57 41 56 41 55 41 54 53 48 81 EC 78 02 00 00"},
};

const shvi_sig_check *shvi_profile_default_checks(int *n) {
    if (n) *n = (int)(sizeof(k_default_checks) / sizeof(k_default_checks[0]));
    return k_default_checks;
}

int shvi_profile_verify(const shvi_sig_check *checks, int n, uint64_t game_base, shvi_reader rd,
                        void *ctx, int *results) {
    if (!checks || !rd || n <= 0) return 0;
    int matched = 0;
    for (int i = 0; i < n; ++i) {
        int ok = 0;
        uint8_t win[SHVI_SIG_MAX];
        uint8_t bytes[SHVI_SIG_MAX], mask[SHVI_SIG_MAX];
        int m = checks[i].sig ? shvi_sig_parse(checks[i].sig, bytes, mask, SHVI_SIG_MAX) : -1;
        if (m > 0 && checks[i].rva &&
            rd(ctx, game_base + checks[i].rva, win, (size_t)m) == 0) {
            ok = shvi_sig_find(win, (size_t)m, bytes, mask, m) == 0 ? 1 : 0;
        }
        if (results) results[i] = ok;
        matched += ok;
    }
    return matched;
}

/* ---- tick call-site resolution ------------------------------------------------------------------- */

/* little-endian read of a signed 32-bit displacement */
static int32_t rd_i32(const uint8_t *p) {
    return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

int shvi_profile_find_callsite(uint64_t anchor, uint32_t win, uint64_t expected_callee, shvi_reader rd,
                               void *ctx, uint64_t *out_callsite, uint64_t *out_return,
                               uint64_t *out_callee) {
    if (!rd || win < 5 || !out_callsite || !out_return || !out_callee) return -3;
    /* Read the window in one go into a scratch buffer, in bounded chunks. */
    enum { CHUNK = 256 };
    uint8_t buf[CHUNK + 4]; /* +4 so a call's rel32 near a chunk end is fully available */
    uint32_t pos = 0;
    while (pos + 5 <= win) {
        uint32_t want = win - pos;
        if (want > CHUNK + 4) want = CHUNK + 4;
        if (rd(ctx, anchor + pos, buf, want) != 0) return -1;
        uint32_t scan = want >= 5 ? want - 4 : 0; /* leave room for a full E8+rel32 */
        for (uint32_t i = 0; i < scan; ++i) {
            if (buf[i] != 0xE8) continue;
            uint64_t callsite = anchor + pos + i;
            uint64_t ret = callsite + 5;
            uint64_t callee = ret + (uint64_t)(int64_t)rd_i32(&buf[i + 1]);
            if (expected_callee && callee != expected_callee) continue;
            *out_callsite = callsite;
            *out_return = ret;
            *out_callee = callee;
            return 0;
        }
        if (want < CHUNK + 4) break; /* consumed the tail */
        pos += CHUNK;                /* overlap by 4 so a call spanning the boundary is not missed */
    }
    return -2;
}

/* ---- control page -------------------------------------------------------------------------------- */

void shvi_control_page_init(shvi_ps5_control_page *cp, uint64_t image_base, uint64_t runtime_start,
                            uint64_t runtime_frame, uint64_t runtime_pad, uint64_t runtime_draw_scaleform,
                            uint64_t game_base) {
    if (!cp) return;
    memset(cp, 0, sizeof(*cp));
    cp->magic = SHVI_PS5_CTRL_MAGIC;
    cp->image_base = image_base;
    cp->runtime_start = runtime_start;
    cp->runtime_frame = runtime_frame;
    cp->runtime_pad = runtime_pad;
    cp->runtime_draw_scaleform = runtime_draw_scaleform;
    shvi_profile_fill(&cp->profile, game_base);
}
