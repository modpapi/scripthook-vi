/* Host tests for the x86-64 detour engine (platforms/ps5/payload/detour.h). No console needed:
 * instruction lengths, rip-relative fix-ups and the emitted bytes are all deterministic. */
#include "detour.h"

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

static void test_lengths(void) {
    int off = 99;
    /* endbr64 */
    const uint8_t endbr[] = {0xF3, 0x0F, 0x1E, 0xFA};
    CHECK(shvi_x86_len(endbr, 4, &off) == 4);
    CHECK(off == -1);
    /* push rbp */
    const uint8_t push[] = {0x55};
    CHECK(shvi_x86_len(push, 1, &off) == 1);
    /* push r15 (REX.B + 57) */
    const uint8_t pushr15[] = {0x41, 0x57};
    CHECK(shvi_x86_len(pushr15, 2, &off) == 2);
    /* mov rbp, rsp (48 89 E5) */
    const uint8_t movrbp[] = {0x48, 0x89, 0xE5};
    CHECK(shvi_x86_len(movrbp, 3, &off) == 3);
    /* sub rsp, 0x28 (48 83 EC 28) */
    const uint8_t sub8[] = {0x48, 0x83, 0xEC, 0x28};
    CHECK(shvi_x86_len(sub8, 4, &off) == 4);
    /* sub rsp, 0x128 (48 81 EC 28 01 00 00) */
    const uint8_t sub32[] = {0x48, 0x81, 0xEC, 0x28, 0x01, 0x00, 0x00};
    CHECK(shvi_x86_len(sub32, 7, &off) == 7);
    /* mov eax, cs:dword_... (rip-relative load: 8B 05 disp32) */
    const uint8_t ripmov[] = {0x8B, 0x05, 0x44, 0x33, 0x22, 0x11};
    CHECK(shvi_x86_len(ripmov, 6, &off) == 6);
    CHECK(off == 2);
    /* lea rdi, [rip+disp] (48 8D 3D disp32) */
    const uint8_t lea[] = {0x48, 0x8D, 0x3D, 0x10, 0x00, 0x00, 0x00};
    CHECK(shvi_x86_len(lea, 7, &off) == 7);
    CHECK(off == 3);
    /* mov with SIB and disp32: mov [rsp+0x1C0], 0  -> C7 84 24 C0 01 00 00  00 00 00 00 */
    const uint8_t sibimm[] = {0xC7, 0x84, 0x24, 0xC0, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    CHECK(shvi_x86_len(sibimm, 11, &off) == 11);
    CHECK(off == -1); /* SIB base, not rip-relative */
    /* truncated instruction */
    CHECK(shvi_x86_len(ripmov, 3, &off) == 0);
}

/* A realistic prologue with a near hook: a 5-byte relative patch, stealing endbr64(4)+push rbp(1). */
static void test_build_simple(void) {
    const uint8_t prologue[] = {0xF3, 0x0F, 0x1E, 0xFA,       /* endbr64 */
                                0x55,                          /* push rbp */
                                0x48, 0x89, 0xE5,              /* mov rbp, rsp */
                                0x41, 0x57,                    /* push r15 */
                                0x53,                          /* push rbx */
                                0x48, 0x83, 0xEC, 0x28,        /* sub rsp, 0x28 */
                                0x90, 0x90};
    shvi_detour d;
    uint64_t target = 0x0000000820000000ull;
    uint64_t hook = target + 0x200000;   /* within rel32 */
    uint64_t tramp = target + 0x400000;
    CHECK(shvi_detour_build(&d, target, prologue, hook, tramp) == 0);
    /* Stole whole instructions covering >= 5 bytes: endbr(4)+push(1) = 5. */
    CHECK(d.stolen == 5);
    CHECK(d.patch_len == 5);
    CHECK(d.patch[0] == 0xE9);
    /* Trampoline = stolen bytes verbatim (no rip-relative among them) + abs jmp back to target+stolen. */
    CHECK(d.tramp_len == 5 + 14);
    CHECK(memcmp(d.tramp, prologue, 5) == 0);
    CHECK(d.tramp[5] == 0xFF && d.tramp[6] == 0x25);
    uint64_t ret = target + d.stolen;
    CHECK(memcmp(&d.tramp[11], &ret, 8) == 0);
}

/* A hook more than 4 GiB from the target forces a 14-byte absolute jump patch, which steals more of the
 * prologue: endbr(4)+push(1)+mov(3)+push r15(2)+push rbx(1)+sub(4) = 15 bytes. */
static void test_build_far(void) {
    const uint8_t prologue[32] = {0xF3, 0x0F, 0x1E, 0xFA, 0x55, 0x48, 0x89, 0xE5,
                                  0x41, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x28};  /* rest NOP-padded (0) */
    shvi_detour d;
    uint64_t target = 0x0000000820000000ull;
    uint64_t hook = 0x0000000920000000ull;   /* 4 GiB away */
    uint64_t tramp = 0x0000000920001000ull;
    CHECK(shvi_detour_build(&d, target, prologue, hook, tramp) == 0);
    CHECK(d.stolen == 15);
    CHECK(d.patch_len == 14);
    CHECK(d.patch[0] == 0xFF && d.patch[1] == 0x25);
    CHECK(memcmp(&d.patch[6], &hook, 8) == 0);
    CHECK(d.tramp_len == 15 + 14);
}

/* Near hook: a 5-byte relative jump, stealing exactly one 5-byte instruction's worth. */
static void test_build_near(void) {
    const uint8_t prologue[] = {0x48, 0x83, 0xEC, 0x28,  /* sub rsp,0x28 (4) */
                                0x55,                      /* push rbp (1) -> 5 stolen */
                                0x90, 0x90, 0x90};
    shvi_detour d;
    uint64_t target = 0x0000000820000000ull;
    uint64_t hook = target + 0x100000;  /* within rel32 */
    uint64_t tramp = target + 0x200000;
    CHECK(shvi_detour_build(&d, target, prologue, hook, tramp) == 0);
    CHECK(d.stolen == 5);
    CHECK(d.patch_len == 5);
    CHECK(d.patch[0] == 0xE9);
    int32_t rel;
    memcpy(&rel, &d.patch[1], 4);
    CHECK((uint64_t)(target + 5 + rel) == hook);
}

/* A rip-relative instruction in the stolen region must have its displacement rewritten so it still
 * addresses the same absolute location from inside the trampoline. */
static void test_build_riprel_fixup(void) {
    /* mov eax, [rip+0x11223344] (6 bytes) then push rbp: steals 7 bytes (>=5). */
    const uint8_t prologue[] = {0x8B, 0x05, 0x44, 0x33, 0x22, 0x11, 0x55, 0x90, 0x90, 0x90, 0x90, 0x90,
                                0x90, 0x90};
    shvi_detour d;
    uint64_t target = 0x0000000820000000ull;
    uint64_t hook = target + 0x300000;        /* near: 5-byte rel patch, steals the 6-byte rip mov */
    uint64_t tramp = 0x0000000830005000ull;   /* trampoline far away: tests the disp re-base */
    CHECK(shvi_detour_build(&d, target, prologue, hook, tramp) == 0);
    CHECK(d.stolen == 6);
    /* The instruction addressed target + 6 + 0x11223344. From the trampoline it sits at tramp+0, so the
     * new disp = absolute - (tramp + 6). */
    uint64_t absolute = target + 6 + 0x11223344ull;
    int32_t newdisp;
    memcpy(&newdisp, &d.tramp[2], 4);
    CHECK((uint64_t)(tramp + 6 + newdisp) == absolute);
    CHECK(d.tramp[0] == 0x8B && d.tramp[1] == 0x05);
}

/* A relative branch inside the stolen bytes is refused (error -3). */
static void test_build_rejects_relbranch(void) {
    /* jmp rel32 (E9 ..) as the first instruction. */
    const uint8_t prologue[] = {0xE9, 0x00, 0x01, 0x00, 0x00, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
                                0x90, 0x90};
    shvi_detour d;
    CHECK(shvi_detour_build(&d, 0x820000000ull, prologue, 0x830000000ull, 0x830005000ull) == -3);
}

/* The call-site redirect (tick hook): build a `call rel32` to a new target and recover a call's callee,
 * exact inverses. */
static void test_callsite(void) {
    uint8_t out[5];
    uint64_t callsite = 0x0000000820001000ull;
    uint64_t thunk = callsite + 0x40000;   /* within rel32 */
    CHECK(shvi_callsite_call(out, callsite, thunk) == 0);
    CHECK(out[0] == 0xE8);
    int32_t rel;
    memcpy(&rel, &out[1], 4);
    CHECK((uint64_t)(callsite + 5 + rel) == thunk);

    /* recover the callee from the bytes: round-trips the target */
    uint64_t callee = 0;
    CHECK(shvi_callsite_target(out, callsite, &callee) == 0);
    CHECK(callee == thunk);

    /* a backward call (negative rel32) round-trips too */
    uint64_t back = callsite - 0x1000;
    CHECK(shvi_callsite_call(out, callsite, back) == 0);
    CHECK(shvi_callsite_target(out, callsite, &callee) == 0);
    CHECK(callee == back);

    /* out of rel32 range -> -2 */
    CHECK(shvi_callsite_call(out, callsite, callsite + 0x100000000ull) == -2);
    /* not a near call -> -1 */
    const uint8_t notcall[5] = {0x90, 0, 0, 0, 0};
    CHECK(shvi_callsite_target(notcall, callsite, &callee) == -1);
}

/* shvi_emit_abs_jmp writes a self-contained `jmp [rip+0]; .quad dst` (14 bytes), target embedded. */
static void test_abs_jmp(void) {
    uint8_t out[14];
    uint64_t dst = 0x0000001234567890ull;
    shvi_emit_abs_jmp(out, dst);
    CHECK(out[0] == 0xFF && out[1] == 0x25);
    CHECK(out[2] == 0 && out[3] == 0 && out[4] == 0 && out[5] == 0); /* disp32 = 0 */
    CHECK(memcmp(&out[6], &dst, 8) == 0);
}

/* The tick-hook reach extender: a call-site too far for a direct rel32 is pointed at a near stub, which
 * absolute-jumps the rest of the way to the far thunk. This models exactly what hooks.c + alloc_tick_tramp
 * do (the only console-specific part is finding/mapping the near page). */
static void test_tick_reach_bridge(void) {
    uint64_t callsite = 0x0000000007000000ull;              /* a low game call-site (as on hardware) */
    uint64_t thunk = 0x000000020015c123ull;                 /* the far-mapped image thunk (>2 GiB away) */
    uint8_t patch[5];

    /* A direct rel32 cannot reach the far thunk. */
    CHECK(shvi_callsite_call(patch, callsite, thunk) == -2);

    /* Place the stub within rel32 of the call-site; it jumps absolutely to the thunk. */
    uint64_t stub = callsite + 0x00400000ull;               /* 4 MiB away: well within rel32 */
    uint8_t stub_bytes[14];
    shvi_emit_abs_jmp(stub_bytes, thunk);
    CHECK(memcmp(&stub_bytes[6], &thunk, 8) == 0);

    /* Now the call-site CAN reach the stub, and the recovered target is the stub (not the thunk). */
    CHECK(shvi_callsite_call(patch, callsite, stub) == 0);
    uint64_t landed = 0;
    CHECK(shvi_callsite_target(patch, callsite, &landed) == 0);
    CHECK(landed == stub);
}

/* The real script_call prologue (game_prospero_master.elf RVA 0x124F2D0): the entry detour must steal it
 * cleanly and, with the hook (a near stub) in rel32 range, produce a 5-byte jmp patch. */
static void test_scriptcall_prologue(void) {
    const uint8_t code[] = {
        0x55,                                     /* push rbp */
        0x48, 0x89, 0xe5,                         /* mov rbp, rsp */
        0x41, 0x57,                               /* push r15 */
        0x41, 0x56,                               /* push r14 */
        0x41, 0x55,                               /* push r13 */
        0x41, 0x54,                               /* push r12 */
        0x53,                                     /* push rbx */
        0x48, 0x83, 0xec, 0x18,                   /* sub rsp, 0x18 */
        0x49, 0x89, 0xf4,                         /* mov r12, rsi */
        0x64, 0x48, 0x8b, 0x34, 0x25, 0, 0, 0, 0, /* mov rsi, fs:0 (not rip-relative) */
        0x48, 0x8b, 0x47, 0x08,                   /* mov rax, [rdi+8] */
    };
    const uint64_t target = 0x800000000ull + 0x124F2D0ull;
    const uint64_t stub = target + 0x10000000ull;  /* a near stub, within rel32 */
    const uint64_t tramp = stub + 0x40;
    shvi_detour d;
    CHECK(shvi_detour_build(&d, target, code, stub, tramp) == 0);
    CHECK(d.patch_len == 5);          /* E9 rel32 to the near stub */
    CHECK(d.patch[0] == 0xE9);
    CHECK(d.stolen == 6);             /* push rbp; mov rbp,rsp; push r15 */
    /* the trampoline is the 6 stolen bytes + a 14-byte absolute jump back to target+6 */
    CHECK(d.tramp_len == 6 + 14);
    CHECK(memcmp(d.tramp, code, 6) == 0);
    CHECK(d.tramp[6] == 0xFF && d.tramp[7] == 0x25);
    uint64_t back = 0;
    memcpy(&back, d.tramp + 12, 8);
    CHECK(back == target + 6);
}

int main(void) {
    test_lengths();
    test_scriptcall_prologue();
    test_build_simple();
    test_build_far();
    test_build_near();
    test_build_riprel_fixup();
    test_build_rejects_relbranch();
    test_callsite();
    test_abs_jmp();
    test_tick_reach_bridge();
    if (g_fail) {
        printf("%d detour check(s) failed\n", g_fail);
        return 1;
    }
    printf("ps5 detour tests passed\n");
    return 0;
}
