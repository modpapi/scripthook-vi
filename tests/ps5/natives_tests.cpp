// Host tests for the PS5 native backend (platforms/ps5/runtime/natives_ps5.h): name lookup against the
// generated table, the loader's verdicts, the game-thread gate, and the context a handler receives.
#include "natives_ps5.h"

#include <shvi/shvi.hpp>

#include <cstdio>
#include <cstring>

namespace {
int g_fail = 0;
#define CHECK(c)                                                    \
    do {                                                            \
        if (!(c)) {                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++g_fail;                                               \
        }                                                           \
    } while (0)

struct Ctx {
    std::uint64_t* args;
    std::uint64_t* ret;
    std::uint32_t argc;
    std::uint32_t retc;
};
Ctx g_seen;
std::uint64_t g_args[4];
int g_calls = 0;
void FakeHandler(void* p) {
    auto* c = static_cast<Ctx*>(p);
    g_seen = *c;
    for (std::uint32_t i = 0; i < c->argc && i < 4; ++i) g_args[i] = c->args[i];
    c->ret[0] = 0x1234;
    c->ret[1] = 0x5678;
    ++g_calls;
}
std::uintptr_t Base() { return 0x400000; }
int g_logs = 0;
void Log(const char*) { ++g_logs; }

using shvi::sdk::EngineHash;
using shvi::ps5::GameNatives;

void TestFind() {
    std::size_t n = shvi_ps5_native_count;
    CHECK(n > 6000);
    for (std::size_t i = 1; i < n; ++i) CHECK(shvi_ps5_native_rows[i - 1].hash < shvi_ps5_native_rows[i].hash);
    // Known rows (the generator's EngineHash must equal the SDK's).
    int r = GameNatives::Find(EngineHash("PLAYER_PED_ID"));
    CHECK(r >= 0);
    if (r >= 0) {
        CHECK(shvi_ps5_native_rows[r].rva == 0x6C7C1D0u);
        CHECK(shvi_ps5_native_rows[r].id == 0x6471F11FF69D8A77ull);
    }
    r = GameNatives::Find(EngineHash("set_entity_health"));  // case-insensitive, like the engine hash
    CHECK(r >= 0 && shvi_ps5_native_rows[r].rva == 0x6B5E690u);
    CHECK(GameNatives::Find(EngineHash("NOT_A_NATIVE_AT_ALL")) == -1);
    // The loader's C copy of the hash ("native:NAME" anchors, payload/resolve.c) is the SDK's EngineHash.
    for (const char* name : {"PLAYER_PED_ID", "get_frame_count", "Disable_Control_Action", "a\\b/c", "\"QUOTED\"x", ""})
        CHECK(shvi_vi_name_hash32(name) == static_cast<std::uint32_t>(EngineHash(name)));
    CHECK(GameNatives::Find(EngineHash("PLAYER_PED_ID") & 0xFFFFFFFFull) == -1);  // untagged
}

void TestGateAndCall() {
    const std::uint64_t h = EngineHash("SET_ENTITY_HEALTH");
    const int row = GameNatives::Find(h);
    CHECK(row >= 0);
    if (row < 0) return;
    GameNatives n(&Base, &Log);
    n.SetHandlerForTest(&FakeHandler);

    // Not verified by the loader: absent, never called.
    shvi_ps5_native_state[row] = SHVI_NATIVE_UNCHECKED;
    CHECK(!n.Exists(h));
    n.SetCallable(true);
    n.Begin(h);
    n.Push(7);
    CHECK(n.Call()[0] == 0);
    CHECK(g_calls == 0);
    shvi_ps5_native_state[row] = SHVI_NATIVE_REFUSED;
    CHECK(!n.Exists(h));

    // Bound: exists, but the gate is closed outside the tick.
    shvi_ps5_native_state[row] = SHVI_NATIVE_BOUND;
    CHECK(n.Exists(h));
    n.SetCallable(false);
    n.Begin(h);
    n.Push(7);
    CHECK(n.Call()[0] == 0);
    CHECK(g_calls == 0);
    CHECK(g_logs == 1);
    n.Begin(h);
    n.Call();
    CHECK(g_logs == 1);  // logged once

    // Gate open: the handler gets {args, ret, argc, retc 3}, the return slots come back.
    n.SetCallable(true);
    n.Begin(h);
    n.Push(11);
    n.Push(22);
    n.Push(33);
    std::uint64_t* ret = n.Call();
    CHECK(g_calls == 1);
    CHECK(g_seen.argc == 3 && g_seen.retc == 3);
    CHECK(g_args[0] == 11 && g_args[1] == 22 && g_args[2] == 33);
    CHECK(ret[0] == 0x1234 && ret[1] == 0x5678);
    CHECK(n.Calls() == 1);

    // Begin clears the previous return.
    n.Begin(EngineHash("NOT_A_NATIVE_AT_ALL"));
    CHECK(n.Call()[0] == 0);
    CHECK(g_calls == 1);

    // Too many cells: capped, logged once, still called.
    n.Begin(h);
    for (int i = 0; i < 40; ++i) n.Push(static_cast<std::uint64_t>(i));
    n.Call();
    CHECK(g_seen.argc == GameNatives::kMaxArgs);
    CHECK(g_logs == 2);
    shvi_ps5_native_state[row] = SHVI_NATIVE_UNCHECKED;
}
// Without the test seam, a bound row calls game_base + the offset the LOADER published, never the
// table's RVA hint: a row bound with no offset resolves to nothing.
void TestBoundOffset() {
    const std::uint64_t h = EngineHash("SET_ENTITY_HEALTH");
    const int row = GameNatives::Find(h);
    CHECK(row >= 0);
    if (row < 0) return;
    GameNatives n(&Base, &Log);
    shvi_ps5_native_state[row] = SHVI_NATIVE_BOUND;
    shvi_ps5_native_off[row] = 0;
    CHECK(!n.Exists(h));
    shvi_ps5_native_off[row] = 0x1230;  // e.g. a sweep result on another build
    CHECK(n.Exists(h));
    GameNatives noBase(nullptr, &Log);
    CHECK(!noBase.Exists(h));
    shvi_ps5_native_state[row] = SHVI_NATIVE_UNCHECKED;
    CHECK(!n.Exists(h));
    shvi_ps5_native_off[row] = 0;
}

}  // namespace

int main() {
    TestFind();
    TestGateAndCall();
    TestBoundOffset();
    if (g_fail) {
        std::printf("%d PS5 natives test(s) FAILED\n", g_fail);
        return 1;
    }
    std::printf("all PS5 natives tests passed\n");
    return 0;
}
