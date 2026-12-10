// GENERIC. On-screen notifications (ABI 1.11 notify): short messages in the bottom-left corner of the
// screen, drawn through the shared draw list (draw.h), so every platform that draws the list shows them.
//
//   any thread                       script thread, once per tick
//   notify(utf8, ms) -> Queue::Push ── Queue::Draw(List()) before FinishTick ──> the platform's renderer
//
// Up to kMaxShown at once, newest at the bottom; a new one beyond that pushes the oldest out. Each fades
// out over its last kFadeMs. Time comes from an injectable clock (milliseconds), so tests drive it.
#pragma once
#include "draw.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace shvi::toast {

inline constexpr std::size_t kMaxShown = 5;
inline constexpr std::uint32_t kDefaultMs = 4500;  // duration_ms <= 0
inline constexpr std::uint32_t kMaxMs = 60000;     // longer durations are cut to this
inline constexpr std::uint32_t kFadeMs = 400;
inline constexpr std::size_t kMaxBytes = 200;      // longer text is cut (on a UTF-8 boundary)

// Layout, in screen fractions (0..1). Above GTA's minimap, which sits in the corner itself.
inline constexpr float kLeft = 0.015f, kBottom = 0.74f, kHeight = 0.036f, kGap = 0.006f;
inline constexpr float kPadX = 0.008f, kStripe = 0.003f, kMaxWidth = 0.40f, kTextScale = 0.30f;
inline constexpr std::uint32_t kPanel = 0x0E1118E0u, kAccent = 0xEC4899FFu, kText = 0xF0F0F5FFu;

class Queue {
public:
    using Clock = std::function<std::uint64_t()>;  // milliseconds, monotonic
    Queue();                                       // the steady clock
    explicit Queue(Clock clock);

    // Any thread. Control characters become spaces (one line per notification); empty text is ignored.
    void Push(std::string_view utf8, std::int32_t durationMs);

    struct Shown {
        std::string text;
        float alpha;  // 1, falling to 0 over the last kFadeMs
    };
    // What is on screen now, oldest first. Drops the expired ones.
    std::vector<Shown> Visible();
    // Appends the visible notifications to list (panel, accent stripe, text). false: none to draw.
    bool Draw(draw::DrawList& list);
    void Clear();

private:
    struct Entry {
        std::string text;
        std::uint64_t until;
        std::uint32_t durationMs;
    };
    Clock clock_;
    std::mutex mu_;
    std::vector<Entry> entries_;  // oldest first
};

// The process-wide queue the core draws.
Queue& Default();

// rgba with its alpha byte multiplied by alpha (0..1).
std::uint32_t Fade(std::uint32_t rgba, float alpha);

}  // namespace shvi::toast
