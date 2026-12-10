#include "input_block.h"

#include "log.h"

#include <windows.h>
#include <xinput.h>

#include <MinHook.h>

#include <string>

namespace shvi::input {
namespace {

using KeyFn = SHORT(WINAPI*)(int);
using PadFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

BlockState g_state;
std::atomic<std::uint32_t> g_supported{0};  // set once by Install, read by input_block calls
KeyFn g_key = nullptr;  // the original GetAsyncKeyState once hooked

constexpr WORD kPadNavButtons = XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_LEFT |
                                XINPUT_GAMEPAD_DPAD_RIGHT | XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B;

bool Blocked(std::uint32_t flag) { return g_state.Blocks(flag, GetTickCount64()); }

SHORT WINAPI HookKey(int vk) { return Blocked(kBlockKeyboard) ? 0 : g_key(vk); }

// One detour per hooked XInput function (several DLLs, and XInputGetStateEx at ordinal 100, which
// fills the same XINPUT_STATE): each needs its own original.
constexpr int kPadSlots = 5;
PadFn g_pad[kPadSlots] = {};

template <int I>
DWORD WINAPI HookPad(DWORD user, XINPUT_STATE* state) {
    DWORD r = g_pad[I](user, state);
    // Sticks, triggers and the other buttons still reach the game.
    if (r == ERROR_SUCCESS && state && Blocked(kBlockPadNav)) state->Gamepad.wButtons &= ~kPadNavButtons;
    return r;
}
constexpr PadFn kPadHooks[kPadSlots] = {HookPad<0>, HookPad<1>, HookPad<2>, HookPad<3>, HookPad<4>};

template <class F>
bool Hook(void* target, F detour, F* original) {
    void* tramp = nullptr;
    if (!target || MH_CreateHook(target, reinterpret_cast<void*>(detour), &tramp) != MH_OK) return false;
    *original = reinterpret_cast<F>(tramp);  // before the hook goes live: another thread may call it at once
    if (MH_EnableHook(target) != MH_OK) {
        MH_RemoveHook(target);
        *original = nullptr;
        return false;
    }
    return true;
}

// Hooks XInputGetState and XInputGetStateEx of one XInput DLL. Returns how many it hooked.
int HookXInput(HMODULE dll, const char* name, int* slot) {
    if (!dll) return 0;
    void* seen = nullptr;
    int hooked = 0;
    const char* const names[] = {"XInputGetState", MAKEINTRESOURCEA(100)};
    for (const char* fn : names) {
        void* target = reinterpret_cast<void*>(GetProcAddress(dll, fn));
        if (!target || target == seen || *slot >= kPadSlots) continue;  // ordinal 100 may be the same code
        seen = target;
        if (Hook(target, kPadHooks[*slot], &g_pad[*slot])) {
            ++*slot;
            ++hooked;
        } else {
            SHVI_LOG("input: %s!%s not hooked", name, fn == MAKEINTRESOURCEA(100) ? "#100" : fn);
        }
    }
    return hooked;
}

std::wstring SystemDll(const wchar_t* name) {
    wchar_t dir[MAX_PATH];
    UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    return n && n < MAX_PATH ? std::wstring(dir, n) + L"\\" + name : std::wstring(name);
}

}  // namespace

BlockState& State() { return g_state; }
std::uint32_t Supported() { return g_supported.load(); }

std::uint32_t Install() {
    static bool done = false;
    if (done) return g_supported.load();
    done = true;
    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) {
        SHVI_LOG("input: MH_Initialize failed (%s); input_block unsupported", MH_StatusToString(st));
        return 0;
    }
    void* key = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetAsyncKeyState"));
    if (Hook(key, &HookKey, &g_key)) g_supported |= kBlockKeyboard;

    // xinput1_4 by its System32 path: a runner may have our xinput1_4 proxy loaded under the same
    // name, and the proxy forwards to this one. Loaded now if the host has not yet.
    int slot = 0, pads = HookXInput(LoadLibraryW(SystemDll(L"xinput1_4.dll").c_str()), "xinput1_4", &slot);
    pads += HookXInput(GetModuleHandleW(L"xinput1_3.dll"), "xinput1_3", &slot);
    pads += HookXInput(GetModuleHandleW(L"xinput9_1_0.dll"), "xinput9_1_0", &slot);
    if (pads) g_supported |= kBlockPadNav;

    SHVI_LOG("input: keyboard block %s (GetAsyncKeyState), pad block %s (%d XInput function(s))",
             g_supported & kBlockKeyboard ? "on" : "unavailable", g_supported & kBlockPadNav ? "on" : "unavailable",
             pads);
    return g_supported;
}

}  // namespace shvi::input
