/*
 * ScriptHook VI - C SDK (stable ABI).
 *
 * ABI rules (see docs/ARCHITECTURE.md, "SDK ABI"):
 *   - Plain C, x64, no C++ types, no name mangling. Plugins never link an import
 *     library: the host hands them a function table (shvi_api) at load time.
 *   - shvi_api is append-only. A field never moves, changes type or meaning.
 *     New functions go at the end and bump SHVI_ABI_MINOR; api->size tells a
 *     plugin which fields exist. Breaking changes bump SHVI_ABI_MAJOR, and the
 *     host refuses plugins built for another major.
 *   - Every function that can fail returns an int status (SHVI_OK = 0).
 *
 * Threading: native_* and script_wait may only be called from a script
 * callback (a fiber the host runs on the game's script thread). Never call
 * them from shvi_plugin_load or from your own threads.
 *
 * Scope: story mode / offline only. The host stops every script permanently
 * as soon as it detects an online session; plugins can't override that.
 */
#ifndef SHVI_H
#define SHVI_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "version.h" /* SHVI_SDK_VERSION_*: the SDK release these headers come from */

/* Platforms -------------------------------------------------------------
   One SDK, one source tree per mod, one binary per platform:
     SHVI_PLATFORM_WIN64  PC / Windows x64: the mod is a DLL named <mod>.asi
     SHVI_PLATFORM_PS5    PS5 (ps5-payload-sdk, prospero-clang): an ELF shared object <mod>.so
     SHVI_PLATFORM_SIM    desktop simulator (shvi_sim): runs a mod offline with no game, for
                          tests and CI (a .so on Linux/macOS, a .dll on Windows)
   The SDK's CMake passes -DSHVI_PLATFORM_<NAME>=1; otherwise it is detected here. */
#if !defined(SHVI_PLATFORM_WIN64) && !defined(SHVI_PLATFORM_PS5) && !defined(SHVI_PLATFORM_SIM)
#  if defined(__PROSPERO__) || defined(__PS5__)
#    define SHVI_PLATFORM_PS5 1
#  elif defined(_WIN64)
#    define SHVI_PLATFORM_WIN64 1
#  else
#    define SHVI_PLATFORM_SIM 1
#  endif
#endif
#if defined(SHVI_PLATFORM_WIN64)
#  define SHVI_PLATFORM_NAME "win64"
#elif defined(SHVI_PLATFORM_PS5)
#  define SHVI_PLATFORM_NAME "ps5"
#else
#  define SHVI_PLATFORM_NAME "sim"
#endif

#if defined(_MSC_VER)
#  define SHVI_INLINE static __inline
#else
#  define SHVI_INLINE static inline
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define SHVI_ABI_MAJOR 1
#define SHVI_ABI_MINOR 14

#define SHVI_OK               0
#define SHVI_E_INVALID_ARG   -1
#define SHVI_E_NOT_READY     -2
#define SHVI_E_BLOCKED       -3 /* online guard latched */
#define SHVI_E_UNSUPPORTED   -4
#define SHVI_E_ABI_MISMATCH  -5
#define SHVI_E_FAILED        -6 /* ABI 1.12: the game refused the request, or it timed out */

/* ABI 1.11 input_block flags */
#define SHVI_INPUT_BLOCK_KEYBOARD 0x1u
#define SHVI_INPUT_BLOCK_PAD_NAV  0x2u

/* ABI 1.14 game_call flags */
#define SHVI_CALL_SCRIPT_HEAP 0x1u /* run the call inside the game's script heap (functions that make script objects) */
#define SHVI_CALL_MAX_ARGS    12u

typedef void (*shvi_script_fn)(void* user);
typedef void (*shvi_keyboard_fn)(uint32_t vk, int is_down, void* user);
typedef void (*shvi_tick_fn)(void* user);

/* ABI 1.4: one D3D12 present, as the overlay sees it (DXGI/D3D12 pointers as void*
   so this header needs no DirectX headers). */
typedef struct shvi_present_info {
    uint32_t struct_size;              /* sizeof(shvi_present_info), for growth */
    uint32_t width, height, format;    /* back buffer size; format is a DXGI_FORMAT */
    void* swap_chain;                  /* IDXGISwapChain3* */
    void* device;                      /* ID3D12Device* */
    void* queue;                       /* ID3D12CommandQueue* the swap chain presents on */
    void* command_list;                /* ID3D12GraphicsCommandList*, open; back buffer bound as RTV 0
                                          in RENDER_TARGET state. Record only: never Close or execute it. */
    uint32_t back_buffer_index;
} shvi_present_info;
typedef void (*shvi_present_fn)(const shvi_present_info* info, void* user);

/* GTA VI scripts hold entities as 16-byte references, not int handles. */
typedef struct shvi_entity_ref { uint64_t lo, hi; } shvi_entity_ref;
#define SHVI_ENTITY_PED     0
#define SHVI_ENTITY_VEHICLE 1
#define SHVI_ENTITY_OBJECT  2
#define SHVI_ENTITY_PICKUP  3

typedef struct shvi_api {
    /* --- header, never changes --------------------------------------- */
    uint32_t size;        /* sizeof(shvi_api) as built by the host        */
    uint16_t abi_major;
    uint16_t abi_minor;

    /* --- ABI 1.0 ------------------------------------------------------- */
    void        (*log)(const char* message);
    const char* (*game_name)(void);            /* profile name             */
    uint32_t    (*game_build)(void);           /* exe build number          */
    int         (*is_blocked)(void);           /* 1 once the guard latched  */

    /* Register a script fiber. module identifies your plugin: pass SHVI_THIS_MODULE
       (on Windows that is &__ImageBase; elsewhere any address inside your binary). */
    int  (*script_register)(void* module, shvi_script_fn fn, void* user);
    void (*module_unregister)(void* module);
    void (*script_wait)(uint32_t ms);

    /* Native invocation, ScriptHookV-style. native_call returns a pointer to
       the return slots (valid until the next native_init). */
    void      (*native_init)(uint64_t hash);
    void      (*native_push64)(uint64_t value);
    uint64_t* (*native_call)(void);

    uint64_t* (*global_ptr)(int32_t index);    /* NULL if unsupported      */
    /* Called on the game window's thread with (virtual key, 1 = down / 0 = up);
       key repeat arrives as more downs. Don't call natives from it: set a flag
       and act on it in your script. Removed by module_unregister. */
    int       (*keyboard_register)(shvi_keyboard_fn fn, void* user);

    /* --- ABI 1.1 ------------------------------------------------------- */
    /* Plain per-frame callback on the game thread, run before the script
       fibers, NOT in a fiber: natives are allowed, script_wait is not (return
       instead). For hosts that drive their own scheduling (the .NET host).
       Removed by module_unregister. Check SHVI_API_HAS(api, tick_register). */
    int       (*tick_register)(void* module, shvi_tick_fn fn, void* user);

    /* --- ABI 1.2 ------------------------------------------------------- */
    /* ScriptHookV's worldGetAll*: fills up to `max` references to the live
       entities of `kind` (SHVI_ENTITY_*) and returns how many exist (may be
       more than max), or a negative SHVI_E_* status. A kind whose pool the
       profile has not located returns SHVI_E_UNSUPPORTED. Script callbacks
       only, like native_call. Check SHVI_API_HAS(api, world_get_all).
       An entry can be a null reference (both words 0): on GTA VI an entity
       no script referenced yet needs an entry of a fixed engine pool, and
       the core stops making new ones before that pool runs low. Skip nulls. */
    int       (*world_get_all)(uint32_t kind, shvi_entity_ref* out, int max);
    /* ScriptHookV's getScriptHandleBaseAddress: the engine object behind a
       reference, or NULL. Read-only use is the safe default. Script callbacks only. */
    void*     (*entity_ptr)(const shvi_entity_ref* ref);

    /* --- ABI 1.3 ------------------------------------------------------- */
    /* GTA VI has no global array: shared script state lives in module
       statics, one copy per script instance. Returns the address of byte
       `field` of module `module_hash`'s statics in the first running
       instance of program `program_hash` (module_hash 0 = the program's own
       statics), or NULL. Hashes are atStringHash of program names (the
       ScriptStore keys). Script callbacks only. Check SHVI_API_HAS(api, static_ptr). */
    void*     (*static_ptr)(uint32_t program_hash, uint32_t module_hash, uint32_t field);

    /* --- ABI 1.4 ------------------------------------------------------- */
    /* Draw on the game's D3D12 back buffer (ScriptHookV's presentCallbackRegister).
       fn runs on the present thread every frame after the overlay's own draw list,
       with `info` valid only during the call. It may record into info->command_list
       and must not close or execute it. Natives are refused there (it is neither a
       script nor a tick callback). A callback that faults is unregistered. Returns
       SHVI_OK, SHVI_E_INVALID_ARG (null, duplicate, or not registered) or
       SHVI_E_BLOCKED. Check SHVI_API_HAS(api, present_register). */
    int       (*present_register)(shvi_present_fn fn, void* user);
    int       (*present_unregister)(shvi_present_fn fn, void* user);

    /* --- ABI 1.5 ------------------------------------------------------- */
    /* 1 if `hash` (as passed to native_init) is bound to something callable in
       this game build, else 0. Lets a menu grey out what the installed native
       table does not provide instead of calling into nothing. Any thread.
       Check SHVI_API_HAS(api, native_exists). */
    int       (*native_exists)(uint64_t hash);

    /* --- ABI 1.6 ------------------------------------------------------- */
    /* Runs a function of a linked script program on the script thread the
       current tick borrowed: `program_hash` is the program's name hash (the
       ScriptStore key), `code_offset` the function's offset in its code.
       `args`/`argc` and `ret`/`retc` are 8-byte cells. Returns SHVI_OK,
       SHVI_E_NOT_READY (program not linked, or no script thread right now),
       SHVI_E_INVALID_ARG, SHVI_E_BLOCKED or SHVI_E_UNSUPPORTED. The function
       runs to its return; an async one hands back its task at once. Script
       callbacks only. Check SHVI_API_HAS(api, script_function_call). */
    int       (*script_function_call)(uint32_t program_hash, uint32_t code_offset, const uint64_t* args,
                                      uint32_t argc, uint64_t* ret, uint32_t retc);

    /* --- ABI 1.7 ------------------------------------------------------- */
    /* Keeps a script object alive (a Task an async native or script function
       returned, a delegate, ...) the way the engine keeps objects it holds from
       C++: a strong GC handle owned by the current script instance. Without it
       the script runtime reclaims an object nothing in a script refers to
       within a few frames, and an async request dies with its task.
       `object` is the script reference (as a native returns it). On SHVI_OK
       `*pin` is an opaque id for script_object_unpin. Unpin when done: pins are
       a small fixed pool. SHVI_E_NOT_READY outside a script callback or
       without a current script instance; SHVI_E_UNSUPPORTED when the profile
       has no handle helpers. Script callbacks only.
       Check SHVI_API_HAS(api, script_object_pin). */
    int       (*script_object_pin)(uint64_t object, uint64_t* pin);
    int       (*script_object_unpin)(uint64_t pin);

    /* --- ABI 1.8 ------------------------------------------------------- */
    /* The game's own HUD text, with text the plugin chooses. `text` is UTF-8
       and may use the game's markup: ~n~ for a new line, ~INPUT_<NAME>~ for a
       button icon (for example ~INPUT_SCRIPT_PAD_DOWN~). At most 511 bytes.
       `duration_ms` -1 keeps it shown until it is cleared.
       hud_subtitle_show: the mission subtitle line at the bottom centre (the
       objective text). One line at a time: a mission may replace it.
       hud_help_show: the help box at the top left. On SHVI_OK `*id` is the
       message request id for hud_help_clear.
       SHVI_E_UNSUPPORTED when this game build has no support, SHVI_E_NOT_READY
       outside a script callback. Script callbacks only.
       Check SHVI_API_HAS(api, hud_help_clear). */
    int       (*hud_subtitle_show)(const char* text, int32_t duration_ms);
    int       (*hud_subtitle_clear)(void);
    int       (*hud_help_show)(const char* text, int32_t duration_ms, uint64_t* id);
    int       (*hud_help_clear)(uint64_t id);

    /* --- ABI 1.9 ------------------------------------------------------- */
    /* Native calls between script_context_enter and script_context_leave run
       as if the running script `program` (name hash: the script's own name or
       its program's) made them: the game sees that script as the caller.
       Natives that return a script array or another script-typed value look
       the type up in the calling script, so they need a script that calls
       them itself. script_object_pin still pins for the plugin's own script.
       Contexts nest; leave ends the newest. A wait (script_wait or the game's
       WAIT) ends every context the script has open, before other plugin
       scripts run: enter again after it. A leave with none open returns
       SHVI_E_INVALID_ARG. SHVI_E_NOT_READY when no running script has that
       name or outside a script callback; SHVI_E_UNSUPPORTED on other game
       builds. Script callbacks only.
       Check SHVI_API_HAS(api, script_context_leave). */
    int       (*script_context_enter)(uint32_t program);
    int       (*script_context_leave)(void);

    /* Starts an async native (engine hash, as native_init takes it) from a
       script function, with the closed Task type `task_type` (its 64-bit
       type hash) as the last cell. The game looks that type up in the
       script function that calls the native, so a plain native call cannot
       pass it. args holds argc cells (1-15) without the task type.
       *task receives the Task object. Pin it with script_object_pin before
       the tick ends, or the runtime reclaims it. Check whether it finished
       with script_task_is_completed. SHVI_E_UNSUPPORTED on other game
       builds, for a native that is not a script native, or when the type
       is unknown.
       Script callbacks only. Check SHVI_API_HAS(api, script_native_task). */
    int       (*script_native_task)(uint64_t native, uint64_t task_type, const uint64_t* args, uint32_t argc,
                                    uint64_t* task);

    /* Sets *done to 1 when a task from script_native_task has finished, else
       0. The game's own Task.IsCompleted does the check, the one every
       script await runs. Pass only a task that is still pinned.
       SHVI_E_UNSUPPORTED on other game builds. Script callbacks only.
       Check SHVI_API_HAS(api, script_task_is_completed). */
    int       (*script_task_is_completed)(uint64_t task, int32_t* done);
    /* --- ABI 1.10 ------------------------------------------------------ */
    /* Some natives act for "the script that is running": they create or
       delete what it owns, or read its state. On GTA VI: ped creation,
       SET_ENTITY_AS_MISSION_ENTITY, DELETE_PED, DELETE_VEHICLE, PAUSE_CLOCK.
       A tick borrows the game script that ran last, and not every script may
       own entities: after one that may not, those natives fault or do nothing.
       script_owner_tick: SHVI_OK when this tick follows a script that may own
       entities (call those natives now), and on a game without the
       distinction. Otherwise SHVI_E_NOT_READY, and the core runs one extra
       tick after the next such script: ask again on the following ticks until
       SHVI_OK (it can take a second or two). Script callbacks only.
       Check SHVI_API_HAS(api, script_owner_tick). */
    int       (*script_owner_tick)(void);
    /* --- ABI 1.11 ------------------------------------------------------ */
    /* Keeps input from the game for this frame only: call it on every tick
       the menu is open. flags: SHVI_INPUT_BLOCK_KEYBOARD (every key the game
       reads), SHVI_INPUT_BLOCK_PAD_NAV (the pad's d-pad, A and B; the sticks
       still reach the game). The plugin's own keyboard callbacks still get
       every key. A block lapses on its own when ticks stop (pause, loading).
       SHVI_E_UNSUPPORTED where the host can't block (input it never sees).
       Check SHVI_API_HAS(api, input_block). */
    int       (*input_block)(uint32_t flags);
    /* Shows a short message in a corner of the screen for duration_ms
       (<= 0: the host's default, about 4.5 s); a few stay on screen, the
       oldest goes first. UTF-8. Any thread. Check SHVI_API_HAS(api, notify). */
    int       (*notify)(const char* utf8, int32_t duration_ms);
    /* Loads a PNG, JPEG or BMP image for draw_image. module: SHVI_THIS_MODULE
       (the texture belongs to it: freed when it is unloaded). A relative path
       is relative to the plugin's own folder. *id receives the texture id. Any thread; the image is decoded
       later, by the renderer. Check SHVI_API_HAS(api, texture_load). */
    int       (*texture_load)(void* module, const char* utf8_path, uint32_t* id);
    /* Draws a texture this frame, like UI_DRAW_RECT: x, y, w, h are 0..1 of
       the screen, top-left; h <= 0 keeps the image's aspect ratio. rgba
       tints it (0xFFFFFFFF: as is; the low byte is the opacity).
       Script and tick callbacks only. Check SHVI_API_HAS(api, draw_image). */
    int       (*draw_image)(uint32_t id, float x, float y, float w, float h, uint32_t rgba);
    /* --- ABI 1.12 ------------------------------------------------------ */
    /* Creates a ped of `model` (the full 64-bit model key, not a 32-bit hash) at x, y, z facing `heading`
       (radians), and waits for the game to finish it. Script fibers only: it waits (script_wait) and
       returns when the ped exists or the request failed. On SHVI_OK, *out is the new ped's reference and the
       ped is visible. timeout_ms 0: 10 s. Returns SHVI_E_INVALID_ARG (null out, model 0, a non-finite
       number), SHVI_E_NOT_READY (not in a script fiber, or no owner tick within the timeout),
       SHVI_E_UNSUPPORTED (no support for this game build), SHVI_E_BLOCKED (online guard), or
       SHVI_E_FAILED (the game refused it, or it timed out; the log says which). A task that timed out
       stays pinned on purpose: releasing one that still runs corrupts the heap. Model keys: the low 64
       bits of MurmurHash3 x64_128 (seed 0) of the lowercase model name.
       Check SHVI_API_HAS(api, ped_create). */
    int       (*ped_create)(uint64_t model, float x, float y, float z, float heading, uint32_t timeout_ms,
                            shvi_entity_ref* out);
    /* --- ABI 1.13 ------------------------------------------------------ */
    /* The game's executable image as the host mapped it (ScriptHookV's getGameBase): its first byte,
       and its size in bytes in *size when size is not NULL. NULL, and *size 0, when the host has no game
       image (simulator), does not expose it on this platform, or the online guard latched. The layout
       is the running build's own: check game_build, or the image's own header, before reading at an
       offset. Read-only use is the safe default. Any thread. Check SHVI_API_HAS(api, game_image). */
    void*     (*game_image)(size_t* size);
    /* --- ABI 1.14 ------------------------------------------------------ */
    /* The game's own code, for what has no native: find it by its bytes, call it, hook it. Each needs
       knowledge of one game build's code: check game_build, and prefer a pattern to a fixed offset so the
       same mod finds the code again after a patch.

       game_find: the address of a byte pattern in the game's executable sections. `pattern` is hex bytes
       separated by spaces, with ? for a byte that may be anything: "48 8D 0D ? ? ? ? E8". Returns the
       address when exactly one place matches, else NULL; *matches (when not NULL) receives how many
       places matched, counted up to 8, so 0 is "not there" and 2 or more is "not unique". NULL too for a
       pattern that does not parse, where the host has no game image, and once the online guard latched.
       Any thread. A scan reads the whole code (tens of ms): do it once and keep the address.
       Check SHVI_API_HAS(api, game_find). */
    void*     (*game_find)(const char* pattern, uint32_t* matches);
    /* game_call: calls the game function at `function` with `argc` (0 to SHVI_CALL_MAX_ARGS) integer or
       pointer arguments in the platform's C calling convention, and stores its integer result in *ret
       (when not NULL). No float arguments or results. flags: SHVI_CALL_SCRIPT_HEAP runs it inside the
       game's script heap, which functions that create script objects need. Script and tick callbacks
       only, so the call is made on the game's script thread. Returns SHVI_OK, SHVI_E_INVALID_ARG,
       SHVI_E_NOT_READY (not in a callback), SHVI_E_BLOCKED, SHVI_E_UNSUPPORTED (a flag this host or game
       build cannot honour) or SHVI_E_FAILED (the call faulted; the game's state is then unknown).
       Check SHVI_API_HAS(api, game_call). */
    int       (*game_call)(void* function, uint32_t flags, const uint64_t* args, uint32_t argc, uint64_t* ret);
    /* game_hook: makes the game function at `target` run `detour` instead. *original receives a function
       to call for the game's own code (the same signature as the target). `detour` runs on whichever game
       thread calls the target, at any time: keep it short, do not call natives or script_wait in it, and
       hand work to your script. module: SHVI_THIS_MODULE; its hooks are removed by module_unregister and
       when the plugin is unloaded. One hook per target: a second one returns SHVI_E_FAILED, as does code
       the host cannot hook. SHVI_E_UNSUPPORTED where the host cannot hook at all (PS5, simulator).
       game_unhook removes one hook; a call already inside the detour finishes in it.
       Any thread. Check SHVI_API_HAS(api, game_unhook). */
    int       (*game_hook)(void* module, void* target, void* detour, void** original);
    int       (*game_unhook)(void* target);
} shvi_api;

/* Plugin entry points (exported by the plugin with these exact C names). */
#if defined(_WIN32)
#  define SHVI_PLUGIN_EXPORT __declspec(dllexport)
#else
#  define SHVI_PLUGIN_EXPORT __attribute__((visibility("default")))
#endif
typedef int  (*shvi_plugin_load_fn)(const shvi_api* api);
/* Optional. Called before the host unloads the plugin (hot reload on PC: shvi\hot_reload.on). Stop the
   threads you started and release what you hold here: your script fibers are freed where they wait,
   without unwinding their stacks. Natives can't be called from it. */
typedef void (*shvi_plugin_unload_fn)(void);

/* Helpers -------------------------------------------------------------- */
SHVI_INLINE uint64_t shvi_f2u(float f)   { uint32_t b; memcpy(&b, &f, 4); return b; }
SHVI_INLINE float    shvi_u2f(uint64_t u){ uint32_t b = (uint32_t)u; float f; memcpy(&f, &b, 4); return f; }
SHVI_INLINE uint64_t shvi_p2u(const void* p) { return (uint64_t)(uintptr_t)p; }

/* Engine functions (GTA VI) are named, not numbered: their hash is
   SHVI_ENGINE_HASH_TAG | atStringHash(name). atStringHash folds ASCII case,
   hashes '\' as '/', and with a leading '"' stops at the closing quote.
   shvi_engine_hash("STRING_HASH") is what a profile binds that name under. */
#define SHVI_ENGINE_HASH_TAG 0x5649000000000000ULL /* "VI" */
SHVI_INLINE uint64_t shvi_engine_hash(const char* s) {
    uint32_t h = 0;
    int quoted = (*s == '"');
    if (quoted) ++s;
    for (; *s && !(quoted && *s == '"'); ++s) {
        char c = *s;
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        else if (c == '\\') c = '/';
        h += (uint8_t)c;
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return SHVI_ENGINE_HASH_TAG | h;
}

/* True if the host's table has `field` (fields are append-only). Lets a plugin
   built against a newer minor still run on an older host. */
#define SHVI_API_HAS(api, field)     ((api)->size >= offsetof(shvi_api, field) + sizeof(((shvi_api*)0)->field))

/* Checks that the host speaks our major and has every field we were built with. */
SHVI_INLINE int shvi_api_compatible(const shvi_api* api) {
    return api && api->abi_major == SHVI_ABI_MAJOR && api->size >= sizeof(shvi_api);
}

#ifdef __cplusplus
}
#endif

/* SHVI_THIS_MODULE: the handle a plugin passes to script_register, tick_register and
   module_unregister. Older plugins pass the module base (&__ImageBase, which the linker
   provides). The SDK passes a per-module anchor instead, on every platform, and the host
   maps it to its module (GetModuleHandleEx on Windows, dladdr on ELF platforms). */
#ifdef __cplusplus
extern "C" {
#endif
/* Not const: a const variable at namespace scope has internal linkage in C++, and the anchor must be
   one object per module (weak / selectany merges the copies from every translation unit). */
#if defined(_MSC_VER)
__declspec(selectany) char shvi_module_anchor = 0;
#else
__attribute__((weak, visibility("hidden"))) char shvi_module_anchor = 0;
#endif
#ifdef __cplusplus
}
#endif
#define SHVI_THIS_MODULE ((void*)&shvi_module_anchor)

#endif /* SHVI_H */
