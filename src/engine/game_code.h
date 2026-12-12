// GENERIC. The portable parts of ABI 1.14 (game_find, game_call): the pattern text, a scan of one
// region, and a call with integer arguments. No OS or game dependency, so every host shares them.
#pragma once
#include <shvi/shvi.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace shvi::gamecode {

struct Pattern {
    std::vector<std::uint8_t> bytes;
    std::vector<std::uint8_t> mask;  // 1 = the byte must match, 0 = any byte
};

// "48 8D 0D ? ? ? ? E8": hex bytes separated by blanks, ? (or ??) for any byte. False when the text is
// empty, has a token that is not one byte, or starts or ends with a wildcard (such a pattern says
// nothing about that byte and only makes a match ambiguous).
inline bool Parse(const char* text, Pattern* out) {
    out->bytes.clear();
    out->mask.clear();
    if (!text) return false;
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    const char* p = text;
    while (*p) {
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p) break;
        if (*p == '?') {
            ++p;
            if (*p == '?') ++p;
            out->bytes.push_back(0);
            out->mask.push_back(0);
        } else {
            const int hi = hex(p[0]);
            const int lo = hi < 0 ? -1 : hex(p[1]);
            if (lo < 0) return false;
            p += 2;
            out->bytes.push_back(static_cast<std::uint8_t>(hi * 16 + lo));
            out->mask.push_back(1);
        }
        if (*p && *p != ' ' && *p != '\t') return false;
    }
    return !out->bytes.empty() && out->mask.front() && out->mask.back();
}

// Adds the matches in [base, base + size) to *count (it stops counting at `limit`) and keeps the first
// one in *first when that is still null.
inline void Scan(const Pattern& p, const std::uint8_t* base, std::size_t size, std::uint32_t limit,
                 std::uint32_t* count, const std::uint8_t** first) {
    const std::size_t n = p.bytes.size();
    if (!base || size < n || *count >= limit) return;
    const std::uint8_t head = p.bytes[0];
    const std::uint8_t* end = base + (size - n);
    for (const std::uint8_t* at = base; at <= end; ++at) {
        at = static_cast<const std::uint8_t*>(std::memchr(at, head, static_cast<std::size_t>(end - at) + 1));
        if (!at) return;
        std::size_t i = 1;
        while (i < n && (!p.mask[i] || at[i] == p.bytes[i])) ++i;
        if (i < n) continue;
        if (!*first) *first = at;
        if (++*count >= limit) return;
    }
}

constexpr std::uint32_t kMatchLimit = 8;

// The function at `fn` with up to SHVI_CALL_MAX_ARGS integer arguments. Arguments the callee does not
// take are passed too: in both x64 conventions the caller owns them, so they are harmless.
inline std::uint64_t Call(void* fn, const std::uint64_t* args, std::uint32_t argc) {
    std::uint64_t a[SHVI_CALL_MAX_ARGS] = {};
    for (std::uint32_t i = 0; i < argc && i < SHVI_CALL_MAX_ARGS; ++i) a[i] = args[i];
    using Fn = std::uint64_t (*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t,
                                 std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t,
                                 std::uint64_t, std::uint64_t);
    return reinterpret_cast<Fn>(fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11]);
}

}  // namespace shvi::gamecode
