/* Host tests for the native-handler call layout (platforms/ps5/runtime/native_call.h). A fake handler
 * stands in for a game native, so the context layout, arg packing and return read-back are all checked
 * without a console. */
#include "native_call.h"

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

static void test_call_init(void) {
    shvi_vi_call c;
    shvi_vi_call_init(&c, 3);
    CHECK(c.args == c.a);
    CHECK(c.ret == c.r);
    CHECK(c.argc == 3);
    for (int i = 0; i < SHVI_VI_MAX_ARGS; ++i) CHECK(c.a[i] == 0);
    for (int i = 0; i < SHVI_VI_MAX_RET; ++i) CHECK(c.r[i] == 0);
    /* argc is clamped */
    shvi_vi_call_init(&c, 999);
    CHECK(c.argc == SHVI_VI_MAX_ARGS);
    /* the first three members sit at the offsets a handler reads: {args*, ret*, argc} */
    CHECK((char *)&c.args - (char *)&c == 0);
    CHECK((char *)&c.ret - (char *)&c == 8);
    CHECK((char *)&c.argc - (char *)&c == 16);
}

/* A fake native handler: sums its args into ret[0] and records what it saw. */
static uint64_t g_seen_args[SHVI_VI_MAX_ARGS];
static uint32_t g_seen_argc;
static int g_calls;
static void sum_handler(void *ctx) {
    shvi_vi_call *c = (shvi_vi_call *)ctx;
    uint64_t s = 0;
    g_seen_argc = c->argc;
    for (uint32_t i = 0; i < c->argc; ++i) {
        g_seen_args[i] = c->args[i];
        s += c->args[i];
    }
    c->ret[0] = s;
    ++g_calls;
}

static void test_invoke(void) {
    g_calls = 0;
    const uint64_t argv[3] = {10, 20, 12};
    uint64_t r = shvi_vi_invoke(sum_handler, argv, 3);
    CHECK(r == 42);
    CHECK(g_calls == 1);
    CHECK(g_seen_argc == 3);
    CHECK(g_seen_args[0] == 10 && g_seen_args[1] == 20 && g_seen_args[2] == 12);

    /* a NULL handler is inert and returns 0 (an unresolved native address) */
    CHECK(shvi_vi_invoke(NULL, argv, 3) == 0);
    /* zero args is fine */
    CHECK(shvi_vi_invoke(sum_handler, NULL, 0) == 0);
}

/* A recording handler for the control-block test: captures (group, control, related) per call. */
static int32_t g_block_ctl[16];
static uint64_t g_block_group[16], g_block_related[16];
static int g_block_n;
static void record_block(void *ctx) {
    shvi_vi_call *c = (shvi_vi_call *)ctx;
    if (c->argc >= 3 && g_block_n < 16) {
        g_block_group[g_block_n] = c->args[0];
        g_block_ctl[g_block_n] = (int32_t)(uint32_t)c->args[1];
        g_block_related[g_block_n] = c->args[2];
        ++g_block_n;
    }
}

static void test_disable_controls(void) {
    g_block_n = 0;
    const int32_t ids[] = {71, 72, 73, 201, 202};
    int n = shvi_vi_disable_controls(record_block, ids, 5);
    CHECK(n == 5);
    CHECK(g_block_n == 5);
    for (int i = 0; i < 5; ++i) {
        CHECK(g_block_group[i] == 0);      /* PLAYER_CONTROL group */
        CHECK(g_block_ctl[i] == ids[i]);   /* each requested control */
        CHECK(g_block_related[i] == 1);    /* disableRelated */
    }
    /* inert on NULL/empty */
    CHECK(shvi_vi_disable_controls(NULL, ids, 5) == 0);
    CHECK(shvi_vi_disable_controls(record_block, NULL, 5) == 0);
    CHECK(shvi_vi_disable_controls(record_block, ids, 0) == 0);
}

int main(void) {
    test_call_init();
    test_invoke();
    test_disable_controls();
    if (g_fail) {
        printf("%d native-call test(s) FAILED\n", g_fail);
        return 1;
    }
    printf("all native-call tests passed\n");
    return 0;
}
