// Integration test for plugin hot reload (src/core/hot_reload.h), no game: puts a built plugin in a
// plugins folder, loads it from a shadow copy, checks the path it reports for itself, overwrites the
// original while the copy is loaded, loads the new copy, unloads both and sweeps the copies.
//   shvi_hot_reload_test <plugin.asi>
#include "core/hot_reload.h"

#include <windows.h>

#include <cstdio>
#include <string>

using namespace shvi;

namespace {
int g_failed = 0;
void Expect(bool ok, const char* what) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_failed;
}
bool Exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
std::wstring Folder(const std::wstring& p) { return p.substr(0, p.find_last_of(L'\\')); }
}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: shvi_hot_reload_test <plugin.asi>\n");
        return 64;
    }
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring base = std::wstring(tmp) + L"shvi-hot-reload-test-" + std::to_wstring(GetCurrentProcessId());
    std::wstring plugins = base + L"\\plugins", copies = base + L"\\copies";
    CreateDirectoryW(base.c_str(), nullptr);
    CreateDirectoryW(plugins.c_str(), nullptr);
    std::wstring source = plugins + L"\\test_plugin.asi";
    Expect(CopyFileW(argv[1], source.c_str(), FALSE) != 0, "plugin placed in the plugins folder");
    // A stand-in .pdb beside it: copied along with the plugin.
    HANDLE pdb = CreateFileW((plugins + L"\\test_plugin.pdb").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    CloseHandle(pdb);

    std::string error;
    Expect(reload::InstallModuleNameHook(copies, plugins, &error), "GetModuleFileName hooked");
    Expect(reload::InstallModuleNameHook(copies, plugins, &error), "installing again for the same folders is a no-op");
    reload::ShadowStore store(copies);
    store.SweepStale();

    std::wstring copy1 = store.Copy(source, &error);
    Expect(!copy1.empty() && Exists(copy1), "first copy made");
    Expect(Exists(Folder(copy1) + L"\\test_plugin.pdb"), "the .pdb is copied next to it");
    HMODULE m1 = LoadLibraryExW(copy1.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    Expect(m1 != nullptr, "the copy loads");
    if (!m1) return 1;

    wchar_t w[MAX_PATH];
    DWORD n = GetModuleFileNameW(m1, w, MAX_PATH);
    Expect(n == source.size() && source == w, "the plugin sees its plugins-folder path (W)");
    char a[MAX_PATH], want[MAX_PATH];
    WideCharToMultiByte(CP_ACP, 0, source.c_str(), -1, want, MAX_PATH, nullptr, nullptr);
    n = GetModuleFileNameA(m1, a, MAX_PATH);
    Expect(n == strlen(want) && strcmp(a, want) == 0, "the plugin sees its plugins-folder path (A)");
    SetLastError(0);
    n = GetModuleFileNameW(m1, w, 5);
    Expect(n == 5 && wcslen(w) == 4 && GetLastError() == ERROR_INSUFFICIENT_BUFFER, "a short buffer truncates as Windows does");
    wchar_t exe[MAX_PATH];
    Expect(GetModuleFileNameW(nullptr, exe, MAX_PATH) > 0 && wcsstr(exe, L"shvi_hot_reload_test"), "the process image is untouched");
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    n = GetModuleFileNameW(k32, w, MAX_PATH);
    _wcslwr_s(w);  // the loader reports C:\WINDOWS\System32\KERNEL32.DLL
    Expect(n > 0 && wcsstr(w, L"\\system32\\kernel32.dll") != nullptr, "other modules are untouched");

    // Rebuild: the original is free to overwrite while the copy is loaded.
    Expect(CopyFileW(argv[1], source.c_str(), FALSE) != 0, "the original can be overwritten while loaded");
    std::wstring copy2 = store.Copy(source, &error);
    Expect(!copy2.empty() && Folder(copy2) != Folder(copy1), "a second copy gets its own folder");
    HMODULE m2 = LoadLibraryExW(copy2.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    Expect(m2 != nullptr && m2 != m1, "the new copy loads beside the old one");
    n = m2 ? GetModuleFileNameW(m2, w, MAX_PATH) : 0;
    Expect(n == source.size() && source == w, "the new copy reports the same plugins-folder path");

    FreeLibrary(m1);
    store.Discard(copy1);
    Expect(!Exists(Folder(copy1)), "an unloaded copy's folder is deleted");
    store.Discard(copy2);
    Expect(Exists(copy2), "a loaded copy can't be deleted (and Discard does not fail)");
    store.Discard(base + L"\\plugins\\test_plugin.asi");
    Expect(Exists(source), "Discard never deletes outside its own folder");
    if (m2) FreeLibrary(m2);
    store.SweepStale();
    Expect(!Exists(Folder(copy2)), "copies swept once unloaded");

    DeleteFileW(source.c_str());
    DeleteFileW((plugins + L"\\test_plugin.pdb").c_str());
    RemoveDirectoryW(plugins.c_str());
    RemoveDirectoryW(copies.c_str());
    RemoveDirectoryW(base.c_str());
    printf(g_failed ? "FAIL (%d)\n" : "PASS\n", g_failed);
    return g_failed ? 1 : 0;
}
