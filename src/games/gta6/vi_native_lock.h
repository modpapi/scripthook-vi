// GTA VI: the lock every script-native handler takes around its body.
//
// A handler starts with `lea r64, [rip+lock]`, `mov rcx, r64`, `call acquire` and leaves through
// `jmp release` (or a call to it). The lock is recursive: the owner's thread id is the high dword of
// its first qword (0xFFFFFFFF when free) and the recursion count is the dword at +16.
//
// When a handler faults, our SEH frame unwinds past the release. The thread that ran it then owns
// the lock for good, and every other game thread that calls a native waits for ever: the game
// stops a moment later (seen 2026-12-06: PAUSE_CLOCK faulted on a script thread with no script
// instance, the title was gone within a second). So the invoker notes the depth before a call and,
// after a fault, releases back down to it.
//
// The three addresses are read from the handlers' own code, not from fixed addresses: the lock and
// the acquire function must be the same in every sampled handler, and the release function is the
// one branch target they all share.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

namespace shvi::gta6::native_lock {

struct Site {
    std::uintptr_t lock = 0, acquire = 0;
    std::vector<std::uintptr_t> targets;  // every call/jmp rel32 target after the acquire call
};

struct Lock {
    std::uintptr_t lock = 0, acquire = 0, release = 0;
    bool Valid() const { return lock && acquire && release; }
};

// One handler. `fn` holds `avail` readable bytes of the code that runs at address `va`.
inline std::optional<Site> ParseHandler(const std::uint8_t* fn, std::size_t avail, std::uintptr_t va) {
    constexpr std::size_t kLeaWindow = 48, kCallGap = 8;
    auto rel32 = [&](std::size_t at) {
        std::int32_t r;
        std::memcpy(&r, fn + at, 4);
        return static_cast<std::intptr_t>(r);
    };
    for (std::size_t i = 0; i + 7 <= avail && i < kLeaWindow; ++i) {
        // lea r64, [rip+disp32]: REX.W (48 / 4C), 8D, modrm with mod 00 and rm 101
        if ((fn[i] != 0x48 && fn[i] != 0x4C) || fn[i + 1] != 0x8D || (fn[i + 2] & 0xC7) != 0x05) continue;
        Site s;
        s.lock = va + i + 7 + static_cast<std::uintptr_t>(rel32(i + 3));
        std::size_t j = i + 7;
        while (j + 5 <= avail && j <= i + 7 + kCallGap && fn[j] != 0xE8) ++j;
        if (j + 5 > avail || j > i + 7 + kCallGap) return std::nullopt;
        s.acquire = va + j + 5 + static_cast<std::uintptr_t>(rel32(j + 1));
        for (std::size_t k = j + 5; k + 5 <= avail; ++k) {
            if (fn[k] != 0xE8 && fn[k] != 0xE9) continue;
            std::uintptr_t t = va + k + 5 + static_cast<std::uintptr_t>(rel32(k + 1));
            if (t != s.acquire) s.targets.push_back(t);
        }
        return s;
    }
    return std::nullopt;
}

// The lock the sampled handlers agree on: all of them name the same lock and acquire function, and
// one target is branched to by at least `need` of them and by more than any other target.
inline Lock Agree(const std::vector<Site>& sites, std::size_t need = 4) {
    if (sites.size() < need) return {};
    for (const Site& s : sites)
        if (s.lock != sites[0].lock || s.acquire != sites[0].acquire) return {};
    std::uintptr_t best = 0;
    std::size_t bestCount = 0, second = 0;
    std::vector<std::uintptr_t> seen;
    for (const Site& s : sites)
        for (std::uintptr_t t : s.targets) {
            bool dup = false;
            for (std::uintptr_t u : seen) dup = dup || u == t;
            if (dup) continue;
            seen.push_back(t);
            std::size_t n = 0;
            for (const Site& o : sites) {
                bool has = false;
                for (std::uintptr_t u : o.targets) has = has || u == t;
                n += has ? 1 : 0;
            }
            if (n > bestCount) { second = bestCount; bestCount = n; best = t; }
            else if (n > second) second = n;
        }
    if (bestCount < need || bestCount == second) return {};
    return Lock{sites[0].lock, sites[0].acquire, best};
}

// How many times `thread` holds the lock now (0 when another thread or nobody owns it).
inline std::uint32_t Depth(const void* lock, std::uint32_t thread) {
    std::uint32_t owner, count;
    std::memcpy(&owner, static_cast<const std::uint8_t*>(lock) + 4, 4);
    std::memcpy(&count, static_cast<const std::uint8_t*>(lock) + 16, 4);
    return owner == thread ? count : 0;
}
inline std::uint32_t Owner(const void* lock) {
    std::uint32_t owner;
    std::memcpy(&owner, static_cast<const std::uint8_t*>(lock) + 4, 4);
    return owner;
}

}  // namespace shvi::gta6::native_lock
