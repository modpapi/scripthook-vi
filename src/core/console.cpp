// GENERIC. See console.h.
#include "console.h"

#include "engine/draw.h"
#include "engine_call.h"
#include "log.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <share.h>

namespace shvi::console {

namespace {

constexpr std::uint32_t kText = 0xE8EAF2FF, kDim = 0x9AA0B4FF, kAccent = 0x4FC3F7FF, kOk = 0x7CE38BFF,
                        kErr = 0xFF6B6BFF;
constexpr std::size_t kMaxLines = 500;      // scroll-back kept
constexpr std::size_t kMaxResults = 10000;  // $n kept
constexpr int kRunLinesPerTick = 64;        // console.run lines run in one tick at most
constexpr ULONGLONG kRunCheckMs = 500;

// The natives behind me, veh and here. RAGE-wide names, looked up in the native table.
constexpr const char* kPlayerPed = "PLAYER_PED_ID";
constexpr const char* kVehicleOf[] = {"GET_VEHICLE_PED_IS_USING", "GET_VEHICLE_PED_IS_IN"};
constexpr const char* kCoordsOf = "GET_ENTITY_COORDS";

bool Readable(std::uintptr_t p, std::uintptr_t* regionEnd) {
    if (p < 0x10000 || p > 0x7FFFFFFEFFFFull) return false;
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery(reinterpret_cast<void*>(p), &mi, sizeof mi) || mi.State != MEM_COMMIT) return false;
    // A guard page would lose its guard (another thread's stack could not grow): never touch one.
    if (mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    constexpr DWORD kRead = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                            PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if (!(mi.Protect & kRead)) return false;
    *regionEnd = reinterpret_cast<std::uintptr_t>(mi.BaseAddress) + mi.RegionSize;
    return true;
}

// No C++ objects in here: __try can't coexist with unwinding in one frame.
bool SehCopy(void* out, const void* in, std::size_t n) {
    __try {
        std::memcpy(out, in, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::string Hex(std::uint64_t v) {
    char b[24];
    std::snprintf(b, sizeof b, "0x%llX", static_cast<unsigned long long>(v));
    return b;
}

std::atomic<Console*> g_console{nullptr};
std::atomic<bool> g_latched{false};

}  // namespace

bool ReadMemory(std::uint64_t address, void* out, std::size_t n) {
    if (!n) return false;
    std::uintptr_t p = static_cast<std::uintptr_t>(address), end = p + n, regionEnd = 0;
    if (end < p) return false;
    while (p < end) {
        if (!Readable(p, &regionEnd)) return false;
        p = regionEnd;
    }
    return SehCopy(out, reinterpret_cast<const void*>(address), n);
}

bool ProbeString(std::uint64_t address, std::string* out) {
    std::uintptr_t regionEnd = 0;
    const auto p = static_cast<std::uintptr_t>(address);
    if (!Readable(p, &regionEnd)) return false;
    char buf[80];
    const std::size_t n = std::min<std::size_t>(sizeof buf, regionEnd - p);
    if (!SehCopy(buf, reinterpret_cast<const void*>(p), n)) return false;
    std::size_t i = 0;
    for (; i < n && buf[i]; ++i)
        if (static_cast<unsigned char>(buf[i]) < 0x20 || static_cast<unsigned char>(buf[i]) > 0x7E) return false;
    if (i < 2 || i == n) return false;  // too short, or no NUL within reach
    out->assign(buf, i);
    return true;
}

Console::Console(Env env) : env_(std::move(env)), catalog_(std::move(env_.natives)) {
    env_.natives.clear();
    trace::Options o;
    if (!env_.dir.empty()) o.logPath = env_.dir + L"\\trace.log";
    o.caller = env_.caller;
    o.probe = &ProbeString;
    trace::Configure(std::move(o));
}

// ------------------------------------------------------------------ output
void Console::Record(const std::string& s) {
    if (env_.dir.empty()) return;
    std::lock_guard<std::mutex> lock(logMu_);
    if (!log_) log_ = _wfsopen((env_.dir + L"\\console.log").c_str(), L"a", _SH_DENYNO);
    if (!log_) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::fprintf(log_, "[%04d-%02d-%02d %02d:%02d:%02d] %s\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond,
                 s.c_str());
    std::fflush(log_);
}

void Console::Print(const std::string& s, std::uint32_t rgba) {
    Record(s);  // the screen and console.log say the same
    std::lock_guard<std::mutex> lock(mu_);
    lines_.push_back({s, rgba});
    if (lines_.size() > kMaxLines) lines_.erase(lines_.begin(), lines_.begin() + 100);
    scroll_ = 0;
}

std::vector<std::string> Console::Lines() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<std::string> out;
    for (const auto& l : lines_) out.push_back(l.text);
    return out;
}

bool Console::Open() const {
    std::lock_guard<std::mutex> lock(mu_);
    return open_;
}

// ------------------------------------------------------------------ keyboard (window thread)
bool Console::KeyMessage(UINT msg, WPARAM w, LPARAM l) {
    const bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
    const bool up = msg == WM_KEYUP || msg == WM_SYSKEYUP;
    const bool chr = msg == WM_CHAR || msg == WM_SYSCHAR || msg == WM_DEADCHAR || msg == WM_SYSDEADCHAR;
    if (!down && !up && !chr) return false;
    const auto vk = static_cast<UINT>(w & 0xFF);
    // The key left of 1: VK_OEM_3 on a US layout; scan code 0x29 on every layout.
    const bool toggle = (down || up) && (vk == VK_OEM_3 || ((l >> 16) & 0x1FF) == 0x29);
    std::lock_guard<std::mutex> lock(mu_);
    if (toggle) {
        if (down && !(l & (1 << 30))) open_ = !open_;  // bit 30: auto-repeat
        if (down) swallowChar_ = true;
        return true;
    }
    if (chr && swallowChar_) {
        swallowChar_ = false;
        return true;
    }
    if (!open_) return false;
    if (chr) return true;  // text comes from the key-downs (ToUnicode)
    if (up) return false;  // key-ups pass, so no key stays held down in the game or a plugin
    if (msg == WM_SYSKEYDOWN && vk == VK_F4) return false;
    Edit(vk);
    return true;
}

void Console::SetInput(std::string s) {
    input_ = std::move(s);
    cursor_ = input_.size();
}

void Console::Edit(UINT vk) {
    const bool ctrl = GetKeyState(VK_CONTROL) & 0x8000, alt = GetKeyState(VK_MENU) & 0x8000;
    switch (vk) {
    case VK_RETURN:
        if (!input_.empty()) {
            if (history_.empty() || history_.back() != input_) history_.push_back(input_);
            queue_.push_back(input_);
        }
        histPos_ = -1;
        SetInput({});
        return;
    case VK_ESCAPE: open_ = false; return;
    case VK_BACK:
        if (cursor_) input_.erase(--cursor_, 1);
        return;
    case VK_DELETE:
        if (cursor_ < input_.size()) input_.erase(cursor_, 1);
        return;
    case VK_LEFT: if (cursor_) --cursor_; return;
    case VK_RIGHT: if (cursor_ < input_.size()) ++cursor_; return;
    case VK_HOME: cursor_ = 0; return;
    case VK_END: cursor_ = input_.size(); return;
    case VK_PRIOR: scroll_ = std::min<int>(scroll_ + 8, std::max<int>(0, static_cast<int>(lines_.size()) - 1)); return;
    case VK_NEXT: scroll_ = std::max(0, scroll_ - 8); return;
    case VK_UP:
    case VK_DOWN: {
        if (history_.empty()) return;
        const int n = static_cast<int>(history_.size());
        if (vk == VK_UP) histPos_ = histPos_ < 0 ? n - 1 : std::max(0, histPos_ - 1);
        else if (histPos_ >= 0) histPos_ = histPos_ + 1 >= n ? -1 : histPos_ + 1;
        SetInput(histPos_ < 0 ? std::string() : history_[static_cast<std::size_t>(histPos_)]);
        return;
    }
    case VK_TAB: {
        if (input_.empty() || input_.find(' ') != std::string::npos) return;  // names only: the first word
        std::string c = catalog_.Complete(input_);
        if (!c.empty()) SetInput(catalog_.ByName(c) ? c + " " : c);
        return;
    }
    default: break;
    }
    if (ctrl && !alt) {  // Ctrl+V pastes; other Ctrl shortcuts do nothing (AltGr is Ctrl+Alt: text)
        if (vk == 'V' && OpenClipboard(nullptr)) {
            if (HANDLE h = GetClipboardData(CF_UNICODETEXT))
                if (auto* wtext = static_cast<const wchar_t*>(GlobalLock(h))) {
                    char b[1024];
                    int n = WideCharToMultiByte(CP_UTF8, 0, wtext, -1, b, sizeof b, nullptr, nullptr);
                    GlobalUnlock(h);
                    std::string s(b, n > 0 ? static_cast<std::size_t>(n - 1) : 0);
                    std::replace_if(s.begin(), s.end(), [](char c) { return c == '\r' || c == '\n' || c == '\t'; }, ' ');
                    input_.insert(cursor_, s);
                    cursor_ += s.size();
                }
            CloseClipboard();
        }
        return;
    }
    BYTE state[256] = {};
    for (int k : {VK_SHIFT, VK_CONTROL, VK_MENU, VK_LSHIFT, VK_RSHIFT, VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU})
        if (GetKeyState(k) & 0x8000) state[k] = 0x80;
    if (GetKeyState(VK_CAPITAL) & 1) state[VK_CAPITAL] = 1;
    wchar_t wbuf[8];
    // Flag 4: leave the keyboard's dead-key state alone (Windows 10 1607+).
    const int n = ToUnicode(vk, MapVirtualKeyW(vk, MAPVK_VK_TO_VSC), state, wbuf, 8, 4);
    if (n <= 0) return;
    char b[32];
    const int m = WideCharToMultiByte(CP_UTF8, 0, wbuf, n, b, sizeof b, nullptr, nullptr);
    if (m <= 0 || static_cast<unsigned char>(b[0]) < 0x20 || b[0] == 0x7F) return;
    input_.insert(cursor_, b, static_cast<std::size_t>(m));
    cursor_ += static_cast<std::size_t>(m);
}

// ------------------------------------------------------------------ tick (game thread)
bool Console::Tick(bool nativesAllowed) {
    nativesAllowed_ = nativesAllowed;
    if (auto r = trace::Poll()) Print(*r, kOk);
    std::deque<std::string> q;
    {
        std::lock_guard<std::mutex> lock(mu_);
        q.swap(queue_);
    }
    for (const auto& l : q) Execute(l);
    RunFile();
    if (!Open()) return false;
    Draw();
    return true;
}

void Console::RunFile() {
    if (env_.dir.empty()) return;
    const ULONGLONG now = GetTickCount64();
    if (now >= runCheck_) {
        runCheck_ = now + kRunCheckMs;
        const std::wstring path = env_.dir + L"\\console.run";
        WIN32_FILE_ATTRIBUTE_DATA a;
        if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a) &&
            (!runSeen_ || CompareFileTime(&a.ftLastWriteTime, &runStamp_) != 0)) {
            runSeen_ = true;
            runStamp_ = a.ftLastWriteTime;
            runLines_.clear();
            runResume_ = 0;
            if (std::FILE* f = _wfsopen(path.c_str(), L"rb", _SH_DENYNO)) {
                std::string text;
                char b[4096];
                for (std::size_t n; (n = std::fread(b, 1, sizeof b, f)) > 0 && text.size() < (1u << 20);) text.append(b, n);
                std::fclose(f);
                std::size_t at = 0;
                while (at <= text.size()) {
                    std::size_t nl = text.find('\n', at);
                    std::string l = text.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
                    while (!l.empty() && (l.back() == '\r' || l.back() == ' ' || l.back() == '\t')) l.pop_back();
                    if (!l.empty()) runLines_.push_back(std::move(l));
                    if (nl == std::string::npos) break;
                    at = nl + 1;
                }
            }
            Record("console.run changed: " + std::to_string(runLines_.size()) + " lines" +
                   (nativesAllowed_ ? "" : " (they run once the game is in play)"));
        }
    }
    if (!nativesAllowed_) return;  // a session waits for the game to be in play
    for (int budget = kRunLinesPerTick; budget > 0 && !runLines_.empty() && now >= runResume_; --budget) {
        std::string l = std::move(runLines_.front());
        runLines_.pop_front();
        auto t = Tokenize(l);
        std::uint64_t ms = 0;
        if (t.size() == 2 && Upper(t[0]) == "WAIT" && ParseInt(t[1], &ms)) {
            runResume_ = now + std::min<std::uint64_t>(ms, 3600000);
            Record("> " + l);
            return;
        }
        Execute(l);
    }
}

// ------------------------------------------------------------------ commands
void Console::Execute(const std::string& raw) {
    std::string line = raw;
    while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.erase(line.begin());
    if (line.empty()) return;
    Print("> " + line, kDim);
    if (line[0] == '#') return;  // a note in console.log
    const auto t = Tokenize(line);
    if (t.empty()) return;
    const std::string cmd = Upper(t[0]);
    if (cmd == "HELP" || cmd == "?") return Help();
    if (cmd == "CLEAR") {
        std::lock_guard<std::mutex> lock(mu_);
        lines_.clear();
        return;
    }
    if (cmd == "FIND") return Find(t);
    if (cmd == "INFO") return Info(t);
    if (cmd == "PEEK") return Peek(t);
    if (cmd == "TRACE") return Trace(t);
    if (cmd == "UNTRACE") return Print(trace::Stop(), kOk);
    if (cmd == "WAIT") return Print("wait MS pauses console.run; typed here it does nothing", kDim);
    if (cmd == "CALL") {
        std::uint64_t id = 0;
        if (t.size() < 2 || !ParseInt(t[1], &id)) return Print("call 0x<id or hash> cells...", kErr);
        const NativeEntry* n = catalog_.ById(id);
        const std::uint64_t hash = n ? EngineHash(n->name) : id;
        const std::string name = n ? n->name : Hex(id);
        return CallNative(n, hash, name, std::vector<std::string>(t.size() - 2, "any"), "cells4", t, 2);
    }
    const NativeEntry* n = catalog_.ByName(t[0]);
    if (!n) {
        if (catalog_.Empty()) return Print("no native table is loaded (shvi\\natives\\<build>.json): use call 0xHASH", kErr);
        return Print("no native or command " + t[0] + " (help lists the commands)", kErr);
    }
    CallNative(n, EngineHash(n->name), n->name, EffectiveParams(*n), n->ret, t, 1);
}

void Console::Help() {
    for (const char* s : {
             "NAME args...        call a native, e.g. SET_CLOCK_TIME 12 0 0  or  GET_ENTITY_COORDS me false",
             "   args: numbers (12, -1, 0x1F, 1.5), true/false, \"text\" (its joaat for int/uint, else a pointer",
             "   to the text), me, veh, here (your position), x y z for a vector, HI:LO for an entity,",
             "   $1 $2 ... (earlier results), &0 .. &7 (a zeroed 64-byte buffer, shown after the call)",
             "call 0xID cells...  any native by its id (or a hash) with raw cells; shows 4 result cells",
             "find TEXT           natives whose name contains TEXT;  info NAME|0xID: types, id, confidence",
             "peek ADDR|$n|&n [bytes]   memory as hex (only committed, readable pages)",
             "trace NAME|PREFIX*|0xID   log the game's own calls to it into shvi\\trace.log",
             "trace count [S]     count calls to every native for S seconds (10); trace find V1 V2 ...: log",
             "   calls with one of these values in an argument or result;  trace: status;  untrace: stop",
             "# text              a note in console.log;  clear: empty the screen",
             "shvi\\console.run    runs line by line whenever it changes (wait MS pauses)",
         })
        Print(s, kDim);
}

bool Console::CallCells(std::uint64_t hash, const std::vector<std::uint64_t>& cells, std::uint64_t ret[4],
                        std::string* why) {
    std::memset(ret, 0, 4 * sizeof(std::uint64_t));
    if (!nativesAllowed_) {
        *why = "natives are off until the game is in play (and offline)";
        return false;
    }
    if (!env_.call) {
        *why = "no invoker";
        return false;
    }
    return env_.call(hash, cells, ret, why);
}

bool Console::Word(const std::string& upper, std::string_view type, std::uint64_t out[2]) {
    std::uint64_t ret[4];
    std::string why;
    auto me = [&](std::uint64_t ref[2]) {
        if (!catalog_.ByName(kPlayerPed) || !CallCells(EngineHash(kPlayerPed), {}, ret, &why)) return false;
        ref[0] = ret[0], ref[1] = ret[1];
        return ref[0] != 0 || ref[1] != 0;
    };
    std::uint64_t ped[2] = {};
    if (type == "entity" && (upper == "ME" || upper == "PLAYER")) {
        if (!me(ped)) return false;
        out[0] = ped[0], out[1] = ped[1];
        return true;
    }
    if (type == "entity" && (upper == "VEH" || upper == "VEHICLE")) {
        if (!me(ped)) return false;
        for (const char* name : kVehicleOf)
            if (catalog_.ByName(name) && CallCells(EngineHash(name), {ped[0], ped[1], 0}, ret, &why)) {
                out[0] = ret[0], out[1] = ret[1];
                return true;
            }
        return false;
    }
    if (type == "vector3" && (upper == "HERE" || upper == "POS")) {
        if (!me(ped) || !catalog_.ByName(kCoordsOf) || !CallCells(EngineHash(kCoordsOf), {ped[0], ped[1], 0}, ret, &why))
            return false;
        out[0] = ret[0], out[1] = ret[1];
        return true;
    }
    return false;
}

void Console::CallNative(const NativeEntry* n, std::uint64_t hash, const std::string& name,
                         const std::vector<std::string>& params, const std::string& ret,
                         const std::vector<std::string>& tokens, std::size_t first) {
    std::vector<std::uint64_t> cells;
    std::deque<std::string> strings;  // "text" arguments live until the call returns
    ArgEnv a;
    a.word = [this](const std::string& u, std::string_view type, std::uint64_t out[2]) { return Word(u, type, out); };
    a.results = &results_;
    a.scratch = scratch_;
    a.strings = &strings;
    std::string err;
    if (!ParseArgs(params, tokens, first, a, &cells, &err)) {
        Print(name + ": " + err, kErr);
        if (n) Print(Signature(*n), kDim);
        return;
    }
    std::uint64_t r[4];
    std::string why;
    if (!CallCells(hash, cells, r, &why)) return Print(name + ": " + why, kErr);
    const int rn = std::min(ResultCells(ret), 4);
    if (rn > 0) {
        Result res;
        res.type = ResultCells(ret) <= 4 ? ret : "cells4";
        std::memcpy(res.cells, r, sizeof r);
        res.count = rn;
        if (results_.size() >= kMaxResults) results_.erase(results_.begin(), results_.begin() + 1000);
        results_.push_back(res);
        Print("$" + std::to_string(results_.size()) + " = " + FormatResult(res.type, res.cells, &ProbeString), kOk);
    } else {
        Print("done", kOk);
    }
    for (std::size_t i = first; i < tokens.size(); ++i) {
        if (tokens[i][0] != '&') continue;
        std::uint64_t k = 0;
        if (tokens[i].size() > 1 && !ParseInt(tokens[i].substr(1), &k)) continue;
        if (k >= kScratchBuffers) continue;
        Print(tokens[i] + " = " + FormatCells({}, scratch_[k], 4, &ProbeString), kOk);
    }
}

void Console::Info(const std::vector<std::string>& t) {
    if (t.size() < 2) return Print("info NAME|0xID", kErr);
    const NativeEntry* n = catalog_.ByName(t[1]);
    std::uint64_t id = 0;
    if (!n && ParseInt(t[1], &id)) n = catalog_.ById(id);
    if (!n) return Print("no native " + t[1] + " in the table", kErr);
    Print(Signature(*n), kText);
    int cells = 0;
    for (const auto& p : EffectiveParams(*n)) cells += ParamCells(p);
    const bool bound = env_.handler && env_.handler(*n);
    char b[200];
    std::snprintf(b, sizeof b, "id 0x%016llX, rva 0x%X, %d argument cells, %d result cells; handler %s%s",
                  static_cast<unsigned long long>(n->id), n->rva, cells, ResultCells(n->ret),
                  bound ? "bound (traceable)" : "not bound or not traceable", n->deny ? "; denied by the table" : "");
    Print(b, kDim);
}

void Console::Find(const std::vector<std::string>& t) {
    if (t.size() < 2) return Print("find TEXT", kErr);
    constexpr std::size_t kShown = 40;
    auto hits = catalog_.Search(t[1], catalog_.All().size());
    for (std::size_t i = 0; i < hits.size() && i < kShown; ++i) Print(Signature(*hits[i]), kText);
    Print(std::to_string(hits.size()) + " found" + (hits.size() > kShown ? " (" + std::to_string(kShown) + " shown)" : ""),
          kDim);
}

void Console::Peek(const std::vector<std::string>& t) {
    std::uint64_t addr = 0, n = 64, k = 0;
    if (t.size() > 1 && t[1][0] == '&' && (t[1].size() == 1 || ParseInt(t[1].substr(1), &k)) && k < kScratchBuffers) {
        addr = reinterpret_cast<std::uintptr_t>(scratch_[k]);  // as it is (an argument would zero it)
    } else if (t.size() > 1 && t[1][0] == '$') {
        std::uint64_t i = 0;
        if (!ParseInt(t[1].substr(1), &i) || i < 1 || i > results_.size()) return Print("no result " + t[1], kErr);
        addr = results_[static_cast<std::size_t>(i - 1)].cells[0];
    } else if (t.size() < 2 || !ParseInt(t[1], &addr)) {
        return Print("peek 0x<address>|$n|&n [bytes]", kErr);
    }
    if (t.size() > 2) ParseInt(t[2], &n);
    n = std::clamp<std::uint64_t>(n, 1, 512);
    std::uint8_t buf[512];
    if (!ReadMemory(addr, buf, static_cast<std::size_t>(n))) return Print(Hex(addr) + ": not readable", kErr);
    for (std::uint64_t o = 0; o < n; o += 16) {
        char line[128];
        int at = std::snprintf(line, sizeof line, "+%03llX ", static_cast<unsigned long long>(o));
        for (std::uint64_t i = o; i < o + 16; ++i)
            at += i < n ? std::snprintf(line + at, sizeof line - at, " %02X", buf[i]) : std::snprintf(line + at, sizeof line - at, "   ");
        at += std::snprintf(line + at, sizeof line - at, "  ");
        for (std::uint64_t i = o; i < o + 16 && i < n; ++i)
            line[at++] = buf[i] >= 0x20 && buf[i] < 0x7F ? static_cast<char>(buf[i]) : '.';
        line[at] = 0;
        Print(line, kText);
    }
}

std::vector<trace::Target> Console::Targets(const std::vector<const NativeEntry*>& natives) const {
    std::vector<trace::Target> out;
    out.reserve(natives.size());
    for (const NativeEntry* n : natives) {
        if (n->deny) continue;
        trace::Target t;
        t.id = n->id;
        t.entry = n;
        t.handler = env_.handler ? env_.handler(*n) : nullptr;
        out.push_back(t);
    }
    return out;
}

void Console::Trace(const std::vector<std::string>& t) {
    if (t.size() == 1) return Print(trace::Status(), kOk);
    if (!nativesAllowed_) return Print("trace: only while the game is in play (and offline)", kErr);
    std::vector<const NativeEntry*> all;
    for (const auto& n : catalog_.All()) all.push_back(&n);
    const std::string sub = Upper(t[1]);
    if (sub == "COUNT") {
        std::uint64_t s = 10;
        if (t.size() > 2 && !ParseInt(t[2], &s)) return Print("trace count [seconds]", kErr);
        return Print(trace::StartCount(Targets(all), static_cast<int>(std::min<std::uint64_t>(s, 300))), kOk);
    }
    if (sub == "FIND") {
        std::vector<std::uint32_t> values;
        for (std::size_t i = 2; i < t.size(); ++i) {
            std::uint64_t v = 0;
            float f = 0;
            std::uint32_t bits = 0;
            if (ParseInt(t[i], &v)) {
                values.push_back(static_cast<std::uint32_t>(v));
            } else if (ParseFloat(t[i], &f)) {  // a float value: its bits
                std::memcpy(&bits, &f, 4);
                values.push_back(bits);
            } else {
                return Print("trace find: can't read " + t[i], kErr);
            }
        }
        return Print(trace::StartFind(Targets(all), std::move(values)), kOk);
    }
    for (std::size_t i = 1; i < t.size(); ++i) {
        auto m = catalog_.Match(t[i]);
        Print(trace::Start(Targets(m), t[i]), m.empty() ? kErr : kOk);
    }
}

// ------------------------------------------------------------------ drawing (game thread)
void Console::Draw() {
    constexpr float kH = 0.42f, kLine = 0.021f, kScale = 0.30f, kLeft = 0.01f;
    std::vector<Line> shown;
    std::string input;
    std::size_t cursor = 0;
    const int rows = static_cast<int>((kH - 0.075f) / kLine);
    {
        std::lock_guard<std::mutex> lock(mu_);
        const int last = static_cast<int>(lines_.size()) - std::min(scroll_, static_cast<int>(lines_.size()));
        const int firstRow = std::max(0, last - rows);
        shown.assign(lines_.begin() + firstRow, lines_.begin() + last);
        input = input_;
        cursor = std::min(cursor_, input_.size());
    }
    auto& d = draw::List();
    d.AddRect(0, 0, 1, kH, 0x0B0E14E8);
    d.AddRect(0, kH, 1, 0.003f, kAccent);
    d.AddText("SCRIPTHOOK VI CONSOLE", kLeft, 0.007f, kScale, kAccent, 0, draw::kFontBold);
    d.AddText("help lists the commands   Tab completes   Up/Down history   PgUp/PgDn scroll   ` or Esc closes", 0.99f,
              0.008f, kScale * 0.85f, kDim, 2);
    float y = 0.033f;
    for (const auto& l : shown) {
        d.AddText(l.text, kLeft, y, kScale, l.rgba, 0);
        y += kLine;
    }
    const float iy = kH - 0.032f;
    d.AddRect(0, iy - 0.004f, 1, 0.030f, 0x05070BFF);
    d.AddText("> " + input.substr(0, cursor) + "|" + input.substr(cursor), kLeft, iy, kScale * 1.1f, kText, 0);

    // The native being typed: its signature; while typing its name, the names that match.
    const auto t = Tokenize(input);
    if (!t.empty())
        if (const NativeEntry* n = catalog_.ByName(t[0])) d.AddText(Signature(*n), 0.99f, iy - 0.024f, kScale, kOk, 2);
    const std::string word = input.find(' ') == std::string::npos ? input : std::string();
    if (word != suggestFor_) {
        suggestFor_ = word;
        suggest_ = word.size() >= 2 && word[0] != '#' ? catalog_.Search(word, 6) : std::vector<const NativeEntry*>{};
    }
    float sy = kH + 0.006f;
    for (const NativeEntry* n : suggest_) {
        d.AddRect(0, sy, 0.6f, kLine + 0.004f, 0x0B0E14E8);
        d.AddText(Signature(*n), kLeft, sy + 0.002f, kScale, n == suggest_.front() ? kText : kDim, 0);
        sy += kLine + 0.004f;
    }
}

// ------------------------------------------------------------------ the core's console
namespace {
std::unique_ptr<Console> g_owner;
}

bool Start(Env env) {
    if (g_console.load()) return true;
    const std::wstring on = env.dir + L"\\console.on";
    if (GetFileAttributesW(on.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    const std::size_t natives = env.natives.size();
    g_owner = std::make_unique<Console>(std::move(env));
    g_console.store(g_owner.get(), std::memory_order_release);
    SHVI_LOG("console: on (shvi\\console.on); ` opens it; %zu natives by name; log shvi\\console.log", natives);
    return true;
}

bool Enabled() { return g_console.load(std::memory_order_acquire) != nullptr && !g_latched.load(); }

bool KeyMessage(UINT msg, WPARAM w, LPARAM l) {
    Console* c = g_console.load(std::memory_order_acquire);
    return c && !g_latched.load() && c->KeyMessage(msg, w, l);
}

bool Tick(bool nativesAllowed) {
    Console* c = g_console.load(std::memory_order_acquire);
    return c && !g_latched.load() && c->Tick(nativesAllowed);
}

void Latched() {
    if (g_latched.exchange(true) || !g_console.load()) return;
    trace::Stop();
}

bool WantsInputBlock() {
    Console* c = g_console.load(std::memory_order_acquire);
    return c && !g_latched.load() && c->Open();
}

}  // namespace shvi::console
