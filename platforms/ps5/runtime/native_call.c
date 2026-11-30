/* Calling a GTA VI native handler by address — see native_call.h. Portable; host-tested. */
#include "native_call.h"

void shvi_vi_call_init(shvi_vi_call* c, uint32_t argc) {
    int i;
    if (!c) return;
    if (argc > SHVI_VI_MAX_ARGS) argc = SHVI_VI_MAX_ARGS;
    c->args = c->a;
    c->ret = c->r;
    c->argc = argc;
    c->_pad = 0;
    for (i = 0; i < SHVI_VI_MAX_ARGS; ++i) c->a[i] = 0;
    for (i = 0; i < SHVI_VI_MAX_RET; ++i) c->r[i] = 0;
}

uint64_t shvi_vi_invoke(shvi_vi_handler fn, const uint64_t* argv, uint32_t argc) {
    shvi_vi_call c;
    uint32_t i;
    if (!fn) return 0;
    shvi_vi_call_init(&c, argc);
    for (i = 0; i < c.argc && argv; ++i) c.a[i] = argv[i];
    fn(&c);
    return c.r[0];
}

int shvi_vi_disable_controls(shvi_vi_handler fn, const int32_t* ids, int n) {
    int i, done = 0;
    if (!fn || !ids || n <= 0) return 0;
    for (i = 0; i < n; ++i) {
        uint64_t argv[3];
        argv[0] = 0;                        /* control group PLAYER_CONTROL (0) */
        argv[1] = (uint64_t)(uint32_t)ids[i]; /* the control action id */
        argv[2] = 1;                        /* disableRelated */
        shvi_vi_invoke(fn, argv, 3);
        ++done;
    }
    return done;
}
