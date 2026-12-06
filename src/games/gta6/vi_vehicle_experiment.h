// The vehicle-creation VM wrapper for Xbox build 1794606036, built from the ped wrapper. No game code is
// modified. (The names keep "experiment" from when it was opt-in; it was confirmed in game on 2026-11-27.)
#pragma once
#include "games/gta6/vi_script.h"
#include <array>
#include <algorithm>
#include <cstddef>

namespace shvi::gta6::vehicle_experiment {
inline constexpr std::uint32_t kSentinel = 0xFFFFFF01u;
inline constexpr std::uint32_t kProgram = 0x48391B87u;
inline constexpr std::uint32_t kCodeSize = 0x30528u, kPedOffset = 0x18247u;
inline constexpr std::uint32_t kTaskType = 0xAFAu;
// The item-give native (0x4A87F20, 10 cells: ped 2, item block 6, cancellation token, task type) has no wrapper in module "native" either. Its task type is in
// that module's type table all the same (token 0x8C4, the type the game's own callers pass).
inline constexpr std::uint32_t kGiveSentinel = 0xFFFFFF02u, kGiveTaskType = 0x8C4u, kGiveNative = 0x4A87F20u;
inline bool ValidTaskType(std::uint32_t handle, std::uint32_t baseToken, std::uint32_t baseHandle,
                          std::uint32_t want = kTaskType) {
    return handle == want && baseToken == 0x8000002Fu && baseHandle == 0x8000002Eu;
}
inline constexpr std::array<std::uint8_t, 35> kPedWrapper{{
    0x37,0xAB,0x95,0x7A,0x08,0xB0,0x17,0xE0,0x5E,0xA4,0xEB,0x85,0xC2,0x1C,0xE0,0xAB,
    0x9D,0xAA,0x66,0x33,0x47,0x96,0x6D,0xA7,0xB6,0x1F,0xCD,0x35,0xA8,0x8B,0x22,0x47,
    0xB5,0x8D,0xE6}};
// The donor copies 13 caller cells, appends a closed task type, calls a 14-cell native and returns.
inline std::optional<std::array<std::uint8_t, 35>> Build(const std::uint8_t* donor, std::size_t n) {
    if (!donor || n != kPedWrapper.size() || !std::equal(kPedWrapper.begin(), kPedWrapper.end(), donor))
        return std::nullopt;
    auto bytes = kPedWrapper;
    auto operand = [&](std::size_t at, std::uint32_t value) {
        for (unsigned i = 0; i < 4; ++i)
            bytes[at + 2 + i] = static_cast<std::uint8_t>((value >> (8 * i)) * 0x65u) ^ script::kXboxKeys.a[i];
    };
    operand(19, kTaskType);
    operand(25, 0x4A80260u);
    return bytes;
}
// The item-give wrapper, from pieces of the same donor: enter (9 arguments, no locals), push the 9
// arguments, push the task type, call the 10-cell native, return its one cell.
inline std::optional<std::array<std::uint8_t, 23>> BuildGive(const std::uint8_t* donor, std::size_t n) {
    if (!donor || n != kPedWrapper.size() || !std::equal(kPedWrapper.begin(), kPedWrapper.end(), donor))
        return std::nullopt;
    std::array<std::uint8_t, 23> bytes{};
    std::size_t at = 0;
    const std::uint8_t inv = script::InverseMod256(script::kXboxKeys.mul);
    // One instruction of the donor (its opcode kept), with new operand bytes.
    auto piece = [&](std::size_t from, std::size_t len, std::initializer_list<std::uint8_t> operands) {
        std::copy(kPedWrapper.begin() + from, kPedWrapper.begin() + from + len, bytes.begin() + at);
        std::size_t j = 0;
        for (std::uint8_t v : operands) {
            bytes[at + 2 + j] = static_cast<std::uint8_t>(static_cast<std::uint8_t>(v * inv) ^ script::kXboxKeys.a[j]);
            ++j;
        }
        at += len;
    };
    auto b = [](std::uint32_t v, unsigned i) { return static_cast<std::uint8_t>(v >> (8 * i)); };
    piece(0, 3, {0x90});
    piece(15, 4, {0, 9});
    piece(19, 6, {b(kGiveTaskType, 0), b(kGiveTaskType, 1), b(kGiveTaskType, 2), b(kGiveTaskType, 3)});
    piece(25, 8, {b(kGiveNative, 0), b(kGiveNative, 1), b(kGiveNative, 2), b(kGiveNative, 3), 10, 1});
    piece(33, 2, {});
    return bytes;
}
}  // namespace shvi::gta6::vehicle_experiment
