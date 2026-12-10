// GENERIC (Windows). Keeps keyboard and pad input from the game while a plugin asks (ABI 1.11
// input_block), e.g. while its menu is open.
//
// The game reads input through the host in this process: a host such as VIctory or larp polls
// GetAsyncKeyState for the keyboard and XInputGetState for Xbox pads, and turns that into the
// title's pad and keyboard. Hooks there answer "not pressed" (every key; the pad's d-pad, A and B)
// while a block is on. Window messages are untouched, so the core's keyboard callbacks (a WndProc
// subclass) still see every key; the core reads input no other way.
//
// Per tick: plugins Request() during the tick, the core Publish()es the flags at its end. A block
// lapses kLapseMs after the last Publish, so a game that stops ticking (pause, loading, a hang)
// never strands the player.
#pragma once
#include <atomic>
#include <cstdint>

namespace shvi::input {

constexpr std::uint32_t kBlockKeyboard = 0x1;  // SHVI_INPUT_BLOCK_KEYBOARD
constexpr std::uint32_t kBlockPadNav = 0x2;    // SHVI_INPUT_BLOCK_PAD_NAV
constexpr std::uint32_t kBlockAll = kBlockKeyboard | kBlockPadNav;

// The block itself, without hooks or clock (tests drive it with their own times).
class BlockState {
public:
    static constexpr std::uint64_t kLapseMs = 500;

    // Game thread, during a tick.
    void Request(std::uint32_t flags) { next_ |= flags & kBlockAll; }
    // Game thread, at the end of a tick: what was asked this tick holds until the next one.
    void Publish(std::uint64_t nowMs) {
        published_.store((nowMs << 8) | next_, std::memory_order_relaxed);
        next_ = 0;
    }
    // Gate closed or guard latched: nothing blocked from now on.
    void Clear() {
        next_ = 0;
        published_.store(0, std::memory_order_relaxed);
    }
    // Any thread (the hooks). One atomic word holds both flags and time, so they always match.
    bool Blocks(std::uint32_t flag, std::uint64_t nowMs) const {
        std::uint64_t p = published_.load(std::memory_order_relaxed);
        return (p & flag) != 0 && nowMs - (p >> 8) < kLapseMs;  // a time ahead of now wraps: not blocked
    }
    std::uint32_t Pending() const { return next_; }

private:
    std::uint32_t next_ = 0;                 // asked during the current tick
    std::atomic<std::uint64_t> published_{0};  // (tick time ms << 8) | flags
};

// The process-wide block the hooks read.
BlockState& State();

// Hooks GetAsyncKeyState (user32) and XInputGetState (xinput1_4 from System32, and xinput1_3 /
// xinput9_1_0 when loaded). Returns the flags that can be blocked (0: none). Logs what it hooked.
std::uint32_t Install();
// What Install could hook.
std::uint32_t Supported();

}  // namespace shvi::input
