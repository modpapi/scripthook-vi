/* Host tests for the loader's signature engine (platforms/ps5/payload/scan.h): candidates in order, hints,
 * anchors (on earlier targets and on caller-resolved names), the one-pass scan with matches straddling chunk
 * boundaries, the ops, uniqueness, and the hint re-check. A synthetic "game" image stands in for the PS5. */
#include "scan.h"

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

#define BASE 0x100000ull
#define TEXT 0x3000u
static uint8_t g_img[0x4000]; /* text [0, TEXT), data after */

static int img_read(void *ctx, uint64_t addr, void *buf, size_t n) {
    (void)ctx;
    if (addr < BASE || addr - BASE > sizeof g_img || n > sizeof g_img - (addr - BASE)) return -1;
    memcpy(buf, g_img + (addr - BASE), n);
    return 0;
}
static int text_read(void *ctx, uint64_t off, void *buf, uint64_t n) {
    (void)ctx;
    if (off > TEXT || n > TEXT - off) return -1;
    memcpy(buf, g_img + off, (size_t)n);
    return 0;
}

static void put(uint32_t at, const uint8_t *b, size_t n) { memcpy(g_img + at, b, n); }
static void put_rel32(uint32_t at, uint32_t next_ip, uint32_t target) {
    int32_t rel = (int32_t)(target - next_ip);
    memcpy(g_img + at, &rel, 4);
}

/* log capture */
static char g_log[8192];
static void cap_log(void *ctx, const char *line) {
    (void)ctx;
    if (strlen(g_log) + strlen(line) + 2 < sizeof g_log) {
        strcat(g_log, line);
        strcat(g_log, "\n");
    }
}

/* "native:THING" becomes known only after the pass (as a native the hints missed would). */
static int g_native_known;
static int anchor_cb(void *ctx, const char *name, uint64_t *addr) {
    (void)ctx;
    if (strcmp(name, "native:THING") != 0) return 0;
    if (!g_native_known) return -1;
    *addr = BASE + 0x0A00;
    return 1;
}

/* anchored_e's validator: the call must reach func_b. */
static int calls_func_b(void *ctx, uint64_t value, shvi_reader rd, void *rctx) {
    (void)ctx;
    (void)rd;
    (void)rctx;
    return value == BASE + 0x0200;
}

static const shvi_scan_target k_targets[] = {
    {"func_a", {{"55 48 89 E5 41 57 B8 11 11 11 11", {{0}}, 0, 0, 0x0100, "hint holds"}}, 1, 0},
    {"func_b", {{"55 48 89 E5 B8 22 22 22 22", {{0}}, 0, 0, 0x0300, "stale hint"}}, 1, 0},
    {"global_c", {{"48 8B 05 ? ? ? ? 48 85 C0 74", {SHVI_ADD(3), SHVI_RIP(0)}, 0, 0, 0, "two sites, one global"}}, 1, 0},
    {"ambig_d",
     {{"C7 05 ? ? ? ? 33 33 00 00", {{0}}, 0, 0, 0, "two different sites"},
      {"C7 05 ? ? ? ? 33 33 00 00 EB 01", {{0}}, 0, 0, 0, "narrower"}},
     1,
     0},
    {"anchored_e", {{"E8 ? ? ? ?", {SHVI_ADD(1), SHVI_RIP(0)}, "func_a", 0x40, 0, "second call in func_a"}}, 1,
     calls_func_b},
    {"value_g", {{"8B 87 ? ? ? ? C3 F4", {SHVI_ADD(2), SHVI_READ_I32}, 0, 0, 0, "a struct offset"}}, 1, 0},
    {"deref_h", {{"48 8B 0D ? ? ? ? F4 F4", {SHVI_ADD(3), SHVI_RIP(0), SHVI_DEREF}, 0, 0, 0, "*global"}}, 1, 0},
    {"native_f", {{"48 63 05 ? ? ? ?", {SHVI_ADD(3), SHVI_RIP(0)}, "native:THING", 0x20, 0, "via a native"}}, 1, 0},
    {"missing_req", {{"DE AD BE EF 01 02", {{0}}, 0, 0, 0, "not in text"}}, 1, 0},
    {"early_dep", {{"55", {{0}}, "late_target", 0, 0, "anchored on a LATER target: refused"}}, 0, 0},
    {"late_target", {{"F2 F2 F2 F2", {{0}}, 0, 0, 0, "present"}}, 0, 0},
    {"dup_hint", {{"F1 F1 F1 F1 AB", {{0}}, 0, 0, 0x0B00, "hint holds but the pattern is not unique"}}, 0, 0},
    {"bad_pattern", {{"48 ? 8B", {{0}}, 0, 0, 0, "no fixed pair"}}, 0, 0},
};
#define NT ((int)(sizeof k_targets / sizeof k_targets[0]))

static void build_image(void) {
    memset(g_img, 0xCC, sizeof g_img);
    /* func_a @0x100 with two calls: 0x110 -> 0x500 (decoy), 0x118 -> func_b */
    static const uint8_t fa[] = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0xB8, 0x11, 0x11, 0x11, 0x11};
    put(0x100, fa, sizeof fa);
    g_img[0x110] = 0xE8;
    put_rel32(0x111, 0x115, 0x500);
    g_img[0x118] = 0xE8;
    put_rel32(0x119, 0x11D, 0x200);
    /* func_b @0x200 (its hint says 0x300) */
    static const uint8_t fb[] = {0x55, 0x48, 0x89, 0xE5, 0xB8, 0x22, 0x22, 0x22, 0x22};
    put(0x200, fb, sizeof fb);
    /* global_c: two `mov rax, [rip+g]; test rax, rax; jz` sites -> 0x3100; the first straddles 0x180 */
    static const uint8_t gc[] = {0x48, 0x8B, 0x05, 0, 0, 0, 0, 0x48, 0x85, 0xC0, 0x74, 0x02};
    put(0x17C, gc, sizeof gc);
    put_rel32(0x17F, 0x183, 0x3100);
    put(0x400, gc, sizeof gc);
    put_rel32(0x403, 0x407, 0x3100);
    /* ambig_d: the short pattern twice, the narrow one once (at 0x700) */
    static const uint8_t ad[] = {0xC7, 0x05, 1, 2, 3, 4, 0x33, 0x33, 0x00, 0x00, 0xEB, 0x01};
    put(0x600, ad, 10);
    put(0x700, ad, sizeof ad);
    /* value_g: mov eax, [rdi+1234h]; ret */
    static const uint8_t vg[] = {0x8B, 0x87, 0x34, 0x12, 0x00, 0x00, 0xC3, 0xF4};
    put(0x800, vg, sizeof vg);
    /* deref_h: mov rcx, [rip+p] -> 0x3200 holding a pointer */
    static const uint8_t dh[] = {0x48, 0x8B, 0x0D, 0, 0, 0, 0, 0xF4, 0xF4};
    put(0x900, dh, sizeof dh);
    put_rel32(0x903, 0x907, 0x3200);
    const uint64_t ptr = 0xDEADBEEF000ull;
    memcpy(g_img + 0x3200, &ptr, 8);
    /* native_f: the "native" at 0xA00 reads a global with movsxd at +8 */
    static const uint8_t nf[] = {0x48, 0x63, 0x05, 0, 0, 0, 0};
    put(0xA08, nf, sizeof nf);
    put_rel32(0xA0B, 0xA0F, 0x3300);
    /* late_target, dup_hint (twice) */
    static const uint8_t lt[] = {0xF2, 0xF2, 0xF2, 0xF2};
    put(0xC00, lt, sizeof lt);
    static const uint8_t dup[] = {0xF1, 0xF1, 0xF1, 0xF1, 0xAB};
    put(0xB00, dup, sizeof dup);
    put(0xB80, dup, sizeof dup);
}

static shvi_scan_config config(int ignore_hints) {
    shvi_scan_config cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.base = BASE;
    cfg.rd = img_read;
    cfg.anchor = anchor_cb;
    cfg.log = cap_log;
    cfg.ignore_hints = ignore_hints;
    return cfg;
}

static uint64_t pass(shvi_scanner *sc, uint64_t chunk) {
    static uint8_t scratch[0x1000 + 2 * SHVI_SCAN_PAD];
    shvi_scan_visitor v = {shvi_scanner_visit, sc};
    return shvi_scan_walk(text_read, NULL, TEXT, scratch, chunk, &v, 1);
}

static void test_resolve(void) {
    build_image();
    g_log[0] = 0;
    g_native_known = 0;
    shvi_scan_config cfg = config(0);
    shvi_scanner *sc = shvi_scanner_new(k_targets, NT, &cfg);
    CHECK(sc != NULL);
    if (!sc) return;
    CHECK(shvi_scanner_patterns(sc) == 10); /* the scanned candidates (bad_pattern is dropped) */
    CHECK(strstr(g_log, "[bad_pattern] candidate 0: unusable pattern") != NULL);

    /* quick: hints and anchors only */
    int deferred = shvi_scanner_resolve_quick(sc);
    /* func_b (stale hint), global_c, ambig_d, value_g, deref_h, native_f (not known yet), missing_req,
     * late_target */
    CHECK(deferred == 8);
    const shvi_scan_hit *h = shvi_scanner_find(sc, "func_a");
    CHECK(h && h->value == BASE + 0x100 && h->how == SHVI_SCAN_BY_HINT);
    h = shvi_scanner_find(sc, "anchored_e"); /* the decoy call fails the validator, the second one wins */
    CHECK(h && h->value == BASE + 0x200 && h->how == SHVI_SCAN_BY_ANCHOR);
    h = shvi_scanner_find(sc, "dup_hint");
    CHECK(h && h->value == BASE + 0xB00 && h->how == SHVI_SCAN_BY_HINT);
    CHECK(shvi_scanner_find(sc, "func_b") == NULL);
    CHECK(shvi_scanner_find(sc, "early_dep") == NULL);
    CHECK(strstr(g_log, "[func_b] candidate 0: hint 0x300 missed") != NULL);

    /* the pass (chunk 0x180: the first global_c site straddles a boundary), then final */
    CHECK(pass(sc, 0x180) == TEXT);
    g_native_known = 1;
    CHECK(shvi_scanner_resolve_final(sc) == 1); /* missing_req */
    h = shvi_scanner_find(sc, "func_b");
    CHECK(h && h->value == BASE + 0x200 && h->how == SHVI_SCAN_BY_SCAN);
    CHECK(shvi_scanner_value(sc, "global_c") == BASE + 0x3100);
    CHECK(strstr(g_log, "[global_c] candidate 0 matched (2 raw hits)") != NULL); /* each site counted once */
    h = shvi_scanner_find(sc, "ambig_d");
    CHECK(h && h->value == BASE + 0x700 && h->cand == 1);
    CHECK(strstr(g_log, "[ambig_d] candidate 0: 2 raw hits, 2 valid but ambiguous -> next") != NULL);
    h = shvi_scanner_find(sc, "value_g");
    CHECK(h && h->value == 0x1234 && h->is_value);
    CHECK(shvi_scanner_value(sc, "deref_h") == 0xDEADBEEF000ull);
    h = shvi_scanner_find(sc, "native_f");
    CHECK(h && h->value == BASE + 0x3300 && h->how == SHVI_SCAN_BY_ANCHOR);
    CHECK(shvi_scanner_find(sc, "missing_req") == NULL);
    CHECK(strstr(g_log, "[missing_req] unresolved (REQUIRED)") != NULL);
    CHECK(shvi_scanner_value(sc, "late_target") == BASE + 0xC00);
    CHECK(shvi_scanner_find(sc, "early_dep") == NULL); /* order the list by dependency */

    /* re-check: func_a's hint is still the unique result; dup_hint's is not unique */
    CHECK(shvi_scanner_recheck(sc) == 1);
    CHECK(strstr(g_log, "[dup_hint] hint result") != NULL);
    shvi_scanner_free(sc);
}

/* An unknown build: no hint is trusted, everything scanned comes from the pass, with the same results. */
static void test_ignore_hints(void) {
    build_image();
    g_log[0] = 0;
    g_native_known = 1;
    shvi_scan_config cfg = config(1);
    shvi_scanner *sc = shvi_scanner_new(k_targets, NT, &cfg);
    CHECK(sc != NULL);
    if (!sc) return;
    CHECK(shvi_scanner_resolve_quick(sc) == 10); /* + func_a, dup_hint; native_f anchors now, anchored_e defers */
    CHECK(shvi_scanner_value(sc, "native_f") == BASE + 0x3300);
    CHECK(pass(sc, 0x1000) == TEXT);
    shvi_scanner_resolve_final(sc);
    const shvi_scan_hit *h = shvi_scanner_find(sc, "func_a");
    CHECK(h && h->value == BASE + 0x100 && h->how == SHVI_SCAN_BY_SCAN);
    CHECK(shvi_scanner_value(sc, "anchored_e") == BASE + 0x200);
    CHECK(shvi_scanner_value(sc, "func_b") == BASE + 0x200);
    CHECK(shvi_scanner_find(sc, "dup_hint") == NULL); /* ambiguous without its hint */
    shvi_scanner_free(sc);
}

/* No pass at all: deferred scan candidates simply fail in final. */
static void test_no_pass(void) {
    build_image();
    g_native_known = 0;
    shvi_scan_config cfg = config(0);
    shvi_scanner *sc = shvi_scanner_new(k_targets, NT, &cfg);
    CHECK(sc != NULL);
    if (!sc) return;
    shvi_scanner_resolve_quick(sc);
    CHECK(shvi_scanner_resolve_final(sc) == 7); /* every required target but func_a and anchored_e */
    CHECK(shvi_scanner_value(sc, "func_a") == BASE + 0x100);
    CHECK(shvi_scanner_recheck(sc) == 0);       /* nothing to compare against */
    shvi_scanner_free(sc);
}

/* The walk itself: every position owned once, a short read at the end halves toward it. */
static uint64_t g_owned;
static void count_owned(void *ctx, const uint8_t *buf, uint64_t have, uint64_t buf0, uint64_t from, uint64_t to) {
    (void)ctx;
    (void)buf;
    CHECK(to <= have);
    CHECK(buf0 + from == g_owned); /* contiguous, in order, no overlap */
    g_owned += to - from;
}
static void test_walk(void) {
    static uint8_t scratch[0x200 + 2 * SHVI_SCAN_PAD];
    shvi_scan_visitor v = {count_owned, NULL};
    g_owned = 0;
    CHECK(shvi_scan_walk(text_read, NULL, TEXT, scratch, 0x200, &v, 1) == TEXT);
    CHECK(g_owned == TEXT);
    g_owned = 0;
    uint64_t covered = shvi_scan_walk(text_read, NULL, TEXT + 0x800, scratch, 0x200, &v, 1);
    CHECK(covered == g_owned && covered <= TEXT && covered >= TEXT - 2 * SHVI_SCAN_PAD);
    CHECK(shvi_scan_walk(NULL, NULL, TEXT, scratch, 0x200, &v, 1) == 0);
    CHECK(shvi_scan_walk(text_read, NULL, TEXT, scratch, 0x10, &v, 1) == 0); /* chunk < pad */
}

int main(void) {
    test_resolve();
    test_ignore_hints();
    test_no_pass();
    test_walk();
    if (g_fail) {
        printf("%d scan test(s) FAILED\n", g_fail);
        printf("--- log ---\n%s", g_log);
        return 1;
    }
    printf("all scan tests passed\n");
    return 0;
}
