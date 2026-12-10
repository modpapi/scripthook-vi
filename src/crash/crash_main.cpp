// shvi_crash.exe: the crash report helper. shvi_core starts it with the game. It waits for the
// game's unhandled-exception filter to signal a crash, then writes a minidump of the game, a
// report with the faulting module and stack, copies of the logs, and shows the report.
//
// Report folder: <shvi>\crashes\<time>\ with crash.dmp, report.txt and the logs.
// Marker files in <shvi>\: crash_full_dump.on writes a full-memory dump.
#include "crash/crash_shared.h"

#include <windows.h>

#include <dbghelp.h>
#include <psapi.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <deque>
#include <optional>
#include <string>
#include <vector>

#pragma comment(lib, "dbghelp.lib")
#pragma comment(lib, "version.lib")
// Themed common controls.
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='amd64' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {

using shvi::crash::Shared;

struct Args {
    HANDLE process = nullptr;
    HANDLE mapping = nullptr;
    HANDLE request = nullptr;
    HANDLE done = nullptr;
    bool ui = true;
};

struct Module {
    std::uint64_t base;
    std::uint64_t size;
    std::wstring name;
    std::wstring path;
};

constexpr int kMaxFrames = 64;
constexpr int kLogTailLines = 40;
constexpr DWORD kExitWaitMs = 10 * 1000;

std::optional<Args> ParseArgs(int argc, wchar_t** argv) {
    Args a;
    for (int i = 1; i < argc; ++i) {
        std::wstring k = argv[i];
        if (k == L"--no-ui") {
            a.ui = false;
            continue;
        }
        if (i + 1 >= argc) return std::nullopt;
        auto h = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(_wcstoui64(argv[++i], nullptr, 10)));
        if (k == L"--process") a.process = h;
        else if (k == L"--map") a.mapping = h;
        else if (k == L"--request") a.request = h;
        else if (k == L"--done") a.done = h;
        else return std::nullopt;
    }
    if (!a.process || !a.mapping || !a.request || !a.done) return std::nullopt;
    return a;
}

std::string Narrow(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

std::string Format(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return buf;
}

bool FileExists(const std::wstring& path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring FileName(const std::wstring& path) {
    auto slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

std::vector<std::wstring> Split(const std::wstring& s, wchar_t sep) {
    std::vector<std::wstring> out;
    std::size_t start = 0;
    while (start <= s.size()) {
        std::size_t end = s.find(sep, start);
        if (end == std::wstring::npos) end = s.size();
        if (end > start) out.push_back(s.substr(start, end - start));
        start = end + 1;
    }
    return out;
}

std::wstring MakeReportDir(const std::wstring& shviDir) {
    std::wstring root = shviDir + L"\\crashes";
    CreateDirectoryW(root.c_str(), nullptr);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[64];
    swprintf_s(name, L"%04u-%02u-%02u_%02u-%02u-%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    std::wstring dir = root + L"\\" + name;
    for (int n = 2; !CreateDirectoryW(dir.c_str(), nullptr); ++n) {
        if (GetLastError() != ERROR_ALREADY_EXISTS || n > 99) return root;
        dir = root + L"\\" + name + L"_" + std::to_wstring(n);
    }
    return dir;
}

std::vector<Module> RemoteModules(HANDLE process) {
    std::vector<HMODULE> handles(1024);
    DWORD needed = 0;
    if (!EnumProcessModulesEx(process, handles.data(), static_cast<DWORD>(handles.size() * sizeof(HMODULE)),
                              &needed, LIST_MODULES_ALL))
        return {};
    handles.resize(std::min<std::size_t>(handles.size(), needed / sizeof(HMODULE)));
    std::vector<Module> out;
    for (HMODULE h : handles) {
        MODULEINFO mi{};
        wchar_t path[MAX_PATH * 2] = {};
        if (!GetModuleInformation(process, h, &mi, sizeof(mi))) continue;
        GetModuleFileNameExW(process, h, path, static_cast<DWORD>(std::size(path)));
        out.push_back({reinterpret_cast<std::uint64_t>(mi.lpBaseOfDll), mi.SizeOfImage, FileName(path), path});
    }
    return out;
}

class Labeler {
public:
    Labeler(HANDLE process, const Shared& shared, std::vector<Module> modules)
        : process_(process), shared_(shared), modules_(std::move(modules)) {}

    // module+0xoffset, with the function name when the module has a PDB.
    std::string Label(std::uint64_t addr) const {
        if (shared_.titleBase && addr >= shared_.titleBase && addr < shared_.titleBase + shared_.titleSize)
            return Format("%s+0x%llX", Narrow(shared_.titleName).c_str(), addr - shared_.titleBase);
        for (const Module& m : modules_) {
            if (addr < m.base || addr >= m.base + m.size) continue;
            std::string label = Format("%s+0x%llX", Narrow(m.name).c_str(), addr - m.base);
            return label + Symbol(addr);
        }
        return Format("0x%llX", addr);
    }

    const std::vector<Module>& Modules() const { return modules_; }

private:
    std::string Symbol(std::uint64_t addr) const {
        IMAGEHLP_MODULEW64 info{};
        info.SizeOfStruct = sizeof(info);
        if (!SymGetModuleInfoW64(process_, addr, &info) || info.SymType != SymPdb) return {};
        alignas(SYMBOL_INFOW) unsigned char buf[sizeof(SYMBOL_INFOW) + 256 * sizeof(wchar_t)] = {};
        auto* sym = reinterpret_cast<SYMBOL_INFOW*>(buf);
        sym->SizeOfStruct = sizeof(SYMBOL_INFOW);
        sym->MaxNameLen = 256;
        DWORD64 disp = 0;
        if (!SymFromAddrW(process_, addr, &disp, sym)) return {};
        return Format(" (%s+0x%llX)", Narrow(sym->Name).c_str(), disp);
    }

    HANDLE process_;
    const Shared& shared_;
    std::vector<Module> modules_;
};

std::vector<std::uint64_t> WalkStack(HANDLE process, HANDLE thread, CONTEXT context) {
    STACKFRAME64 frame{};
    frame.AddrPC.Offset = context.Rip;
    frame.AddrPC.Mode = AddrModeFlat;
    frame.AddrStack.Offset = context.Rsp;
    frame.AddrStack.Mode = AddrModeFlat;
    frame.AddrFrame.Offset = context.Rbp;
    frame.AddrFrame.Mode = AddrModeFlat;
    std::vector<std::uint64_t> out;
    while (out.size() < kMaxFrames &&
           StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, thread, &frame, &context, nullptr,
                       SymFunctionTableAccess64, SymGetModuleBase64, nullptr)) {
        if (!frame.AddrPC.Offset) break;
        out.push_back(frame.AddrPC.Offset);
    }
    return out;
}

const char* ExceptionName(DWORD code) {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "access violation";
    case EXCEPTION_BREAKPOINT: return "breakpoint";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
    case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer divide by zero";
    case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
    case EXCEPTION_IN_PAGE_ERROR: return "in-page error";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "array bounds exceeded";
    case EXCEPTION_NONCONTINUABLE_EXCEPTION: return "noncontinuable exception";
    case STATUS_HEAP_CORRUPTION: return "heap corruption";
    case 0xE06D7363: return "C++ exception";
    default: return "exception";
    }
}

std::string AccessDetail(const EXCEPTION_RECORD& r) {
    if ((r.ExceptionCode != EXCEPTION_ACCESS_VIOLATION && r.ExceptionCode != EXCEPTION_IN_PAGE_ERROR) ||
        r.NumberParameters < 2)
        return {};
    const char* op = r.ExceptionInformation[0] == 0 ? "read" : r.ExceptionInformation[0] == 1 ? "write" : "execute";
    return Format(" (%s of 0x%llX)", op, static_cast<unsigned long long>(r.ExceptionInformation[1]));
}

bool WriteDump(HANDLE process, DWORD pid, DWORD threadId, std::uint64_t exceptionPointers, const std::wstring& path,
               bool full) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    MINIDUMP_EXCEPTION_INFORMATION mei{};
    mei.ThreadId = threadId;
    mei.ExceptionPointers = reinterpret_cast<PEXCEPTION_POINTERS>(exceptionPointers);
    mei.ClientPointers = TRUE;
    auto type = static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules |
                                           MiniDumpWithHandleData | MiniDumpWithProcessThreadData |
                                           MiniDumpWithIndirectlyReferencedMemory);
    if (full) type = static_cast<MINIDUMP_TYPE>(type | MiniDumpWithFullMemory | MiniDumpWithFullMemoryInfo);
    BOOL ok = MiniDumpWriteDump(process, pid, file, type, exceptionPointers ? &mei : nullptr, nullptr, nullptr);
    CloseHandle(file);
    return ok != FALSE;
}

// Copies a file the game may still hold open for writing.
bool CopyShared(const std::wstring& from, const std::wstring& to) {
    HANDLE in = CreateFileW(from.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (in == INVALID_HANDLE_VALUE) return false;
    HANDLE out = CreateFileW(to.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) {
        CloseHandle(in);
        return false;
    }
    char buf[64 * 1024];
    DWORD n = 0;
    bool ok = true;
    while (ReadFile(in, buf, sizeof(buf), &n, nullptr) && n) {
        DWORD written = 0;
        if (!WriteFile(out, buf, n, &written, nullptr) || written != n) {
            ok = false;
            break;
        }
    }
    CloseHandle(in);
    CloseHandle(out);
    return ok;
}

std::vector<std::wstring> CopyLogs(const Shared& shared, const FILETIME& since, const std::wstring& dir) {
    std::vector<std::wstring> copied;
    std::wstring shviLog = std::wstring(shared.shviDir) + L"\\shvi.log";
    if (CopyShared(shviLog, dir + L"\\shvi.log")) copied.push_back(L"shvi.log");
    for (const auto& logDir : Split(shared.logDirs, L';')) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((logDir + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            if (CompareFileTime(&fd.ftLastWriteTime, &since) < 0) continue;
            if (CopyShared(logDir + L"\\" + fd.cFileName, dir + L"\\" + fd.cFileName))
                copied.push_back(fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return copied;
}

std::string LogTail(const std::wstring& path, int lines) {
    FILE* f = _wfsopen(path.c_str(), L"rb", _SH_DENYNO);
    if (!f) return "  (no log)\n";
    std::deque<std::string> tail;
    char buf[4096];
    while (fgets(buf, sizeof(buf), f)) {
        tail.emplace_back(buf);
        if (static_cast<int>(tail.size()) > lines) tail.pop_front();
    }
    fclose(f);
    std::string out;
    for (auto& l : tail) {
        while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
        out += "  " + l + "\n";
    }
    return out;
}

bool WriteText(const std::wstring& path, const std::string& text) {
    std::wstring tmp = path + L".tmp";
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) return false;
    fwrite(text.data(), 1, text.size(), f);
    fclose(f);
    return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE;
}

std::wstring CrLf(const std::string& text) {
    std::wstring w = Widen(text), out;
    out.reserve(w.size() + w.size() / 16);
    for (wchar_t c : w) {
        if (c == L'\n') out += L'\r';
        out += c;
    }
    return out;
}

// ------------------------------------------------------------------ window
enum : int { kIdOpen = 100, kIdCopy, kIdClose };

struct WindowData {
    std::wstring header;
    std::wstring text;
    std::wstring folder;
    HFONT ui = nullptr;
    HFONT mono = nullptr;
    HWND label = nullptr;
    HWND edit = nullptr;
    HWND buttons[3] = {};
    int dpi = 96;
};

int Scale(const WindowData& d, int v) { return MulDiv(v, d.dpi, 96); }

void CopyToClipboard(HWND hwnd, const std::wstring& text) {
    if (!OpenClipboard(hwnd)) return;
    EmptyClipboard();
    std::size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        memcpy(GlobalLock(mem), text.c_str(), bytes);
        GlobalUnlock(mem);
        if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
    }
    CloseClipboard();
}

void Layout(HWND hwnd, WindowData& d) {
    RECT rc;
    GetClientRect(hwnd, &rc);
    int pad = Scale(d, 12), bh = Scale(d, 30), lh = Scale(d, 44);
    int w = rc.right - 2 * pad;
    MoveWindow(d.label, pad, pad, w, lh, TRUE);
    MoveWindow(d.edit, pad, pad + lh, w, rc.bottom - lh - bh - 3 * pad, TRUE);
    int bw = Scale(d, 110);
    HDC dc = GetDC(hwnd);
    HGDIOBJ old = SelectObject(dc, d.ui);
    for (HWND b : d.buttons) {
        wchar_t text[64];
        int n = GetWindowTextW(b, text, static_cast<int>(std::size(text)));
        SIZE size{};
        GetTextExtentPoint32W(dc, text, n, &size);
        bw = std::max(bw, static_cast<int>(size.cx) + 2 * pad);
    }
    SelectObject(dc, old);
    ReleaseDC(hwnd, dc);
    int x = rc.right - pad - bw;
    for (int i = 2; i >= 0; --i, x -= bw + pad / 2) MoveWindow(d.buttons[i], x, rc.bottom - pad - bh, bw, bh, TRUE);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    auto* d = reinterpret_cast<WindowData*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_CREATE: {
        d = static_cast<WindowData*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(d));
        d->dpi = static_cast<int>(GetDpiForWindow(hwnd));
        d->ui = CreateFontW(-Scale(*d, 15), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                            L"Segoe UI");
        d->mono = CreateFontW(-Scale(*d, 13), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY,
                              0, L"Consolas");
        d->label = CreateWindowW(L"STATIC", d->header.c_str(), WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, nullptr,
                                 nullptr, nullptr);
        d->edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", d->text.c_str(),
                                  WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_READONLY |
                                      ES_AUTOVSCROLL | ES_AUTOHSCROLL,
                                  0, 0, 0, 0, hwnd, nullptr, nullptr, nullptr);
        const wchar_t* names[3] = {L"Open folder", L"Copy report", L"Close"};
        for (int i = 0; i < 3; ++i)
            d->buttons[i] = CreateWindowW(L"BUTTON", names[i], WS_CHILD | WS_VISIBLE | WS_TABSTOP, 0, 0, 0, 0, hwnd,
                                          reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdOpen + i)), nullptr,
                                          nullptr);
        SendMessageW(d->label, WM_SETFONT, reinterpret_cast<WPARAM>(d->ui), TRUE);
        SendMessageW(d->edit, WM_SETFONT, reinterpret_cast<WPARAM>(d->mono), TRUE);
        for (HWND b : d->buttons) SendMessageW(b, WM_SETFONT, reinterpret_cast<WPARAM>(d->ui), TRUE);
        Layout(hwnd, *d);
        return 0;
    }
    case WM_SIZE:
        if (d) Layout(hwnd, *d);
        return 0;
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case kIdOpen: ShellExecuteW(hwnd, L"open", d->folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL); return 0;
        case kIdCopy: CopyToClipboard(hwnd, d->text); return 0;
        case kIdClose: DestroyWindow(hwnd); return 0;
        }
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, w, l);
}

void ShowReport(WindowData& data) {
    WNDCLASSW wc{};
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"ShviCrashReport";
    wc.hIcon = LoadIconW(nullptr, IDI_ERROR);
    RegisterClassW(&wc);
    int scale = static_cast<int>(GetDpiForSystem());
    HWND hwnd = CreateWindowExW(WS_EX_TOPMOST, wc.lpszClassName, L"ScriptHook VI - the game crashed",
                                WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, MulDiv(960, scale, 96),
                                MulDiv(640, scale, 96), nullptr, nullptr, wc.hInstance, &data);
    if (!hwnd) return;
    ShowWindow(hwnd, SW_SHOWNORMAL);
    SetForegroundWindow(hwnd);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
}

// ------------------------------------------------------------------ report
// "1.2.3.4" from the file's version resource, or empty.
std::string FileVersionOf(const std::wstring& path) {
    DWORD size = GetFileVersionInfoSizeW(path.c_str(), nullptr);
    if (!size) return {};
    std::vector<unsigned char> data(size);
    VS_FIXEDFILEINFO* info = nullptr;
    UINT len = 0;
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data()) ||
        !VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &len) || !info)
        return {};
    return Format("%u.%u.%u.%u", HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
                  HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS));
}

// The PE header TimeDateStamp of an image in the game process, or 0.
std::uint32_t RemoteTimestamp(HANDLE process, std::uint64_t base) {
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    SIZE_T got = 0;
    if (!base || !ReadProcessMemory(process, reinterpret_cast<void*>(base), &dos, sizeof(dos), &got) ||
        dos.e_magic != IMAGE_DOS_SIGNATURE ||
        !ReadProcessMemory(process, reinterpret_cast<void*>(base + dos.e_lfanew), &nt, sizeof(nt), &got) ||
        nt.Signature != IMAGE_NT_SIGNATURE)
        return 0;
    return nt.FileHeader.TimeDateStamp;
}

std::string UtcText(std::uint32_t unixTime) {
    std::uint64_t ticks = (static_cast<std::uint64_t>(unixTime) + 11644473600ull) * 10000000ull;
    FILETIME ft{static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)};
    SYSTEMTIME t{};
    FileTimeToSystemTime(&ft, &t);
    return Format("%04u-%02u-%02u %02u:%02u UTC", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
}

// The Process, Game and Core lines. Reads the game's memory, so call it before the game exits.
std::string Versions(HANDLE process, const Shared& shared, const std::wstring& exe, DWORD pid,
                     const std::vector<Module>& modules) {
    std::string exeVersion = FileVersionOf(exe);
    std::string out = Format("Process: %s%s%s (pid %lu)\n", Narrow(FileName(exe)).c_str(),
                             exeVersion.empty() ? "" : " ", exeVersion.c_str(), pid);
    if (shared.titleName[0]) {
        out += "Game:    " + Narrow(shared.titleName);
        if (shared.titleVersion[0]) out += " " + Narrow(shared.titleVersion);
        if (std::uint32_t build = RemoteTimestamp(process, shared.titleBase)) out += Format(", build %u", build);
        out += "\n";
    }
    for (const Module& m : modules) {
        if (_wcsicmp(m.name.c_str(), L"ScriptHookVI.dll") != 0) continue;
        out += "Core:    ScriptHook VI";
        if (shared.coreVersion[0]) out += " " + Narrow(shared.coreVersion);
        if (std::uint32_t built = RemoteTimestamp(process, m.base)) out += ", built " + UtcText(built);
        out += "\n";
    }
    return out;
}

int HandleCrash(const Args& a, const Shared& shared) {
    SYSTEMTIME utc;
    GetSystemTime(&utc);
    HANDLE process = a.process;
    DWORD pid = GetProcessId(process);
    std::wstring shviDir = shared.shviDir;
    std::wstring dir = MakeReportDir(shviDir);
    bool full = FileExists(shviDir + L"\\crash_full_dump.on");
    bool dumped = WriteDump(process, pid, shared.threadId, shared.exceptionPointers, dir + L"\\crash.dmp", full);

    std::wstring symPath = shviDir + L";" + shviDir + L"\\plugins";
    SymSetOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_UNDNAME | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS);
    SymInitializeW(process, symPath.c_str(), TRUE);
    Labeler labels(process, shared, RemoteModules(process));

    EXCEPTION_POINTERS ep{};
    EXCEPTION_RECORD record{};
    CONTEXT context{};
    SIZE_T got = 0;
    bool haveException =
        ReadProcessMemory(process, reinterpret_cast<void*>(shared.exceptionPointers), &ep, sizeof(ep), &got) &&
        ReadProcessMemory(process, ep.ExceptionRecord, &record, sizeof(record), &got) &&
        ReadProcessMemory(process, ep.ContextRecord, &context, sizeof(context), &got);

    std::string cause = "unknown";
    std::string stack;
    if (haveException) {
        cause = Format("%s 0x%08lX at %s%s", ExceptionName(record.ExceptionCode), record.ExceptionCode,
                       labels.Label(reinterpret_cast<std::uint64_t>(record.ExceptionAddress)).c_str(),
                       AccessDetail(record).c_str());
        HANDLE thread = OpenThread(THREAD_ALL_ACCESS, FALSE, shared.threadId);
        auto frames = WalkStack(process, thread, context);
        if (thread) CloseHandle(thread);
        for (std::size_t i = 0; i < frames.size(); ++i)
            stack += Format("  #%-2zu %s\n", i, labels.Label(frames[i]).c_str());
    }
    std::string plugins;
    std::wstring pluginDir = shviDir + L"\\plugins\\";
    for (const Module& m : labels.Modules())
        if (_wcsnicmp(m.path.c_str(), pluginDir.c_str(), pluginDir.size()) == 0)
            plugins += "  " + Narrow(m.name) + "\n";
    SymCleanup(process);

    wchar_t exe[MAX_PATH * 2] = {};
    DWORD exeLen = static_cast<DWORD>(std::size(exe));
    QueryFullProcessImageNameW(process, 0, exe, &exeLen);
    std::string versions = Versions(process, shared, exe, pid, labels.Modules());

    // Let the game's own handlers run, then copy the logs they wrote.
    SetEvent(a.done);
    FILETIME created{}, exited{}, kernel{}, user{};
    GetProcessTimes(process, &created, &exited, &kernel, &user);
    WaitForSingleObject(process, kExitWaitMs);
    auto copied = CopyLogs(shared, created, dir);
    std::string report;
    report += "ScriptHook VI crash report\n\n";
    report += Format("Time:    %04u-%02u-%02u %02u:%02u:%02u UTC\n", utc.wYear, utc.wMonth, utc.wDay, utc.wHour,
                     utc.wMinute, utc.wSecond);
    report += versions;
    report += Format("Thread:  %lu\n", shared.threadId);
    report += "Cause:   " + cause + "\n";
    report += dumped ? Format("Dump:    crash.dmp (%s)\n", full ? "full memory" : "stacks and threads")
                     : Format("Dump:    failed (%lu)\n", GetLastError());
    report += "\nStack:\n" + (stack.empty() ? std::string("  (none)\n") : stack);
    report += "\nPlugins loaded:\n" + (plugins.empty() ? std::string("  (none)\n") : plugins);
    report += "\nLogs copied:\n";
    for (const auto& c : copied) report += "  " + Narrow(c) + "\n";
    report += Format("\nLast %d lines of shvi.log:\n", kLogTailLines) + LogTail(dir + L"\\shvi.log", kLogTailLines);
    WriteText(dir + L"\\report.txt", report);

    if (a.ui) {
        WindowData data;
        data.header = L"The game crashed. ScriptHook VI saved a crash report and a minidump.\r\nCause: " +
                      Widen(cause);
        data.text = CrLf(report);
        data.folder = dir;
        ShowReport(data);
    }
    return 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    auto args = ParseArgs(__argc, __wargv);
    if (!args) return 64;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    auto* shared = static_cast<const Shared*>(MapViewOfFile(args->mapping, FILE_MAP_READ, 0, 0, sizeof(Shared)));
    if (!shared || shared->size < sizeof(Shared) || shared->version != shvi::crash::kSharedVersion) return 65;

    HANDLE waits[] = {args->request, args->process};
    if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0) return 0;
    return HandleCrash(*args, *shared);
}
