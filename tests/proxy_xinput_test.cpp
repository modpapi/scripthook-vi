// Integration test: the xinput1_4 proxy forwards named and ordinal-only exports.
#include <windows.h>

#include <cstdio>

namespace {

using GetStateFn = DWORD(WINAPI*)(DWORD, void*);

// XInputGetState answers ERROR_SUCCESS or ERROR_DEVICE_NOT_CONNECTED; a missing target answers 0 with
// ERROR_PROC_NOT_FOUND set.
bool Forwards(GetStateFn fn) {
    unsigned char state[64] = {};  // room for XInputGetStateEx's larger state
    SetLastError(0);
    DWORD rc = fn(3, state);
    return (rc == ERROR_SUCCESS || rc == ERROR_DEVICE_NOT_CONNECTED) && GetLastError() != ERROR_PROC_NOT_FOUND;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 64;
    HMODULE proxy = LoadLibraryW(argv[1]);
    if (!proxy) { printf("FAIL load %lu\n", GetLastError()); return 1; }
    auto named = reinterpret_cast<GetStateFn>(GetProcAddress(proxy, "XInputGetState"));
    auto ordinal = reinterpret_cast<GetStateFn>(GetProcAddress(proxy, MAKEINTRESOURCEA(100)));
    if (!named || !ordinal) { printf("FAIL export missing: named %p, ordinal 100 %p\n", named, ordinal); return 1; }
    bool ok = Forwards(named) && Forwards(ordinal);
    printf("%s XInputGetState and ordinal 100 via proxy\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
