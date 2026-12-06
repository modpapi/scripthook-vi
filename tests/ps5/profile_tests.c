/* Host tests for the game-profile resolver (platforms/ps5/payload/profile.h). No console, no toolchain:
 * signatures, RVA arithmetic and the call-site walk are all deterministic over in-test byte buffers,
 * the detour_tests.c / elfmap_tests.c model. */
#include "profile.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int g_fail;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);        \
            ++g_fail;                                                  \
        }                                                              \
    } while (0)

/* ---- signature matching -------------------------------------------------------------------------- */

static void test_sig_parse(void) {
    uint8_t b[SHVI_SIG_MAX], m[SHVI_SIG_MAX];
    /* plain bytes */
    int n = shvi_sig_parse("48 89 E5", b, m, SHVI_SIG_MAX);
    CHECK(n == 3);
    CHECK(b[0] == 0x48 && b[1] == 0x89 && b[2] == 0xE5);
    CHECK(m[0] == 0xFF && m[1] == 0xFF && m[2] == 0xFF);
    /* wildcards, both "??" and "?", lowercase hex, extra spaces */
    n = shvi_sig_parse("48 8b 05 ?? ?? ? ?? e8", b, m, SHVI_SIG_MAX);
    CHECK(n == 8);
    CHECK(b[0] == 0x48 && b[2] == 0x05 && b[7] == 0xE8);
    CHECK(m[3] == 0 && m[4] == 0 && m[5] == 0 && m[6] == 0);
    CHECK(m[0] == 0xFF && m[7] == 0xFF);
    /* malformed: odd nibble, empty, overflow */
    CHECK(shvi_sig_parse("4", b, m, SHVI_SIG_MAX) == -1);
    CHECK(shvi_sig_parse("4G", b, m, SHVI_SIG_MAX) == -1);
    CHECK(shvi_sig_parse("   ", b, m, SHVI_SIG_MAX) == -1);
    CHECK(shvi_sig_parse("48 89 E5", b, m, 2) == -1);
}

static void test_sig_find(void) {
    const uint8_t hay[] = {0x00, 0x11, 0x48, 0x8B, 0x05, 0x44, 0x33, 0x22, 0x11, 0xE8, 0x90};
    /* exact match in the middle */
    CHECK(shvi_sig_scan(hay, sizeof(hay), "48 8B 05") == 2);
    /* wildcards over the rip-relative disp */
    CHECK(shvi_sig_scan(hay, sizeof(hay), "48 8B 05 ?? ?? ?? ?? E8") == 2);
    /* at the very start and end */
    CHECK(shvi_sig_scan(hay, sizeof(hay), "00 11") == 0);
    CHECK(shvi_sig_scan(hay, sizeof(hay), "E8 90") == 9);
    /* absent */
    CHECK(shvi_sig_scan(hay, sizeof(hay), "DE AD BE EF") == -1);
    /* pattern longer than the buffer */
    CHECK(shvi_sig_find(hay, 2, (const uint8_t *)"\x00\x11\x48", (const uint8_t *)"\xff\xff\xff", 3) == -1);
    /* malformed pattern -> -2 from scan */
    CHECK(shvi_sig_scan(hay, sizeof(hay), "zz") == -2);
}

/* ---- profile fill -------------------------------------------------------------------------------- */

/* The fill no longer turns RVA macros into addresses: every address comes from the game's bytes (the
 * signature set, tests/ps5/resolve_tests.cpp). The fill only starts an empty profile. */
static void test_profile_fill(void) {
    shvi_ps5_game_profile p;
    memset(&p, 0xAB, sizeof p);
    shvi_profile_fill(&p, 0x0000000820000000ull);
    CHECK(p.abi == SHVI_PS5_PROFILE_ABI);
    CHECK(p.build == SHVI_PS5_BUILD_SUBSTORY);
    CHECK(SHVI_PS5_PROFILE_ABI == 11); /* ABI 10 added tls_cur_thread, 11 the GPU overlay */
    CHECK(p.native_disable_control == 0 && p.pad_got_slot == 0 && p.frame_count == 0);
    CHECK(p.script_call == 0 && p.script_store == 0 && p.tls_cur_thread == 0);
    CHECK(p.gfx_create_object == 0 && p.flip_buffer_table == 0 && p.tick_callsite == 0);
    CHECK(p.hud_manager_ptr == 0); /* the former candidate was the __stack_chk_guard slot */
}

static void test_profile_ready_and_check(void) {
    shvi_ps5_game_profile p;
    shvi_profile_fill(&p, 0x10000);
    CHECK(shvi_profile_ready(&p) == 0); /* nothing resolved yet */
    /* PAD needs the slot and the DISABLE_CONTROL_ACTION handler */
    p.pad_got_slot = 0x10000 + 0x100;
    p.native_disable_control = 0x10000 + 0x200;
    CHECK(shvi_profile_ready(&p) & SHVI_PROF_PAD);
    CHECK(!(shvi_profile_ready(&p) & SHVI_PROF_TICK));
    /* once the tick site is filled in, TICK flips on */
    p.tick_callsite = 0x10000 + 0x1234;
    p.tick_return = p.tick_callsite + 5;
    CHECK(shvi_profile_ready(&p) & SHVI_PROF_TICK);
    /* DRAW needs a HUD movie root, which nothing resolves yet */
    CHECK(!(shvi_profile_ready(&p) & SHVI_PROF_DRAW));

    /* ABI / build gate */
    CHECK(shvi_profile_check(&p, 0) == 0);          /* build 0 = don't gate */
    p.build = 1234;
    CHECK(shvi_profile_check(&p, 1234) == 0);       /* matching build */
    CHECK(shvi_profile_check(&p, 9999) == -2);      /* mismatched build */
    p.abi = SHVI_PS5_PROFILE_ABI + 1;
    CHECK(shvi_profile_check(&p, 0) == -1);         /* ABI mismatch */
}

/* ---- reader over a flat buffer (game_base 0 => addr is the offset) -------------------------------- */

typedef struct {
    const uint8_t *buf;
    size_t len;
} membuf;

static int membuf_read(void *ctx, uint64_t addr, void *out, size_t n) {
    membuf *m = (membuf *)ctx;
    if (addr > m->len || n > m->len - addr) return -1;
    memcpy(out, m->buf + addr, n);
    return 0;
}

static void test_find_callsite(void) {
    uint8_t mem[512];
    memset(mem, 0x90, sizeof(mem));
    const uint64_t anchor = 0x40;         /* the reader is 0-based, so plant at these offsets directly */
    /* a `call rel32` at offset 0x50 whose target is 0x100.
     * rel32 = target - (callsite + 5) */
    uint32_t callsite = 0x50;
    int32_t rel = (int32_t)(0x100 - (callsite + 5));
    mem[callsite] = 0xE8;
    memcpy(mem + callsite + 1, &rel, 4);
    /* an earlier decoy call at 0x48 to a different callee (0xC0) */
    uint32_t decoy = 0x48;
    int32_t drel = (int32_t)(0xC0 - (decoy + 5));
    mem[decoy] = 0xE8;
    memcpy(mem + decoy + 1, &drel, 4);
    membuf mb = {mem, sizeof(mem)};

    uint64_t cs = 0, ret = 0, callee = 0;
    /* with no expected callee, the FIRST call (the decoy at 0x48) is taken */
    CHECK(shvi_profile_find_callsite(anchor, 0x100, 0, membuf_read, &mb, &cs, &ret, &callee) == 0);
    CHECK(cs == decoy);
    CHECK(ret == decoy + 5);
    CHECK(callee == 0xC0);
    /* with the expected callee, the decoy is skipped and the real site is found */
    CHECK(shvi_profile_find_callsite(anchor, 0x100, 0x100, membuf_read, &mb, &cs, &ret, &callee) == 0);
    CHECK(cs == callsite);
    CHECK(ret == callsite + 5);
    CHECK(callee == 0x100);
    /* no matching callee in the window -> -2 */
    CHECK(shvi_profile_find_callsite(anchor, 0x100, 0xDEAD, membuf_read, &mb, &cs, &ret, &callee) == -2);
    /* bad args: null reader, a window too small for even one call, null outs */
    CHECK(shvi_profile_find_callsite(anchor, 0x100, 0, NULL, &mb, &cs, &ret, &callee) == -3);
    CHECK(shvi_profile_find_callsite(anchor, 4, 0, membuf_read, &mb, &cs, &ret, &callee) == -3);
    CHECK(shvi_profile_find_callsite(anchor, 0x100, 0, membuf_read, &mb, NULL, &ret, &callee) == -3);
}

/* a call that straddles a 256-byte scan chunk boundary is still found (the overlap handling) */
static void test_find_callsite_chunk_boundary(void) {
    static uint8_t mem[1024];
    memset(mem, 0x90, sizeof(mem));
    const uint64_t anchor = 0;
    uint32_t callsite = 254; /* E8 at 254, rel32 bytes at 255..258: spans the first 256-byte chunk */
    int32_t rel = (int32_t)(600 - (callsite + 5));
    mem[callsite] = 0xE8;
    memcpy(mem + callsite + 1, &rel, 4);
    membuf mb = {mem, sizeof(mem)};
    uint64_t cs = 0, ret = 0, callee = 0;
    CHECK(shvi_profile_find_callsite(anchor, 512, 600, membuf_read, &mb, &cs, &ret, &callee) == 0);
    CHECK(cs == callsite && callee == 600);
}

/* ---- reader over a window planted at an absolute base (for the real-RVA fixtures) ---------------- */

typedef struct {
    uint64_t base;      /* the absolute address the window starts at */
    const uint8_t *buf;
    size_t len;
} winbuf;

static int winbuf_read(void *ctx, uint64_t addr, void *out, size_t n) {
    winbuf *w = (winbuf *)ctx;
    if (addr < w->base || addr - w->base > w->len || n > w->len - (addr - w->base)) return -1;
    memcpy(out, w->buf + (addr - w->base), n);
    return 0;
}

/* The real first 0x60 bytes of PLAYER_PED_ID (RVA 0x6C7C1D0) from game_prospero_master.elf: the tick
 * anchor. Its first `call rel32` (E8 at +0x2B) targets the native-lock acquire sub_800001050 (RVA
 * 0x1050). The decoder finds that exact instruction against the ELF bytes. */
static const uint8_t k_player_ped_id[] = {
    0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x48, 0x83, 0xec, 0x18, 0x4c, 0x8b, 0x3d,
    0xc4, 0xdd, 0x76, 0x03, 0x48, 0x89, 0xfb, 0x49, 0x8b, 0x07, 0x48, 0x89, 0x45, 0xe0, 0x83, 0x7f,
    0x10, 0x00, 0x78, 0x55, 0x48, 0x8d, 0x3d, 0x15, 0xad, 0xa3, 0x07, 0xe8, 0x50, 0x4e, 0x38, 0xf9,
    0x48, 0x8b, 0x3d, 0xa9, 0xfa, 0x05, 0x07, 0x48, 0x85, 0xff, 0x74, 0x56, 0x4c, 0x8d, 0x75, 0xd0,
    0xba, 0x02, 0x00, 0x00, 0x00, 0x4c, 0x89, 0xf6, 0xe8, 0xd3, 0xa0, 0xc1, 0xf9, 0xc4, 0xc1, 0x78,
    0x10, 0x06, 0x48, 0x8b, 0x43, 0x08, 0xc5, 0xf8, 0x11, 0x00, 0x49, 0x8b, 0x07, 0x48, 0x3b, 0x45,
};

/* The call decoder on the real anchor bytes: PLAYER_PED_ID's first call is the native-lock acquire. */
static void test_callsite_real(void) {
    winbuf w = {SHVI_PS5_RVA_TICK_ANCHOR, k_player_ped_id, sizeof(k_player_ped_id)};
    uint64_t cs = 0, ret = 0, callee = 0;
    CHECK(shvi_profile_find_callsite(SHVI_PS5_RVA_TICK_ANCHOR, 0x60, 0x1050, winbuf_read, &w, &cs, &ret, &callee) == 0);
    CHECK(cs == SHVI_PS5_RVA_TICK_ANCHOR + 0x2B); /* 0x6C7C1FB */
    CHECK(ret == cs + 5 && callee == 0x1050);
}

static void test_control_page(void) {
    shvi_ps5_control_page cp;
    const uint64_t base = 0x0000000820000000ull;
    shvi_control_page_init(&cp, 0xABCD0000, 0x111, 0x222, 0x333, 0x444, base);
    CHECK(cp.magic == SHVI_PS5_CTRL_MAGIC);
    CHECK(cp.image_base == 0xABCD0000);
    CHECK(cp.runtime_start == 0x111);
    CHECK(cp.runtime_frame == 0x222);
    CHECK(cp.runtime_pad == 0x333);
    CHECK(cp.runtime_draw_scaleform == 0x444);
    CHECK(cp.profile.abi == SHVI_PS5_PROFILE_ABI);
    CHECK(cp.game_base == base);
    CHECK(cp.profile.native_disable_control == 0); /* resolved later, from the game's bytes */
}

/* The page-safe copy split: never a piece that crosses a 4 KiB boundary, and the pieces add up exactly. The
 * case that corrupted the native table on hardware: 6827 bytes written at page offset 0x940. */
static void test_page_piece(void) {
    CHECK(shvi_page_piece(0x1000, 0x10) == 0x10);
    CHECK(shvi_page_piece(0x1000, 0x2000) == 0x1000);
    CHECK(shvi_page_piece(0x1FF8, 0x100) == 8);
    CHECK(shvi_page_piece(0x20026F940ull, 6827) == 0x6C0);
    uint64_t addr = 0x20026F940ull, left = 6827, total = 0;
    int pieces = 0;
    while (left) {
        uint64_t n = shvi_page_piece(addr, left);
        CHECK(n > 0 && n <= left);
        CHECK((addr & ~0xFFFull) == ((addr + n - 1) & ~0xFFFull)); /* within one page */
        addr += n;
        left -= n;
        total += n;
        ++pieces;
    }
    CHECK(total == 6827 && pieces == 3 && addr == 0x20026F940ull + 6827);
}

int main(void) {
    test_page_piece();
    test_sig_parse();
    test_sig_find();
    test_profile_fill();
    test_profile_ready_and_check();
    test_find_callsite();
    test_find_callsite_chunk_boundary();
    test_callsite_real();
    test_control_page();
    if (g_fail) {
        printf("%d profile test(s) FAILED\n", g_fail);
        return 1;
    }
    printf("all profile tests passed\n");
    return 0;
}
