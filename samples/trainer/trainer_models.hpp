// Model names for the trainer's spawner.
//
// A GTA VI model has two hashes of the same lower-cased name:
//   joaat   32 bits. What a script writer knows a model by:  Hash model = 0xD7C0CDFF;  // cs_mandy
//   key     64 bits, the low half of MurmurHash3_x64_128. What the creation natives take.
// Neither gives the other, so going from a joaat to the key needs the name. kPedModels and
// kVehicleModels hold the known names (tools/entity_names/gen_trainer_models.py); ModelNames adds
// the names of a list file (objects: samples/trainer/trainer_names_objects.txt).
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace trainer {

using ModelKey = std::uint64_t;

struct ModelName {
    std::uint32_t hash;  // joaat(name)
    ModelKey key;        // ModelKeyOf(name)
    const char* name;
    const char* label;   // display name (vehicles), or null
    const char* group;   // vehicle class, or the ped name's prefix
};
struct NamedHash {
    std::uint32_t hash;  // joaat(name)
    const char* name;
};
#include "trainer_models.inc"

constexpr char LowerAscii(char ch) { return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch; }

// joaat of a lower-cased name: how the game hashes weapon, weather and character names.
constexpr std::uint32_t HashName32(std::string_view s) {
    std::uint32_t h = 0;
    for (char ch : s) {
        h += static_cast<std::uint8_t>(LowerAscii(ch)); h += h << 10; h ^= h >> 6;
    }
    h += h << 3; h ^= h >> 11; h += h << 15;
    return h;
}

// The 64-bit model key of a name: low half of MurmurHash3_x64_128 (seed 0) of the lower-cased name.
constexpr ModelKey ModelKeyOf(std::string_view s) {
    constexpr std::uint64_t c1 = 0x87C37B91114253D5ull, c2 = 0x4CF5AD432745937Full;
    auto rotl = [](std::uint64_t x, int r) { return (x << r) | (x >> (64 - r)); };
    auto fmix = [](std::uint64_t k) {
        k ^= k >> 33; k *= 0xFF51AFD7ED558CCDull;
        k ^= k >> 33; k *= 0xC4CEB9FE1A85EC53ull;
        return k ^ (k >> 33);
    };
    auto load = [&](std::size_t at, std::size_t n) {  // n bytes, little-endian
        std::uint64_t v = 0;
        for (std::size_t i = 0; i < n; ++i) v |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(LowerAscii(s[at + i]))) << (8 * i);
        return v;
    };
    const std::size_t n = s.size(), blocks = n / 16;
    std::uint64_t h1 = 0, h2 = 0;
    for (std::size_t b = 0; b < blocks; ++b) {
        std::uint64_t k1 = load(b * 16, 8), k2 = load(b * 16 + 8, 8);
        k1 *= c1; k1 = rotl(k1, 31); k1 *= c2; h1 ^= k1;
        h1 = rotl(h1, 27); h1 += h2; h1 = h1 * 5 + 0x52DCE729;
        k2 *= c2; k2 = rotl(k2, 33); k2 *= c1; h2 ^= k2;
        h2 = rotl(h2, 31); h2 += h1; h2 = h2 * 5 + 0x38495AB5;
    }
    const std::size_t tail = blocks * 16, left = n - tail;
    if (left > 8) {
        std::uint64_t k2 = load(tail + 8, left - 8);
        k2 *= c2; k2 = rotl(k2, 33); k2 *= c1; h2 ^= k2;
    }
    if (left) {
        std::uint64_t k1 = load(tail, left < 8 ? left : 8);
        k1 *= c1; k1 = rotl(k1, 31); k1 *= c2; h1 ^= k1;
    }
    h1 ^= n; h2 ^= n;
    h1 += h2; h2 += h1;
    h1 = fmix(h1); h2 = fmix(h2);
    return h1 + h2;
}

template <std::size_t N>
const ModelName* FindModelIn(const ModelName (&table)[N], std::uint32_t hash) {
    const ModelName* it = std::lower_bound(std::begin(table), std::end(table), hash,
                                           [](const ModelName& m, std::uint32_t h) { return m.hash < h; });
    return it != std::end(table) && it->hash == hash ? it : nullptr;
}
// A built-in ped or vehicle model by the joaat of its name, or null.
inline const ModelName* FindModel(std::uint32_t hash) {
    if (const ModelName* m = FindModelIn(kPedModels, hash)) return m;
    return FindModelIn(kVehicleModels, hash);
}
inline const ModelName* FindModelByKey(ModelKey key) {
    for (const ModelName& m : kPedModels)
        if (m.key == key) return &m;
    for (const ModelName& m : kVehicleModels)
        if (m.key == key) return &m;
    return nullptr;
}

// The built-in tables plus names added at run time (a name list file).
class ModelNames {
public:
    // One more model name; a line of a name list. Comments, blanks and names already known are skipped.
    void Add(std::string_view line) {
        std::string_view name = Token(line);
        if (name.empty() || name[0] == '#' || name[0] == ';') return;
        std::uint32_t h = HashName32(name);
        if (FindModel(h)) return;
        std::string lower(name);
        for (char& ch : lower) ch = LowerAscii(ch);
        extra_.push_back({h, ModelKeyOf(name), std::move(lower)});
        sorted_ = false;
    }
    std::size_t ExtraCount() const { return extra_.size(); }

    // joaat of a model name -> its 64-bit key, or 0 when no known name has that joaat.
    ModelKey Key(std::uint32_t hash) const {
        if (const ModelName* m = FindModel(hash)) return m->key;
        Sort();
        auto it = std::lower_bound(extra_.begin(), extra_.end(), hash, [](const Extra& e, std::uint32_t h) { return e.hash < h; });
        return it != extra_.end() && it->hash == hash ? it->key : 0;
    }
    // The name of a 64-bit key, or empty.
    std::string Name(ModelKey key) const {
        if (const ModelName* m = FindModelByKey(key)) return m->name;
        for (const Extra& e : extra_)
            if (e.key == key) return e.name;
        return {};
    }
    // "cs_mandy (0x95460BFDB3907738)" for a log line, or just the key when it has no name.
    std::string Describe(ModelKey key) const {
        char hex[24];
        std::snprintf(hex, sizeof(hex), "0x%016llX", static_cast<unsigned long long>(key));
        std::string name = Name(key);
        return name.empty() ? std::string(hex) : name + " (" + hex + ")";
    }
    // What a user writes for a model -> its key (0 for nothing):
    //   cs_mandy                 a name: its key is computed, the name does not have to be listed
    //   0xD7C0CDFF               up to 8 hex digits: the joaat of a known name (kept as it is when unknown)
    //   0x95460BFDB3907738       more digits: the key itself
    //   sultan  0x17E47FD6...    a display name followed by the key: the key is used
    ModelKey Resolve(std::string_view text) const {
        while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) text.remove_suffix(1);
        while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
        if (text.empty()) return 0;
        std::size_t k = text.rfind(" 0x");
        if (k != std::string_view::npos) text.remove_prefix(k + 1);
        if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
            const std::string digits(text.substr(2));
            const std::uint64_t v = std::strtoull(digits.c_str(), nullptr, 16);
            if (digits.size() > 8) return v;
            const ModelKey key = Key(static_cast<std::uint32_t>(v));
            return key ? key : v;
        }
        return ModelKeyOf(Token(text));
    }

private:
    struct Extra {
        std::uint32_t hash;
        ModelKey key;
        std::string name;
    };
    static std::string_view Token(std::string_view s) {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
        std::size_t end = s.find_first_of(" \t\r\n");
        return end == std::string_view::npos ? s : s.substr(0, end);
    }
    void Sort() const {
        if (sorted_) return;
        std::sort(extra_.begin(), extra_.end(), [](const Extra& a, const Extra& b) { return a.hash < b.hash; });
        sorted_ = true;
    }
    mutable std::vector<Extra> extra_;
    mutable bool sorted_ = true;
};

}  // namespace trainer
