// PORTABLE. The two name hashes GTA VI uses (tools/entity_names/vihash.py is the reference):
//   Joaat(name)  32-bit Jenkins one-at-a-time of the lower-cased name: text labels, weapons, most script hashes.
//   Mm3(name)    low 64 bits of MurmurHash3_x64_128, seed 0, of the lower-cased name: model keys (peds, vehicles, objects).
#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace shvi::script {

constexpr std::uint8_t Lower(char c) { return static_cast<std::uint8_t>(c >= 'A' && c <= 'Z' ? c + 32 : c); }

constexpr std::uint32_t Joaat(std::string_view s) {
    std::uint32_t h = 0;
    for (char c : s) {
        h += Lower(c);
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

namespace detail {
constexpr std::uint64_t Rotl(std::uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
constexpr std::uint64_t Fmix(std::uint64_t k) {
    k ^= k >> 33; k *= 0xFF51AFD7ED558CCDull;
    k ^= k >> 33; k *= 0xC4CEB9FE1A85EC53ull;
    return k ^ (k >> 33);
}
constexpr std::uint64_t Word(std::string_view s, std::size_t at, std::size_t n) {  // little-endian, lower-cased
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < n; ++i) v |= static_cast<std::uint64_t>(Lower(s[at + i])) << (8 * i);
    return v;
}
}  // namespace detail

constexpr std::uint64_t Mm3(std::string_view s) {
    using namespace detail;
    constexpr std::uint64_t c1 = 0x87C37B91114253D5ull, c2 = 0x4CF5AD432745937Full;
    std::uint64_t h1 = 0, h2 = 0;
    const std::size_t n = s.size(), blocks = n / 16;
    for (std::size_t b = 0; b < blocks; ++b) {
        std::uint64_t k1 = Word(s, b * 16, 8), k2 = Word(s, b * 16 + 8, 8);
        k1 *= c1; k1 = Rotl(k1, 31); k1 *= c2; h1 ^= k1;
        h1 = Rotl(h1, 27); h1 += h2; h1 = h1 * 5 + 0x52DCE729;
        k2 *= c2; k2 = Rotl(k2, 33); k2 *= c1; h2 ^= k2;
        h2 = Rotl(h2, 31); h2 += h1; h2 = h2 * 5 + 0x38495AB5;
    }
    const std::size_t tail = blocks * 16, rest = n - tail;
    if (rest > 8) { std::uint64_t k2 = Word(s, tail + 8, rest - 8); k2 *= c2; k2 = Rotl(k2, 33); k2 *= c1; h2 ^= k2; }
    if (rest > 0) { std::uint64_t k1 = Word(s, tail, rest > 8 ? 8 : rest); k1 *= c1; k1 = Rotl(k1, 31); k1 *= c2; h1 ^= k1; }
    h1 ^= n; h2 ^= n;
    h1 += h2; h2 += h1;
    h1 = Fmix(h1); h2 = Fmix(h2);
    h1 += h2;
    return h1;
}

}  // namespace shvi::script
