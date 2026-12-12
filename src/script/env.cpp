#include "env.h"
#include "code_api.h"
#include "guard.h"

#include "hash.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace shvi::script {

// ------------------------------------------------------------------ handles
std::int32_t HandleTable::Intern(const shvi_entity_ref& r) {
    if (!r.lo && !r.hi) return 0;
    auto key = std::make_pair(r.lo, r.hi);
    auto it = index_.find(key);
    if (it != index_.end()) return it->second;
    refs_.push_back(r);
    const std::int32_t id = static_cast<std::int32_t>(refs_.size());
    index_.emplace(key, id);
    return id;
}

shvi_entity_ref HandleTable::Lookup(std::int64_t handle) const {
    if (handle <= 0 || static_cast<std::size_t>(handle) > refs_.size()) return shvi_entity_ref{0, 0};
    return refs_[static_cast<std::size_t>(handle - 1)];
}

// ------------------------------------------------------------------ models
ModelRegistry::ModelRegistry() {
    static const char* const kNames[] = {
#include "model_names.inc"
    };
    byJoaat_.reserve(sizeof(kNames) / sizeof(kNames[0]) * 2);
    for (const char* n : kNames) byJoaat_.emplace(Joaat(n), Mm3(n));
}

std::uint64_t ModelRegistry::Note(std::string_view name) {
    const std::uint64_t key = Mm3(name);
    byJoaat_[Joaat(name)] = key;
    return key;
}

std::uint64_t ModelRegistry::Resolve(std::uint64_t v) const {
    if (v >> 32) return v;
    auto it = byJoaat_.find(static_cast<std::uint32_t>(v));
    return it == byJoaat_.end() ? v : it->second;
}

bool ModelRegistry::Known(std::uint64_t v) const { return (v >> 32) != 0 || byJoaat_.count(static_cast<std::uint32_t>(v)) != 0; }

// ------------------------------------------------------------------ environment
Env::Env(const shvi_api* a, std::string rt) : api(a), runtime(std::move(rt)) {
    std::size_t nc = 0, ns = 0;
    const CompatEntry* compat = CompatTable(&nc);
    const Sig* sigs = Sigs(&ns);
    functions_.reserve(nc + ns);
    for (std::size_t i = 0; i < nc; ++i) {
        Function f;
        f.name = compat[i].name;
        f.upper = compat[i].name;
        f.compat = compat[i].fn;
        byKey_.emplace(NameKey(f.name), functions_.size());
        functions_.push_back(std::move(f));
    }
    for (std::size_t i = 0; i < ns; ++i) {
        Function f;
        f.sig = &sigs[i];
        f.upper = sigs[i].name;
        f.name = PascalName(sigs[i].name);
        f.ns = sigs[i].ns;
        f.hash = shvi_engine_hash(sigs[i].name);
        auto ins = byKey_.emplace(NameKey(f.upper), functions_.size());
        f.shadowed = !ins.second && functions_[ins.first->second].compat != nullptr;
        if (!ins.second && !f.shadowed) f.shadowed = true;  // two natives with one spelling: the first keeps the global
        functions_.push_back(std::move(f));
    }
    if (api && SHVI_API_HAS(api, keyboard_register) && api->keyboard_register) api->keyboard_register(&Env::KeyThunk, this);
}

Env::~Env() { code::RemoveAllHooks(api); }

void Env::Log(const std::string& line) const {
    if (api && api->log) api->log((runtime + ": " + line).c_str());
}

std::int64_t Env::NowMs() {
    static const std::uint64_t kTimer = shvi_engine_hash("GET_GAME_TIMER");
    if (api->native_exists && api->native_exists(kTimer)) {
        api->native_init(kTimer);
        const std::uint64_t* r = api->native_call();
        // The game timer is a 32-bit millisecond counter: unwrap it into a growing 64-bit value.
        const std::uint32_t t = static_cast<std::uint32_t>(r[0]);
        if (t < lastTimer_) timerBase_ += 0x100000000ll;
        lastTimer_ = t;
        return timerBase_ + t;
    }
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

const Function* Env::Find(std::string_view name) const {
    std::size_t cut = name.rfind("::");
    if (cut != std::string_view::npos) name = name.substr(cut + 2);
    else if ((cut = name.rfind('.')) != std::string_view::npos) name = name.substr(cut + 1);
    auto it = byKey_.find(NameKey(name));
    return it == byKey_.end() ? nullptr : &functions_[it->second];
}

// ------------------------------------------------------------------ keys
void Env::KeyThunk(std::uint32_t vk, int down, void* user) { static_cast<Env*>(user)->OnKey(vk, down != 0); }

void Env::OnKey(std::uint32_t vk, bool down) {
    std::lock_guard<std::mutex> lock(keyMutex_);
    if (vk < 256) keys_[vk] = down;
    keyLog_.push_back(KeyEvent{++keySeq_, vk, down});
    while (keyLog_.size() > 256) keyLog_.pop_front();
}

std::uint64_t Env::KeyCursor() const {
    std::lock_guard<std::mutex> lock(keyMutex_);
    return keySeq_;
}

std::vector<KeyEvent> Env::KeysSince(std::uint64_t& cursor) {
    std::lock_guard<std::mutex> lock(keyMutex_);
    std::vector<KeyEvent> out;
    for (const KeyEvent& e : keyLog_)
        if (e.seq > cursor) out.push_back(e);
    cursor = keySeq_;
    return out;
}

// ------------------------------------------------------------------ calling
bool Env::Call(const Function& f, const Args& args, Args& out, std::string& err) {
    out.clear();
    if (f.compat) return f.compat(*this, args, out, err);
    return CallNative(f, args, out, err);
}

namespace {

bool IsModelNative(const char* name) { return std::strstr(name, "MODEL") != nullptr; }
// Natives whose result is a 64-bit model key.
bool ReturnsModelKey(const char* name) { return std::strcmp(name, "GET_ENTITY_MODEL") == 0 || (std::strncmp(name, "GET_", 4) == 0 && IsModelNative(name)); }

struct Scratch {
    std::uint64_t cells[3] = {};  // an out parameter's storage: a script cell is 8 bytes, a Vector3 three of them
    char kind = 'a';
};

}  // namespace

bool Env::CallNative(const Function& f, const Args& args, Args& out, std::string& err) {
    const Sig& s = *f.sig;
    NativeScope inNative(s.name);
    if (!warned_.count(f.hash) && api->native_exists && !api->native_exists(f.hash)) {
        warned_[f.hash] = true;
        Log(std::string("native ") + s.name + " is not bound in this game build: it returns zeros");
    }
    const bool modelNative = IsModelNative(s.name);
    std::uint64_t cells[40];
    std::size_t nc = 0;
    Scratch ptrs[16];
    std::size_t np = 0;
    std::vector<std::string> strings;  // c strings live until the call returns
    strings.reserve(4);
    std::size_t ai = 0;
    auto next = [&]() -> const Value& {
        static const Value nil;
        return ai < args.size() ? args[ai++] : nil;
    };
    auto fail = [&](const char* what) {
        err = std::string(s.name) + ": " + what;
        return false;
    };

    for (const char* p = s.params; *p; ++p) {
        if (nc + 3 > sizeof(cells) / sizeof(cells[0])) return fail("too many cells");
        char c = *p;
        if (c == '*') {
            c = *++p;
            if (np >= 16) return fail("too many out parameters");
            Scratch& sc = ptrs[np++];
            sc.kind = c;
            const Value& v = next();
            switch (c) {
                case 'i': sc.cells[0] = static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(v.AsInt()))); break;
                case 'u': case 'a': sc.cells[0] = static_cast<std::uint64_t>(v.kind == Value::Kind::Float ? shvi_f2u(static_cast<float>(v.f)) : static_cast<std::uint64_t>(v.AsInt())); break;
                case 'b': sc.cells[0] = v.Truthy() ? 1 : 0; break;
                case 'f': sc.cells[0] = shvi_f2u(static_cast<float>(v.AsFloat())); break;
                case 'e': {
                    shvi_entity_ref r = handles.Lookup(v.AsInt());
                    sc.cells[0] = r.lo;
                    sc.cells[1] = r.hi;
                    break;
                }
                case 'v':
                    if (v.kind == Value::Kind::Vec)
                        for (int k = 0; k < 3; ++k) sc.cells[k] = shvi_f2u(v.v[k]);
                    break;
                default: break;
            }
            cells[nc++] = shvi_p2u(sc.cells);
            continue;
        }
        switch (c) {
            case 'i': cells[nc++] = static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(next().AsInt()))); break;
            case 'u': {
                std::uint64_t v = static_cast<std::uint64_t>(next().AsInt());
                if (modelNative) v = models.Resolve(v);
                else v &= 0xFFFFFFFFull;
                cells[nc++] = v;
                break;
            }
            case 'f': cells[nc++] = shvi_f2u(static_cast<float>(next().AsFloat())); break;
            case 'b': cells[nc++] = next().Truthy() ? 1 : 0; break;
            case 'e': {
                shvi_entity_ref r = handles.Lookup(next().AsInt());
                cells[nc++] = r.lo;
                cells[nc++] = r.hi;
                break;
            }
            case 'v': {
                float xyz[3] = {0, 0, 0};
                if (ai < args.size() && args[ai].kind == Value::Kind::Vec) {
                    std::memcpy(xyz, args[ai++].v, sizeof(xyz));
                } else {
                    for (float& x : xyz) x = static_cast<float>(next().AsFloat());
                }
                cells[nc++] = static_cast<std::uint64_t>(shvi_f2u(xyz[0])) | (static_cast<std::uint64_t>(shvi_f2u(xyz[1])) << 32);
                cells[nc++] = shvi_f2u(xyz[2]);
                break;
            }
            case 'a': {
                const Value& v = next();
                if (v.kind == Value::Kind::Str) {
                    strings.push_back(v.s);
                    cells[nc++] = shvi_p2u(strings.back().c_str());
                } else if (v.kind == Value::Kind::Float) {
                    cells[nc++] = shvi_f2u(static_cast<float>(v.f));
                } else {
                    cells[nc++] = static_cast<std::uint64_t>(v.AsInt());
                }
                break;
            }
            case 's': {
                const Value& v = next();
                if (v.kind == Value::Kind::Nil) {
                    cells[nc++] = 0;
                } else {
                    strings.push_back(v.kind == Value::Kind::Str ? v.s : std::to_string(v.AsInt()));
                    cells[nc++] = shvi_p2u(strings.back().c_str());
                }
                break;
            }
            default: return fail("unknown parameter class");
        }
    }
    if (nc != s.cells) return fail("signature does not match its cell count");

    api->native_init(f.hash);
    for (std::size_t i = 0; i < nc; ++i) api->native_push64(cells[i]);
    const std::uint64_t* r = api->native_call();

    switch (s.ret[0]) {
        case '-': break;
        case 'i': out.push_back(Value::Int(static_cast<std::int32_t>(r[0]))); break;
        case 'u': out.push_back(Value::Int(ReturnsModelKey(s.name) ? static_cast<std::int64_t>(r[0]) : static_cast<std::int64_t>(static_cast<std::uint32_t>(r[0])))); break;
        case 'f': out.push_back(Value::Float(shvi_u2f(r[0]))); break;
        case 'b': out.push_back(Value::Bool((r[0] & 0xFF) != 0)); break;
        case 'e': out.push_back(Value::Int(handles.Intern(shvi_entity_ref{r[0], r[1]}))); break;
        case 'v': out.push_back(Value::Vec(shvi_u2f(r[0]), shvi_u2f(r[0] >> 32), shvi_u2f(r[1]))); break;
        case 'a': out.push_back(Value::Int(static_cast<std::int64_t>(r[0]))); break;
        case 'c': {
            int n = std::atoi(s.ret + 1);
            for (int k = 0; k < n && k < 4; ++k) out.push_back(Value::Int(static_cast<std::int64_t>(r[k])));
            break;
        }
        default: break;
    }
    for (std::size_t k = 0; k < np; ++k) {
        const Scratch& sc = ptrs[k];
        switch (sc.kind) {
            case 'i': out.push_back(Value::Int(static_cast<std::int32_t>(sc.cells[0]))); break;
            case 'u': out.push_back(Value::Int(static_cast<std::int64_t>(static_cast<std::uint32_t>(sc.cells[0])))); break;
            case 'f': out.push_back(Value::Float(shvi_u2f(sc.cells[0]))); break;
            case 'b': out.push_back(Value::Bool((sc.cells[0] & 0xFF) != 0)); break;
            case 'e': out.push_back(Value::Int(handles.Intern(shvi_entity_ref{sc.cells[0], sc.cells[1]}))); break;
            case 'v': out.push_back(Value::Vec(shvi_u2f(sc.cells[0]), shvi_u2f(sc.cells[1]), shvi_u2f(sc.cells[2]))); break;
            default: out.push_back(Value::Int(static_cast<std::int64_t>(sc.cells[0]))); break;
        }
    }
    return true;
}

}  // namespace shvi::script
