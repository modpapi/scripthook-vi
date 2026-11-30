// PS5 menu drawing through the game's own Scaleform/GFx HUD movie — the alternative to the CPU
// rasterizer (draw.cpp). GTA VI has no script draw natives, but its HUD runs on Scaleform GFx, so the
// menu can be built as AS3 display objects inside the HUD movie and get the game's fonts, textures and
// compositing for free (see the memory note gta6-script-gfx-list).
//
//   draw::Frame (the same list the CPU path and Windows use)
//        │  BuildScaleformScene  (THIS FILE — platform-independent)
//        ▼
//   a sequence of GFx operations on a GfxBackend:
//        Create(Sprite/TextField) · GetMember("graphics") · Invoke(beginFill/drawRect/endFill)
//        · SetNumber/SetString(x,y,htmlText,…) · AddChild(root, obj)
//        │  the real backend marshals each op into the game's GFx HUD API
//        ▼  (CreateObject / GetMember / SetMember / Invoke, addresses in game_profile.h)
//   GTA VI's HUD movie
//
// Splitting it this way keeps the translation — which rect/text becomes which AS3 object and member —
// pure and host-tested (tests/ps5/scaleform_tests.cpp) with a recording backend, while the one piece
// that can only be confirmed on the console (the GFx::Value ABI and the game function calls) is a thin
// PS5-only backend behind this interface.
#pragma once
#include "engine/draw.h"

#include <cstdint>

namespace shvi::ps5 {

// The AS3 class a display object is created from.
enum class GfxClass { Sprite, TextField };

// The GFx operations a Scaleform scene is built from. Object handles are opaque small integers minted by
// the backend (Create / GetMember / Root); -1 means "failed / no object" and the builder then skips the
// dependent ops. The real backend (PS5) maps each call onto the game's GFx HUD API; the test backend
// records them.
class GfxBackend {
public:
    virtual ~GfxBackend() = default;
    // The HUD movie-clip that menu objects are added to. -1 if no HUD movie is up (nothing is drawn).
    virtual int Root() = 0;
    // Create an AS3 object of `cls`; returns its handle or -1.
    virtual int Create(GfxClass cls) = 0;
    // Handle to `obj.member` (e.g. a Sprite's "graphics"), or -1.
    virtual int GetMember(int obj, const char* member) = 0;
    // obj.member = value.
    virtual void SetNumber(int obj, const char* member, double value) = 0;
    virtual void SetString(int obj, const char* member, const char* value) = 0;
    // obj.method(args[0..n)). `args` may be null when n is 0.
    virtual void Invoke(int obj, const char* method, const double* args, int n) = 0;
    // parent.addChild(child).
    virtual void AddChild(int parent, int child) = 0;
};

// Text pixel height follows the same rule as the CPU overlay and Windows: scale x screenH x this, so a
// menu laid out by shvi::ui::Menu looks the same on all three backends.
inline constexpr float kScaleformTextScale = 0.06f;

// Build `frame` into `backend` as display objects over a `screenW` x `screenH` stage (the HUD movie's
// pixel size). Each rect becomes a Sprite with a filled graphics rectangle; each text item a TextField
// with styled htmlText. Returns the number of display objects added to the root (0 if the root is -1 or
// the frame is empty). No PS5 or game dependency.
int BuildScaleformScene(const draw::Frame& frame, GfxBackend& backend, std::uint32_t screenW,
                        std::uint32_t screenH);

// Build the htmlText markup for one text item: `<p align=…><font size=… color=#RRGGBB>text</font></p>`,
// with `&<>` in the text escaped. `px` is the font pixel size, `rgba` the colour (alpha ignored here —
// the TextField's own alpha carries it), `align` 0/1/2 = left/centre/right. Writes up to `cap`-1 chars
// into `out` (always NUL-terminated) and returns the length that would have been written (may exceed
// cap, like snprintf). Exposed for the test and reused by the builder.
int BuildHtmlText(char* out, int cap, const char* text, float px, std::uint32_t rgba, int align);

}  // namespace shvi::ps5
