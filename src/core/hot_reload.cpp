#include "hot_reload.h"

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <iterator>
#include <string_view>

namespace shvi::reload {

// ------------------------------------------------------------------ directory listing
namespace {
bool EndsWithNoCase(const std::wstring& s, const std::wstring& suffix) {
    if (suffix.size() > s.size()) return false;
    return _wcsicmp(s.c_str() + (s.size() - suffix.size()), suffix.c_str()) == 0;
}
}  // namespace

std::vector<DirEntry> ListDir(const std::wstring& dir, const std::wstring& ext) {
    std::vector<DirEntry> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring name = fd.cFileName;
        if (!EndsWithNoCase(name, ext)) continue;
        FileStamp s;
        s.size = (static_cast<std::uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
        s.writeTime = (static_cast<std::uint64_t>(fd.ftLastWriteTime.dwHighDateTime) << 32) |
                      fd.ftLastWriteTime.dwLowDateTime;
        out.push_back({std::move(name), s});
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end(), [](const DirEntry& a, const DirEntry& b) { return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0; });
    return out;
}

// ------------------------------------------------------------------ watcher
Watcher::Entry& Watcher::At(const std::wstring& name) {
    for (auto& e : entries_)
        if (_wcsicmp(e.name.c_str(), name.c_str()) == 0) return e;
    entries_.push_back({name});
    return entries_.back();
}

void Watcher::Prime(const std::vector<DirEntry>& now) {
    entries_.clear();
    for (auto& d : now) {
        Entry& e = At(d.name);
        e.baseline = d.stamp;
        e.seen = d.stamp;
    }
}

std::vector<Watcher::Change> Watcher::Update(const std::vector<DirEntry>& now, std::uint64_t nowMs) {
    for (auto& d : now) At(d.name);  // files seen for the first time
    std::vector<Change> out;
    for (auto& e : entries_) {
        std::optional<FileStamp> current;
        for (auto& d : now)
            if (_wcsicmp(d.name.c_str(), e.name.c_str()) == 0) current = d.stamp;
        if (current != e.seen) {
            e.seen = current;
            e.seenSince = nowMs;
        }
        if (e.seen == e.baseline || nowMs - e.seenSince < settleMs_) continue;
        Kind k = !e.baseline ? Kind::Added : !e.seen ? Kind::Removed : Kind::Changed;
        out.push_back({k, e.name, e.seen.value_or(FileStamp{})});
    }
    // Names neither loaded nor on disk any more.
    std::erase_if(entries_, [](const Entry& e) { return !e.baseline && !e.seen; });
    return out;
}

void Watcher::Commit(const std::wstring& name, std::optional<FileStamp> stamp) {
    At(name).baseline = stamp;
    std::erase_if(entries_, [](const Entry& e) { return !e.baseline && !e.seen; });
}

// ------------------------------------------------------------------ shadow copies
namespace {
std::wstring PdbOf(const std::wstring& path) {
    auto dot = path.find_last_of(L'.');
    auto slash = path.find_last_of(L"\\/");
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) return path + L".pdb";
    return path.substr(0, dot) + L".pdb";
}

std::wstring FileName(const std::wstring& path) {
    auto slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

std::wstring Folder(const std::wstring& path) {
    auto slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

void DeleteFolder(const std::wstring& dir) {
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &f);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileW((dir + L"\\" + f.cFileName).c_str());
        } while (FindNextFileW(h, &f));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());  // fails, and stays, while a file in it is still loaded
}
}  // namespace

void ShadowStore::SweepStale() const {
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileW((root_ + L"\\*").c_str(), &d);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || d.cFileName[0] == L'.') continue;
        DeleteFolder(root_ + L"\\" + d.cFileName);
    } while (FindNextFileW(h, &d));
    FindClose(h);
}

std::wstring ShadowStore::Copy(const std::wstring& source, std::string* error) {
    CreateDirectoryW(root_.c_str(), nullptr);
    // A folder no earlier copy (of this or another run with the same pid) still uses.
    std::wstring dir;
    for (int tries = 0; tries < 64; ++tries) {
        dir = root_ + L"\\" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(++next_);
        if (CreateDirectoryW(dir.c_str(), nullptr)) break;
        dir.clear();
    }
    if (dir.empty()) {
        if (error) *error = "cannot create a copy folder (" + std::to_string(GetLastError()) + ")";
        return {};
    }
    std::wstring copy = dir + L"\\" + FileName(source);
    if (!CopyFileW(source.c_str(), copy.c_str(), FALSE)) {
        DWORD e = GetLastError();
        RemoveDirectoryW(dir.c_str());
        if (error) *error = "copy failed (" + std::to_string(e) + (e == ERROR_SHARING_VIOLATION ? ", still being written)" : ")");
        return {};
    }
    std::wstring pdb = PdbOf(source);
    if (GetFileAttributesW(pdb.c_str()) != INVALID_FILE_ATTRIBUTES)
        CopyFileW(pdb.c_str(), PdbOf(copy).c_str(), FALSE);  // optional: symbols for debuggers
    return copy;
}

void ShadowStore::Discard(const std::wstring& copy) const {
    if (copy.empty()) return;
    std::wstring dir = Folder(copy);
    // Only folders of this store: never delete anything else.
    if (dir.size() <= root_.size() || _wcsnicmp(dir.c_str(), root_.c_str(), root_.size()) != 0) return;
    DeleteFolder(dir);
}

// ------------------------------------------------------------------ module names
DWORD CopyModuleName(const std::wstring& path, wchar_t* buf, DWORD size) {
    if (!buf || size == 0) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    if (path.size() < size) {
        std::memcpy(buf, path.c_str(), (path.size() + 1) * sizeof(wchar_t));
        SetLastError(ERROR_SUCCESS);
        return static_cast<DWORD>(path.size());
    }
    std::memcpy(buf, path.c_str(), (size - 1) * sizeof(wchar_t));
    buf[size - 1] = 0;
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return size;
}

DWORD CopyModuleName(const std::string& path, char* buf, DWORD size) {
    if (!buf || size == 0) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    if (path.size() < size) {
        std::memcpy(buf, path.c_str(), path.size() + 1);
        SetLastError(ERROR_SUCCESS);
        return static_cast<DWORD>(path.size());
    }
    std::memcpy(buf, path.c_str(), size - 1);
    buf[size - 1] = 0;
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return size;
}

std::optional<std::wstring> RedirectPath(std::wstring_view path, std::wstring_view copyRoot,
                                         std::wstring_view sourceDir) {
    // <copyRoot>\<folder>\<file>  ->  <sourceDir>\<file>
    if (copyRoot.empty() || path.size() <= copyRoot.size() + 1) return std::nullopt;
    if (_wcsnicmp(path.data(), copyRoot.data(), copyRoot.size()) != 0) return std::nullopt;
    std::wstring_view rest = path.substr(copyRoot.size());
    if (rest[0] != L'\\' && rest[0] != L'/') return std::nullopt;
    rest.remove_prefix(1);
    auto slash = rest.find_first_of(L"\\/");
    if (slash == std::wstring_view::npos || slash == 0) return std::nullopt;
    std::wstring_view file = rest.substr(slash + 1);
    if (file.empty() || file.find_first_of(L"\\/") != std::wstring_view::npos) return std::nullopt;
    std::wstring out(sourceDir);
    out += L'\\';
    out += file;
    return out;
}

namespace {
using NameW = DWORD(WINAPI*)(HMODULE, LPWSTR, DWORD);
using NameA = DWORD(WINAPI*)(HMODULE, LPSTR, DWORD);
NameW g_origW = nullptr;
NameA g_origA = nullptr;
std::atomic<bool> g_installed{false};
// Set once, before the hooks are enabled; never changed after (read without a lock).
std::wstring* g_copyRoot = nullptr;
std::wstring* g_sourceDir = nullptr;

// The source path for a module loaded from a copy, else nullopt. Asks the real GetModuleFileNameW.
std::optional<std::wstring> SourceOf(HMODULE m) {
    if (!m) return std::nullopt;  // the process image: never a plugin copy
    wchar_t tmp[2048];
    DWORD n = g_origW(m, tmp, static_cast<DWORD>(std::size(tmp)));
    if (n == 0 || n >= std::size(tmp)) return std::nullopt;
    return RedirectPath(std::wstring_view(tmp, n), *g_copyRoot, *g_sourceDir);
}

DWORD WINAPI HookNameW(HMODULE m, LPWSTR buf, DWORD size) {
    auto src = SourceOf(m);
    if (!src) return g_origW(m, buf, size);
    return CopyModuleName(*src, buf, size);
}

DWORD WINAPI HookNameA(HMODULE m, LPSTR buf, DWORD size) {
    auto src = SourceOf(m);
    if (!src) return g_origA(m, buf, size);
    int n = WideCharToMultiByte(CP_ACP, 0, src->c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return g_origA(m, buf, size);
    std::string a(static_cast<std::size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_ACP, 0, src->c_str(), -1, a.data(), n, nullptr, nullptr);
    return CopyModuleName(a, buf, size);
}
}  // namespace

bool InstallModuleNameHook(const std::wstring& copyRoot, const std::wstring& sourceDir, std::string* error) {
    if (g_installed.load()) {
        if (_wcsicmp(g_copyRoot->c_str(), copyRoot.c_str()) == 0 && _wcsicmp(g_sourceDir->c_str(), sourceDir.c_str()) == 0)
            return true;
        if (error) *error = "already installed for other folders";
        return false;
    }
    HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
    void* w = kb ? reinterpret_cast<void*>(GetProcAddress(kb, "GetModuleFileNameW")) : nullptr;
    void* a = kb ? reinterpret_cast<void*>(GetProcAddress(kb, "GetModuleFileNameA")) : nullptr;
    if (!w || !a) {
        if (error) *error = "GetModuleFileNameW/A not found in kernelbase";
        return false;
    }
    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) {
        if (error) *error = std::string("MH_Initialize: ") + MH_StatusToString(st);
        return false;
    }
    g_copyRoot = new std::wstring(copyRoot);  // leaked on purpose: the hooks stay for the process
    g_sourceDir = new std::wstring(sourceDir);
    void *tw = nullptr, *ta = nullptr;
    if ((st = MH_CreateHook(w, reinterpret_cast<void*>(&HookNameW), &tw)) != MH_OK) {
        if (error) *error = std::string("GetModuleFileNameW: ") + MH_StatusToString(st);
        return false;
    }
    if ((st = MH_CreateHook(a, reinterpret_cast<void*>(&HookNameA), &ta)) != MH_OK) {
        MH_RemoveHook(w);
        if (error) *error = std::string("GetModuleFileNameA: ") + MH_StatusToString(st);
        return false;
    }
    g_origW = reinterpret_cast<NameW>(tw);
    g_origA = reinterpret_cast<NameA>(ta);
    if ((st = MH_EnableHook(w)) != MH_OK || (st = MH_EnableHook(a)) != MH_OK) {
        MH_DisableHook(w);
        MH_RemoveHook(w);
        MH_RemoveHook(a);
        if (error) *error = std::string("enable: ") + MH_StatusToString(st);
        return false;
    }
    g_installed = true;
    return true;
}

bool ModuleNameHookInstalled() { return g_installed.load(); }

}  // namespace shvi::reload
