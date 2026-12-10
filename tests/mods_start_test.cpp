// Mods-folder start: a copy of ScriptHookVI.dll loaded from a folder not named shvi starts its waiting
// thread from DllMain (the log says so in <dir>\shvi\shvi.log); a copy in a folder named shvi waits for
// the proxy loader and writes nothing. No title here, so the thread just keeps waiting until exit.
// Usage: shvi_mods_start_test <ScriptHookVI.dll> <work dir>
#include <windows.h>

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

static std::string ReadText(const std::wstring& path) {
    std::ifstream f(path, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

static bool Contains(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) return 2;
    std::wstring core = argv[1], work = argv[2];
    const std::wstring mods = work + L"\\mods", proxyDir = work + L"\\game\\shvi";
    CreateDirectoryW(work.c_str(), nullptr);
    CreateDirectoryW(mods.c_str(), nullptr);
    CreateDirectoryW((work + L"\\game").c_str(), nullptr);
    CreateDirectoryW(proxyDir.c_str(), nullptr);
    DeleteFileW((mods + L"\\shvi\\shvi.log").c_str());
    DeleteFileW((proxyDir + L"\\shvi.log").c_str());
    if (!CopyFileW(core.c_str(), (mods + L"\\ScriptHookVI.dll").c_str(), FALSE) ||
        !CopyFileW(core.c_str(), (proxyDir + L"\\ScriptHookVI.dll").c_str(), FALSE)) {
        printf("FAIL: cannot copy the core\n");
        return 1;
    }
    int failed = 0;
    // The proxy layout first: two copies of the same name, so load each by its full path.
    if (!LoadLibraryW((proxyDir + L"\\ScriptHookVI.dll").c_str())) { printf("FAIL: proxy-layout core did not load\n"); return 1; }
    if (!LoadLibraryW((mods + L"\\ScriptHookVI.dll").c_str())) { printf("FAIL: mods-layout core did not load\n"); return 1; }

    std::string modsLog;
    for (int i = 0; i < 50 && !Contains(modsLog, "waiting for the title image"); ++i) {
        Sleep(100);
        modsLog = ReadText(mods + L"\\shvi\\shvi.log");
    }
    if (!Contains(modsLog, "Loaded from a mods folder")) { printf("FAIL: no mods-folder start log\n"); ++failed; }
    if (GetFileAttributesW((proxyDir + L"\\shvi.log").c_str()) != INVALID_FILE_ATTRIBUTES) {
        printf("FAIL: the core in a shvi folder started a mods-folder wait\n");
        ++failed;
    }
    printf("%s\n", failed ? "mods start: FAILED" : "mods start: ok");
    fflush(stdout);
    // The mods-folder thread is still waiting for a title; end without unloading anything.
    TerminateProcess(GetCurrentProcess(), failed ? 1 : 0);
    return failed ? 1 : 0;
}
