// Host tests for resolving a game build (platforms/ps5/payload/resolve.h): natives by hint, then by the
// sweep; "native:NAME" anchors that wait for the sweep; one pass shared by the sweep and the scanner.
//
// With SHVI_PS5_GAME_ELF=<game_prospero_master.elf> it also runs the loader's exact resolution against the
// real image three ways: hints on (the fast path), a forced pass (every hint cross-checked), and EVERY hint
// ignored (what an unknown build looks like). The third must bind every native and resolve every PS5 target
// to the same values as the first: the proof that neither the native table nor the signature set needs an
// address table.
#include "game_profile.h"
#include "natives_ps5.h"
#include "resolve.h"
#include "targets_ps5.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {
int g_fail = 0;
#define CHECK(c)                                                    \
    do {                                                            \
        if (!(c)) {                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++g_fail;                                               \
        }                                                           \
    } while (0)

// A sparse image: segments at RVAs, read through an absolute base. A read must lie inside one segment.
struct Image {
    std::uint64_t base = 0x40000000ull;
    struct Seg {
        std::uint64_t rva;
        std::vector<std::uint8_t> bytes;
    };
    std::vector<Seg> segs;
};
int ImageRead(void* ctx, std::uint64_t addr, void* buf, std::size_t n) {
    auto* im = static_cast<Image*>(ctx);
    if (addr < im->base) return -1;
    std::uint64_t rva = addr - im->base;
    for (const auto& s : im->segs) {
        if (rva >= s.rva && rva - s.rva <= s.bytes.size() && n <= s.bytes.size() - (rva - s.rva)) {
            std::memcpy(buf, s.bytes.data() + (rva - s.rva), n);
            return 0;
        }
    }
    return -1;
}

std::string g_log;
void CapLog(void*, const char* line) {
    g_log += line;
    g_log += '\n';
}

// ---- synthetic -------------------------------------------------------------------------------------------

// handler at `at`: push rbp; mov rbp,rsp; push rbx; push rax; cmp [rdi+10h],0; mov rbx,rdi; js rel32 -> cold
// block (mov rax,[rbx]; movabs rcx, id; mov [rax],rcx). Returns the offset just past the js.
std::uint32_t PutHandler(std::vector<std::uint8_t>& t, std::uint32_t at, std::uint32_t cold, std::uint64_t id) {
    static const std::uint8_t pro[] = {0x55, 0x48, 0x89, 0xE5, 0x53, 0x50, 0x83, 0x7F, 0x10, 0x00, 0x48, 0x89, 0xFB};
    std::memcpy(&t[at], pro, sizeof pro);
    std::uint32_t js = at + sizeof pro;
    t[js] = 0x0F;
    t[js + 1] = 0x88;
    std::int32_t rel = static_cast<std::int32_t>(cold - (js + 6));
    std::memcpy(&t[js + 2], &rel, 4);
    static const std::uint8_t c[] = {0x48, 0x8B, 0x03, 0x48, 0xB9};
    std::memcpy(&t[cold], c, sizeof c);
    std::memcpy(&t[cold + 5], &id, 8);
    return js + 6;
}

const shvi_scan_target kSynthTargets[] = {
    {"thing", {{"48 63 05 ? ? ? ?", {SHVI_ADD(3), SHVI_RIP(0)}, "native:NATIVE_B", 0x40, 0, "via NATIVE_B"}}, 1, nullptr},
    {"fn", {{"F3 F3 F3 F3 55", {{0}}, nullptr, 0, 0x0800, "a hinted scan"}}, 1, nullptr},
};

struct Synth {
    Image im;
    std::vector<shvi_ps5_native_row> rows;
};
Synth MakeSynth() {
    Synth s;
    std::vector<std::uint8_t> t(0x4000, 0xCC);
    PutHandler(t, 0x100, 0x3000, 0xAAAA000000000001ull);
    std::uint32_t after = PutHandler(t, 0x400, 0x3100, 0xBBBB000000000002ull);
    const std::uint8_t mov[] = {0x48, 0x63, 0x05};
    std::memcpy(&t[after], mov, 3);  // movsxd rax, [rip+g] -> 0x3800
    std::int32_t rel = static_cast<std::int32_t>(0x3800 - (after + 7));
    std::memcpy(&t[after + 3], &rel, 4);
    const std::uint8_t fn[] = {0xF3, 0xF3, 0xF3, 0xF3, 0x55};
    std::memcpy(&t[0x800], fn, sizeof fn);
    s.im.segs.push_back({0, t});
    shvi_ps5_native_row a{shvi_vi_name_hash32("NATIVE_A"), 0x100, 0xAAAA000000000001ull};
    shvi_ps5_native_row b{shvi_vi_name_hash32("native_b"), 0x400, 0xBBBB000000000002ull};  // case-insensitive
    shvi_ps5_native_row c{shvi_vi_name_hash32("NATIVE_GONE"), 0x700, 0xCCCC000000000003ull};
    s.rows = {a, b, c};
    std::sort(s.rows.begin(), s.rows.end(), [](auto& x, auto& y) { return x.hash < y.hash; });
    return s;
}
int RowOf(const Synth& s, std::uint64_t id) {
    for (std::size_t i = 0; i < s.rows.size(); ++i)
        if (s.rows[i].id == id) return static_cast<int>(i);
    return -1;
}

shvi_resolve_io Io(Image& im, std::uint64_t limit) {
    shvi_resolve_io io{};
    io.base = im.base;
    io.text_limit = limit;
    io.rd = &ImageRead;
    io.rctx = &im;
    io.log = &CapLog;
    io.chunk = 0x1000;
    return io;
}

void TestSynthetic() {
    Synth s = MakeSynth();
    const std::uint32_t n = static_cast<std::uint32_t>(s.rows.size());
    std::vector<std::uint8_t> state(n);
    std::vector<std::uint32_t> off(n);
    shvi_resolve_stats st{};
    const int a = RowOf(s, 0xAAAA000000000001ull), b = RowOf(s, 0xBBBB000000000002ull),
              c = RowOf(s, 0xCCCC000000000003ull);

    // hints: A and B bind at their hints; C's id is nowhere, so the pass runs (and finds nothing for it)
    auto io = Io(s.im, 0x4000);
    shvi_scanner* sc = shvi_resolve_game(s.rows.data(), n, state.data(), off.data(), kSynthTargets, 2, &io, &st);
    CHECK(sc != nullptr);
    CHECK(st.by_hint == 2 && st.by_sweep == 0 && st.absent == 1);
    CHECK(st.walked == 1 && st.covered == 0x4000 && st.handlers == 2);
    CHECK(state[a] == SHVI_NATIVE_BOUND && off[a] == 0x100);
    CHECK(state[b] == SHVI_NATIVE_BOUND && off[b] == 0x400);
    CHECK(state[c] == SHVI_NATIVE_REFUSED && off[c] == 0);
    CHECK(shvi_scanner_value(sc, "thing") == s.im.base + 0x3800);
    CHECK(shvi_scanner_value(sc, "fn") == s.im.base + 0x800);
    CHECK(st.targets_deferred == 0 && st.targets_missing == 0);
    shvi_scanner_free(sc);

    // every hint holds (C removed): nothing beyond the small windows is read
    std::vector<shvi_ps5_native_row> two;
    for (auto& r : s.rows)
        if (r.id != 0xCCCC000000000003ull) two.push_back(r);
    sc = shvi_resolve_game(two.data(), 2, state.data(), off.data(), kSynthTargets, 2, &io, &st);
    CHECK(st.by_hint == 2 && st.walked == 0);
    CHECK(shvi_scanner_value(sc, "thing") == s.im.base + 0x3800);
    shvi_scanner_free(sc);

    // a moved build: B's hint is stale -> B binds by sweep, and "thing" (anchored on B) waits for it
    s.rows[b].rva = 0x500;
    sc = shvi_resolve_game(s.rows.data(), n, state.data(), off.data(), kSynthTargets, 2, &io, &st);
    CHECK(st.by_hint == 1 && st.by_sweep == 1 && st.walked == 1);
    CHECK(state[b] == SHVI_NATIVE_BOUND && off[b] == 0x400);
    CHECK(shvi_scanner_value(sc, "thing") == s.im.base + 0x3800);
    CHECK(st.targets_deferred == 1);
    shvi_scanner_free(sc);

    // no hints at all: same bindings, same targets
    io.ignore_hints = 1;
    sc = shvi_resolve_game(s.rows.data(), n, state.data(), off.data(), kSynthTargets, 2, &io, &st);
    CHECK(st.by_hint == 0 && st.by_sweep == 2 && st.absent == 1);
    CHECK(off[a] == 0x100 && off[b] == 0x400);
    const shvi_scan_hit* h = shvi_scanner_find(sc, "fn");
    CHECK(h && h->value == s.im.base + 0x800 && h->how == SHVI_SCAN_BY_SCAN);
    CHECK(shvi_scanner_value(sc, "thing") == s.im.base + 0x3800);
    shvi_scanner_free(sc);

    // forced pass on good hints: cross-checked, no disagreement
    s.rows[b].rva = 0x400;
    io.ignore_hints = 0;
    io.force_pass = 1;
    sc = shvi_resolve_game(two.data(), 2, state.data(), off.data(), kSynthTargets, 2, &io, &st);
    CHECK(st.walked == 1 && st.by_hint == 2 && st.disagree == 0);
    shvi_scanner_free(sc);
}

// ---- the real image --------------------------------------------------------------------------------------

bool LoadElf(const char* path, Image& im) {
    std::FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    std::vector<std::uint8_t> elf;
    std::uint8_t tmp[1 << 16];
    for (std::size_t r; (r = std::fread(tmp, 1, sizeof tmp, f)) > 0;) elf.insert(elf.end(), tmp, tmp + r);
    std::fclose(f);
    if (elf.size() < 0x40) return false;
    auto rd = [&](std::size_t o, auto& v) { std::memcpy(&v, elf.data() + o, sizeof v); };
    std::uint64_t phoff = 0;
    std::uint16_t phnum = 0;
    rd(0x20, phoff);
    rd(0x38, phnum);
    for (std::uint16_t i = 0; i < phnum; ++i) {
        std::size_t ph = phoff + i * 56u;
        if (ph + 56 > elf.size()) break;
        std::uint32_t type;
        std::uint64_t off, vaddr, filesz, memsz;
        rd(ph, type);
        rd(ph + 8, off);
        rd(ph + 16, vaddr);
        rd(ph + 32, filesz);
        rd(ph + 40, memsz);
        if (type != 1 || off + filesz > elf.size()) continue;  // PT_LOAD
        Image::Seg s{vaddr, std::vector<std::uint8_t>(elf.begin() + off, elf.begin() + off + filesz)};
        s.bytes.resize(memsz);  // .bss reads as zeros
        im.segs.push_back(std::move(s));
    }
    return !im.segs.empty() && im.segs.front().rva == 0;
}

struct Run {
    shvi_resolve_stats st{};
    std::vector<std::uint8_t> state;
    std::vector<std::uint32_t> off;
    std::vector<shvi_scan_hit> hits;  // per target; value 0 = unresolved
    shvi_ps5_game_profile prof{};     // what the loader would write (shvi_ps5_targets_apply)
    double ms = 0;
};

// Every profile field the signature set owns, against the analysed build's values (the RVA macros that
// were the profile's source before). `prof` is relative to `base`.
void CheckProfile(const shvi_ps5_game_profile& p, std::uint64_t base, const char* run) {
    struct Want {
        const char* field;
        std::uint64_t got, want;
    } w[] = {
        {"native_disable_control", p.native_disable_control, base + SHVI_PS5_RVA_DISABLE_CONTROL},
        {"tick_callsite", p.tick_callsite, base + SHVI_PS5_RVA_TICK_ANCHOR + 0x2B},
        {"tick_return", p.tick_return, base + SHVI_PS5_RVA_TICK_ANCHOR + 0x30},
        {"frame_count", p.frame_count, base + SHVI_PS5_RVA_FRAME_COUNT},
        {"script_call", p.script_call, base + SHVI_PS5_RVA_SCRIPT_CALL},
        {"tls_cur_thread", static_cast<std::uint64_t>(p.tls_cur_thread),
         static_cast<std::uint64_t>(-static_cast<std::int64_t>(SHVI_PS5_TLS_CUR_THREAD))},
        {"script_heap_enter", p.script_heap_enter, base + SHVI_PS5_RVA_HEAP_ENTER},
        {"script_heap_leave", p.script_heap_leave, base + SHVI_PS5_RVA_HEAP_LEAVE},
        {"script_pin", p.script_pin, base + SHVI_PS5_RVA_SCRIPT_PIN},
        {"script_unpin", p.script_unpin, base + SHVI_PS5_RVA_SCRIPT_UNPIN},
        {"script_link_patch", p.script_link_patch, base + SHVI_PS5_RVA_LINK_PATCH},
        {"script_store", p.script_store, base + SHVI_PS5_RVA_SCRIPT_STORE},
        {"pad_got_slot", p.pad_got_slot, base + SHVI_PS5_RVA_PAD_GOT_SLOT},
        {"gfx_create_object", p.gfx_create_object, base + SHVI_PS5_RVA_GFX_CREATE_OBJECT},
        {"gfx_set_member", p.gfx_set_member, base + SHVI_PS5_RVA_GFX_SET_MEMBER},
        {"gfx_get_member", p.gfx_get_member, base + SHVI_PS5_RVA_GFX_GET_MEMBER},
        {"gfx_invoke", p.gfx_invoke, base + SHVI_PS5_RVA_GFX_INVOKE},
        {"flip_buffer_table", p.flip_buffer_table, base + SHVI_PS5_RVA_FLIP_BUFFER_TABLE},
        {"flip_buffer_count", p.flip_buffer_count, base + SHVI_PS5_RVA_FLIP_BUFFER_COUNT},
        {"flip_current_index", p.flip_current_index, base + SHVI_PS5_RVA_FLIP_CURRENT_INDEX},
        {"flip_dims", p.flip_dims, base + SHVI_PS5_RVA_FLIP_DIMS},
        // the GPU overlay's script-graphics list (memory gta6-script-gfx-list; the native at 0x6B7F5F0)
        {"native_lock", p.native_lock, base + 0xE6B6F10},
        {"native_lock_acquire", p.native_lock_acquire, base + 0x1050},
        {"native_lock_release", p.native_lock_release, base + 0x1000},
        {"txd_lookup", p.txd_lookup, base + 0x6BA2B50},
        {"gfx_list", p.gfx_list, base + 0xC342EE0},
        {"gfx_list_index", p.gfx_list_index, base + 0xE6B6FE8},
    };
    for (const auto& x : w) {
        if (x.got != x.want) {
            ++g_fail;
            std::printf("FAIL %s: %s = %#llx, want %#llx\n", run, x.field, static_cast<unsigned long long>(x.got),
                        static_cast<unsigned long long>(x.want));
        }
    }
    CHECK(p.hud_manager_ptr == 0 && p.hud_movie_root == 0);  // not owned: left as the fill made them
}
Run Resolve(Image& im, int ignoreHints, int forcePass) {
    Run r;
    const std::uint32_t n = shvi_ps5_native_count;
    r.state.resize(n);
    r.off.resize(n);
    auto io = Io(im, SHVI_PS5_SWEEP_LIMIT);  // as the loader: past the end of text is fine
    io.chunk = 1u << 20;
    io.ignore_hints = ignoreHints;
    io.force_pass = forcePass;
    g_log.clear();
    auto t0 = std::chrono::steady_clock::now();
    shvi_scanner* sc = shvi_resolve_game(shvi_ps5_native_rows, n, r.state.data(), r.off.data(), shvi_ps5_targets,
                                         shvi_ps5_target_count, &io, &r.st);
    r.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    CHECK(sc != nullptr);
    for (int i = 0; i < shvi_ps5_target_count; ++i) {
        const shvi_scan_hit* h = shvi_scanner_find(sc, shvi_ps5_targets[i].name);
        r.hits.push_back(h ? *h : shvi_scan_hit{});
    }
    shvi_profile_fill(&r.prof, im.base);
    shvi_ps5_targets_apply(sc, &r.prof);
    shvi_scanner_free(sc);
    return r;
}

void TestGameElf() {
    const char* path = std::getenv("SHVI_PS5_GAME_ELF");
    if (!path || !*path) {
        std::printf("  (resolution against the game ELF skipped: set SHVI_PS5_GAME_ELF)\n");
        return;
    }
    Image im;
    CHECK(LoadElf(path, im));
    if (im.segs.empty()) return;
    const std::uint32_t n = shvi_ps5_native_count;

    Run fast = Resolve(im, 0, 0);
    CHECK(fast.st.by_hint == n && fast.st.walked == 0 && fast.st.targets_deferred == 0);
    for (std::uint32_t i = 0; i < n; ++i) CHECK(fast.off[i] == shvi_ps5_native_rows[i].rva);
    // every target resolves, by its hint or its native anchor (no pass), to the analysed build's value
    for (int i = 0; i < shvi_ps5_target_count; ++i) {
        CHECK(fast.hits[i].value != 0);
        CHECK(fast.hits[i].how == SHVI_SCAN_BY_HINT || fast.hits[i].how == SHVI_SCAN_BY_ANCHOR);
    }
    CheckProfile(fast.prof, im.base, "hints");
    if (g_fail) std::printf("%s", g_log.c_str());

    Run forced = Resolve(im, 0, 1);
    CHECK(forced.st.walked == 1 && forced.st.disagree == 0);
    CHECK(forced.st.handlers >= static_cast<long>(n));
    if (forced.st.disagree) std::printf("%s", g_log.c_str());

    Run blind = Resolve(im, 1, 0);
    CHECK(blind.st.by_hint == 0 && blind.st.by_sweep == n && blind.st.absent == 0 && blind.st.ambiguous == 0);
    std::uint32_t same = 0;
    for (std::uint32_t i = 0; i < n; ++i) same += blind.off[i] == shvi_ps5_native_rows[i].rva;
    CHECK(same == n);
    for (int i = 0; i < shvi_ps5_target_count; ++i) {
        CHECK(blind.hits[i].value == fast.hits[i].value);
        if (blind.hits[i].value != fast.hits[i].value)
            std::printf("  target %s: hints %#llx, blind %#llx\n", shvi_ps5_targets[i].name,
                        static_cast<unsigned long long>(fast.hits[i].value),
                        static_cast<unsigned long long>(blind.hits[i].value));
    }
    CHECK(blind.st.targets_missing == 0);
    CheckProfile(blind.prof, im.base, "no hints");
    if (blind.st.targets_missing || same != n) std::printf("%s", g_log.c_str());

    std::printf("  %s: hints %.0f ms (no pass) | forced pass %.0f ms, %ld handlers, 0x%llx bytes, %u disagree | "
                "no hints %.0f ms: %u/%u natives at their RVA, %d/%d targets equal\n",
                path, fast.ms, forced.ms, forced.st.handlers, static_cast<unsigned long long>(forced.st.covered),
                forced.st.disagree, blind.ms, same, n, shvi_ps5_target_count, shvi_ps5_target_count);
}
}  // namespace

int main() {
    TestSynthetic();
    TestGameElf();
    if (g_fail) {
        std::printf("%d resolve test(s) FAILED\n", g_fail);
        return 1;
    }
    std::printf("all resolve tests passed\n");
    return 0;
}
