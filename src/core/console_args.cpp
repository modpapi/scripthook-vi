// GENERIC. See console_args.h.
#include "console_args.h"

#include "engine_call.h"
#include "joaat.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace shvi::console {

namespace {

std::string Lower(std::string_view s) {
    std::string r(s);
    for (char& c : r)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return r;
}

bool IsCellsType(std::string_view t, int* n) {
    if (t.size() <= 5 || t.substr(0, 5) != "cells") return false;
    int v = 0;
    for (char c : t.substr(5)) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + (c - '0');
        if (v > 64) return false;
    }
    *n = v;
    return v > 0;
}

std::uint64_t FloatCell(float f) {
    std::uint32_t b;
    std::memcpy(&b, &f, 4);
    return b;
}

float CellFloat(std::uint64_t c) {
    auto lo = static_cast<std::uint32_t>(c);
    float f;
    std::memcpy(&f, &lo, 4);
    return f;
}

// Types whose "text" argument is its joaat rather than a pointer to the text.
bool HashLike(const std::string& t) { return t == "int" || t == "uint" || t == "hash"; }

}  // namespace

int ParamCells(std::string_view type) {
    const std::string t = Lower(type);
    int n = 0;
    if (t == "entity" || t == "vector3") return 2;
    if (IsCellsType(t, &n)) return n;
    return 1;
}

int ResultCells(std::string_view type) { return type.empty() ? 0 : ParamCells(type); }

std::vector<std::string> EffectiveParams(const NativeEntry& n) {
    int sum = 0;
    for (const auto& p : n.params) sum += ParamCells(p);
    if (n.args < 0 || (sum == n.args && (!n.params.empty() || n.args == 0))) return n.params;
    return std::vector<std::string>(static_cast<std::size_t>(n.args), "any");
}

std::string Signature(const NativeEntry& n) {
    std::string s = n.name + "(";
    auto params = EffectiveParams(n);
    for (std::size_t i = 0; i < params.size(); ++i) s += (i ? ", " : "") + (params[i].empty() ? "any" : params[i]);
    s += ")";
    if (!n.ret.empty()) s += " -> " + n.ret;
    if (!n.confidence.empty()) s += "  [" + n.confidence + "]";
    return s;
}

std::string Upper(std::string_view s) {
    std::string r(s);
    for (char& c : r)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return r;
}

// ------------------------------------------------------------------ catalog
NativeCatalog::NativeCatalog(std::vector<NativeEntry> natives) : natives_(std::move(natives)) {
    std::sort(natives_.begin(), natives_.end(),
              [](const NativeEntry& a, const NativeEntry& b) { return Upper(a.name) < Upper(b.name); });
    keys_.reserve(natives_.size());
    for (std::size_t i = 0; i < natives_.size(); ++i) {
        keys_.push_back(Upper(natives_[i].name));
        byId_.emplace(natives_[i].id, i);
        byId_.emplace(EngineHash(natives_[i].name), i);
    }
}

std::size_t NativeCatalog::LowerBound(const std::string& key) const {
    return static_cast<std::size_t>(std::lower_bound(keys_.begin(), keys_.end(), key) - keys_.begin());
}

const NativeEntry* NativeCatalog::ByName(std::string_view name) const {
    const std::string u = Upper(name);
    const std::size_t i = LowerBound(u);
    return i < keys_.size() && keys_[i] == u ? &natives_[i] : nullptr;
}

const NativeEntry* NativeCatalog::ById(std::uint64_t id) const {
    auto it = byId_.find(id);
    return it == byId_.end() ? nullptr : &natives_[it->second];
}

std::vector<const NativeEntry*> NativeCatalog::Match(std::string_view pattern) const {
    std::vector<const NativeEntry*> out;
    if (pattern.empty()) return out;
    std::uint64_t id = 0;
    if (pattern.size() > 2 && pattern[0] == '0' && (pattern[1] == 'x' || pattern[1] == 'X') && ParseInt(pattern, &id))
        if (const NativeEntry* n = ById(id)) return {n};
    std::string p = Upper(pattern);
    if (p.back() == '*') {
        p.pop_back();
        for (std::size_t i = LowerBound(p); i < keys_.size() && keys_[i].compare(0, p.size(), p) == 0; ++i)
            out.push_back(&natives_[i]);
        return out;
    }
    if (const NativeEntry* n = ByName(p)) out.push_back(n);
    return out;
}

std::vector<const NativeEntry*> NativeCatalog::Search(std::string_view text, std::size_t max) const {
    std::vector<const NativeEntry*> out;
    const std::string u = Upper(text);
    if (u.empty()) return out;
    for (std::size_t i = LowerBound(u); i < keys_.size() && out.size() < max && keys_[i].compare(0, u.size(), u) == 0; ++i)
        out.push_back(&natives_[i]);
    for (std::size_t i = 0; i < keys_.size() && out.size() < max; ++i)
        if (keys_[i].compare(0, u.size(), u) != 0 && keys_[i].find(u) != std::string::npos) out.push_back(&natives_[i]);
    return out;
}

std::string NativeCatalog::Complete(std::string_view word) const {
    const std::string u = Upper(word);
    const std::size_t first = LowerBound(u);
    std::size_t last = first;
    while (last < keys_.size() && keys_[last].compare(0, u.size(), u) == 0) ++last;
    if (first == last) return {};
    if (last - first == 1) return natives_[first].name;
    std::string common = keys_[first];
    for (std::size_t i = first + 1; i < last; ++i) {
        std::size_t k = 0;
        while (k < common.size() && k < keys_[i].size() && common[k] == keys_[i][k]) ++k;
        common.resize(k);
    }
    return common.size() > u.size() ? common : natives_[first].name;
}

// ------------------------------------------------------------------ tokens and numbers
std::vector<std::string> Tokenize(std::string_view line) {
    std::vector<std::string> t;
    std::string cur;
    bool inQuote = false;
    for (char c : line) {
        if (inQuote) {
            cur += c;
            if (c == '"') inQuote = false;
        } else if (c == '"') {
            cur += c;
            inQuote = true;
        } else if (c == ' ' || c == '\t' || c == ',' || c == '(' || c == ')' || c == '\r' || c == '\n') {
            if (!cur.empty()) t.push_back(std::move(cur)), cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) t.push_back(std::move(cur));
    return t;
}

bool ParseInt(std::string_view t, std::uint64_t* out) {
    if (t.empty() || t.size() > 40) return false;
    std::string s(t);
    const char* p = s.c_str();
    bool neg = *p == '-';
    if (neg || *p == '+') ++p;
    if (!*p || *p == '-' || *p == '+') return false;
    const bool hex = p[0] == '0' && (p[1] == 'x' || p[1] == 'X');
    if (hex && !p[2]) return false;
    char* end = nullptr;
    errno = 0;
    unsigned long long v = std::strtoull(p, &end, hex ? 16 : 10);
    if (end == p || *end || errno) return false;
    *out = neg ? static_cast<std::uint64_t>(0) - v : v;
    return true;
}

bool ParseFloat(std::string_view t, float* out) {
    if (t.empty() || t.size() > 40) return false;
    std::string s(t);
    if (s.size() > 1 && (s.back() == 'f' || s.back() == 'F') && s.find("0x") == std::string::npos) s.pop_back();
    if (s.find_first_of("xXnN") != std::string::npos) return false;  // no hex floats, inf or nan
    char* end = nullptr;
    float f = std::strtof(s.c_str(), &end);
    if (end == s.c_str() || *end) return false;
    *out = f;
    return true;
}

bool ParseBool(std::string_view t, std::uint64_t* out) {
    const std::string u = Upper(t);
    if (u == "TRUE" || u == "ON" || u == "YES") return *out = 1, true;
    if (u == "FALSE" || u == "OFF" || u == "NO") return *out = 0, true;
    return false;
}

bool Quoted(std::string_view t) { return t.size() >= 2 && t.front() == '"' && t.back() == '"'; }

// ------------------------------------------------------------------ arguments
bool ParseArgs(const std::vector<std::string>& params, const std::vector<std::string>& tokens, std::size_t first,
               const ArgEnv& env, std::vector<std::uint64_t>* cells, std::string* error) {
    std::size_t a = first;
    auto fail = [&](std::size_t k, const std::string& type, const std::string& why) {
        if (error) *error = "argument " + std::to_string(k + 1) + " (" + (type.empty() ? "any" : type) + "): " + why;
        return false;
    };
    for (std::size_t k = 0; k < params.size(); ++k) {
        const std::string type = Lower(params[k]);
        const int width = ParamCells(type);
        if (a >= tokens.size()) {
            if (error) {
                *error = "missing argument " + std::to_string(k + 1) + " (" + (type.empty() ? "any" : type) +
                         "): it takes " + std::to_string(params.size()) + " (";
                for (std::size_t i = 0; i < params.size(); ++i)
                    *error += (i ? ", " : "") + (params[i].empty() ? std::string("any") : params[i]);
                *error += ")";
            }
            return false;
        }
        const std::string& w = tokens[a];
        const std::string u = Upper(w);
        std::uint64_t two[2] = {0, 0};
        if (width > 2) return fail(k, type, "a " + type + " argument can only be given with `call`");

        // $n: an earlier result, both cells for a two-cell type.
        if (u.size() > 1 && u[0] == '$') {
            std::uint64_t i = 0;
            if (!env.results || !ParseInt(u.substr(1), &i) || i < 1 || i > env.results->size())
                return fail(k, type, "no result " + w);
            const Result& r = (*env.results)[static_cast<std::size_t>(i - 1)];
            cells->push_back(r.cells[0]);
            if (width == 2) cells->push_back(r.cells[1]);
            ++a;
            continue;
        }
        // &n: a zeroed 64-byte buffer for a native that writes through a pointer.
        if (u[0] == '&') {
            std::uint64_t i = 0;
            if (width != 1 || !env.scratch || (u.size() > 1 && !ParseInt(u.substr(1), &i)) || i >= kScratchBuffers)
                return fail(k, type, "&0 .. &7 name an out-buffer (a one-cell argument)");
            std::memset(env.scratch[i], 0, sizeof(env.scratch[i]));
            cells->push_back(reinterpret_cast<std::uintptr_t>(env.scratch[i]));
            ++a;
            continue;
        }
        if (type == "entity") {
            const std::size_t colon = w.find(':');
            if (u == "0" || u == "NULL" || u == "NONE") {
            } else if (colon != std::string::npos) {
                if (!ParseInt("0x" + w.substr(0, colon), &two[0]) || !ParseInt("0x" + w.substr(colon + 1), &two[1])) {
                    // also accept 0x-prefixed halves
                    if (!ParseInt(w.substr(0, colon), &two[0]) || !ParseInt(w.substr(colon + 1), &two[1]))
                        return fail(k, type, "can't read " + w + " (an entity is HI:LO in hex, me, veh, $n or 0)");
                }
            } else if (!env.word || !env.word(u, type, two)) {
                return fail(k, type, "can't read " + w + " (an entity is me, veh, $n, HI:LO in hex or 0)");
            }
            cells->push_back(two[0]);
            cells->push_back(two[1]);
            ++a;
            continue;
        }
        if (type == "vector3") {
            if (env.word && env.word(u, type, two)) {
                ++a;
            } else {
                float xyz[3];
                for (int i = 0; i < 3; ++i)
                    if (a + i >= tokens.size() || !ParseFloat(tokens[a + i], &xyz[i]))
                        return fail(k, type, "a vector is x y z, here or $n");
                two[0] = FloatCell(xyz[0]) | (FloatCell(xyz[1]) << 32);
                two[1] = FloatCell(xyz[2]);
                a += 3;
            }
            cells->push_back(two[0]);
            cells->push_back(two[1]);
            continue;
        }
        std::uint64_t v = 0;
        float f = 0;
        bool ok = true;
        if (type == "float") {
            ok = ParseFloat(w, &f);
            v = FloatCell(f);
        } else if (type == "bool") {
            if (ParseBool(w, &v) || ParseInt(w, &v)) v = v ? 1 : 0;
            else ok = env.word && env.word(u, type, two) && ((v = two[0] ? 1 : 0), true);
        } else if (Quoted(w)) {
            if (HashLike(type)) {
                v = Joaat(std::string_view(w).substr(1, w.size() - 2));
            } else if (env.strings) {
                env.strings->push_back(w.substr(1, w.size() - 2));
                v = reinterpret_cast<std::uintptr_t>(env.strings->back().c_str());
            } else {
                ok = false;
            }
        } else if (ParseInt(w, &v) || ParseBool(w, &v)) {
        } else if (!HashLike(type) && w.find_first_of(".fF") != std::string::npos && ParseFloat(w, &f)) {
            v = FloatCell(f);  // an `any` argument written as a float
        } else {
            ok = env.word && env.word(u, type, two);
            v = two[0];
        }
        if (!ok) return fail(k, type, "can't read " + w);
        cells->push_back(v);
        ++a;
    }
    if (a < tokens.size()) {
        if (error) *error = "too many arguments: it takes " + std::to_string(params.size());
        return false;
    }
    return true;
}

// ------------------------------------------------------------------ formatting
std::string FormatAny(std::uint64_t v, const StringProbe& probe) {
    char b[64];
    if (v <= 0xFFFF) std::snprintf(b, sizeof b, "%llu", static_cast<unsigned long long>(v));
    else std::snprintf(b, sizeof b, "0x%llX", static_cast<unsigned long long>(v));
    std::string s = b;
    std::string text;
    if (v > 0xFFFF && probe && probe(v, &text)) {
        s += " \"" + text + "\"";
    } else if (v > 0xFFFF && v <= 0xFFFFFFFF) {
        const float f = CellFloat(v);
        if (std::isfinite(f) && std::fabs(f) > 1e-4f && std::fabs(f) < 1e7f) {
            std::snprintf(b, sizeof b, " (%gf?)", f);
            s += b;
        }
    }
    return s;
}

namespace {

std::string FormatTyped(const std::string& type, const std::uint64_t* c, const StringProbe& probe) {
    char b[96];
    const auto lo = static_cast<std::uint32_t>(c[0]);
    if (type == "int") {
        std::snprintf(b, sizeof b, "%d", static_cast<std::int32_t>(lo));
    } else if (type == "uint" || type == "hash") {
        if (c[0] >> 32) std::snprintf(b, sizeof b, "0x%016llX", static_cast<unsigned long long>(c[0]));
        else if (lo <= 0xFFFF) std::snprintf(b, sizeof b, "%u", lo);
        else std::snprintf(b, sizeof b, "0x%08X", lo);
    } else if (type == "float") {
        std::snprintf(b, sizeof b, "%g", CellFloat(c[0]));
    } else if (type == "bool") {
        return (c[0] & 0xFF) ? "true" : "false";
    } else if (type == "entity") {
        if (!c[0] && !c[1]) return "none";
        std::snprintf(b, sizeof b, "%llX:%llX", static_cast<unsigned long long>(c[0]), static_cast<unsigned long long>(c[1]));
    } else if (type == "vector3") {
        std::snprintf(b, sizeof b, "(%.3f, %.3f, %.3f)", CellFloat(c[0]), CellFloat(c[0] >> 32), CellFloat(c[1]));
    } else {
        return FormatAny(c[0], probe);
    }
    return b;
}

}  // namespace

std::string FormatCells(const std::vector<std::string>& types, const std::uint64_t* cells, std::size_t count,
                        const StringProbe& probe) {
    std::string out;
    std::size_t need = 0;
    bool typed = true;
    for (const auto& t : types) {
        int n = 0;
        if (IsCellsType(Lower(t), &n)) typed = false;
        need += static_cast<std::size_t>(ParamCells(t));
    }
    if (!typed || need != count) {
        for (std::size_t i = 0; i < count; ++i) out += (i ? ", " : "") + FormatAny(cells[i], probe);
        return out;
    }
    std::size_t i = 0;
    for (std::size_t k = 0; k < types.size(); ++k) {
        const std::string t = Lower(types[k]);
        out += (k ? ", " : "") + FormatTyped(t, cells + i, probe);
        i += static_cast<std::size_t>(ParamCells(t));
    }
    return out;
}

std::string FormatResult(std::string_view type, const std::uint64_t* cells, const StringProbe& probe) {
    const int n = ResultCells(type);
    if (n == 0) return {};
    return FormatCells({std::string(type)}, cells, static_cast<std::size_t>(n), probe);
}

}  // namespace shvi::console
