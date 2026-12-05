// GTA VI (Xbox build, ts 1794606036): the game's own HUD text with text a plugin chooses (ABI 1.8).
//
// Subtitle line (bottom centre): the cached objective. UILOG_SET_CACHED_OBJECTIVE resolves its text
// object to a string and hands it to objective_set_text(objective, const char*), which copies it to
// objective +0x130 (512 bytes) and tells the UI. _UILOG_PRINT_CACHED_OBJECTIVE(ms) shows it, -1 = until
// cleared. Calling SET with a null text object resolves to an empty string; the detour below swaps
// in the plugin's text.
//
// Help box (top left): HUD message type 4. Shared library 08d17348 builds it in script
// (func_34289F(owner, label, durationMs, args)), then _PLAY_HUD_MESSAGE_04 posts it. The native
// message is built by hud_message_ctor(msg, fields, scriptObject), which reads the script object's
// fields by name hash and keeps a copy of the text string at msg +0x60. The detour replaces that
// copy. _CLEAR_MESSAGE_REQUEST(4, id) removes it.
//
// Both detours act once per arming and only on the thread that armed them.
#pragma once
#include <cstddef>
#include <cstdint>

namespace shvi::gta6::hud {

constexpr std::uint32_t kBuild = 1794606036u;
constexpr std::uint32_t kSharedLibrary = 0x08D17348;
constexpr std::uint32_t kPostHelpMessage = 0x34289F;
// Any label that resolves; its text is replaced. "Some actions and tasks will help build your relationship..."
constexpr std::uint32_t kHelpCarrierLabel = 0x730E955A;
constexpr std::int32_t kHelpMessageType = 4;
constexpr std::uintptr_t kMessageText = 0x60;
constexpr std::size_t kMaxText = 511;

using ObjectiveSetTextFn = void (*)(void* objective, const char* text);
using MessageCtorFn = void* (*)(void* message, void* fields, void* scriptObject);
using StringAssignFn = void (*)(void* field, const char* text);

struct Hooks {
    ObjectiveSetTextFn objectiveSetText = nullptr;
    MessageCtorFn messageCtor = nullptr;
    StringAssignFn stringAssign = nullptr;
    bool installed = false;
};

inline Hooks g_hooks;
// Set by the thread that arms a swap; read only by detours running on that thread.
inline thread_local const char* t_subtitleText = nullptr;
inline thread_local const char* t_helpText = nullptr;
inline thread_local int t_swapped = 0;

inline void ObjectiveSetTextDetour(void* objective, const char* text) {
    if (const char* mine = t_subtitleText) {
        t_subtitleText = nullptr;
        text = mine;
        ++t_swapped;
    }
    g_hooks.objectiveSetText(objective, text);
}

inline void* MessageCtorDetour(void* message, void* fields, void* scriptObject) {
    void* result = g_hooks.messageCtor(message, fields, scriptObject);
    if (const char* mine = t_helpText) {
        t_helpText = nullptr;
        g_hooks.stringAssign(static_cast<std::uint8_t*>(message) + kMessageText, mine);
        ++t_swapped;
    }
    return result;
}

}  // namespace shvi::gta6::hud
