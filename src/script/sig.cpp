#include "sig.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>

namespace shvi::script {

namespace {
const Sig kSigs[] = {
#include "natives_sig.inc"
};
constexpr std::size_t kCount = sizeof(kSigs) / sizeof(kSigs[0]);

const std::unordered_map<std::string, const Sig*>& Index() {
    static const auto idx = [] {
        std::unordered_map<std::string, const Sig*> m;
        m.reserve(kCount * 2);
        for (const Sig& s : kSigs) m.emplace(NameKey(s.name), &s);  // a spelling shared by two names keeps the first
        return m;
    }();
    return idx;
}
}  // namespace

const Sig* Sigs(std::size_t* count) {
    if (count) *count = kCount;
    return kSigs;
}

std::string PascalName(std::string_view upper) {
    std::string out;
    bool up = true;
    for (char c : upper) {
        if (c == '_') {
            if (out.empty()) out.push_back('_');
            up = true;
            continue;
        }
        if (up) out.push_back(static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c));
        else out.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c));
        up = false;
    }
    return out;
}

std::string NameKey(std::string_view name) {
    std::string k;
    k.reserve(name.size());
    for (char c : name) {
        if (c == '_') continue;
        k.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c));
    }
    return k;
}

const Sig* FindSig(std::string_view scriptName) {
    // Exact engine name first (binary search): it settles the few spellings that differ only by underscores.
    std::string exact(scriptName);
    const Sig* it = std::lower_bound(kSigs, kSigs + kCount, exact, [](const Sig& s, const std::string& n) { return std::strcmp(s.name, n.c_str()) < 0; });
    if (it != kSigs + kCount && exact == it->name) return it;
    auto f = Index().find(NameKey(scriptName));
    return f == Index().end() ? nullptr : f->second;
}

}  // namespace shvi::script
