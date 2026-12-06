// Script VM wrapper that calls an async native with a closed Task type, for build 1794606036.
// No game code is modified.
#pragma once
#include "games/gta6/vi_script.h"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace shvi::gta6::native_task {
inline constexpr std::uint32_t kProgram = 0x48391B87u;
inline constexpr std::uint32_t kMaxArgs = 15;
// Base type tokens of a closed Task<T> record (record +kGenericBase, base record +0x1C).
inline constexpr std::uint32_t kTaskOfT = 0x8000002Fu, kTask = 0x8000002Eu;
// u32 in a type record: the token of the generic type a closed generic type was made from.
inline constexpr std::size_t kGenericBase = 0x34;
// native.func_0044C5: the game's own 2-cell wrapper, the template every wrapper here follows.
inline constexpr std::uint32_t kDonorOffset = 0x44C5u;
inline constexpr std::uint32_t kDonorType = 0xF80u, kDonorNative = 0x03E8F720u;

inline constexpr std::uint16_t kCaseEnter = 131;     // u8 argc << 4
inline constexpr std::uint16_t kCaseLoadArgs4 = 8;   // u8 first arg, u8 count; copies one 32-byte block, so 4 cells at most
inline constexpr std::uint16_t kCaseLoadArgs = 7;    // u8 first arg, u8 count; copies cell by cell
inline constexpr std::uint32_t kBlockArgs = 4;
inline constexpr std::uint16_t kCasePushI32 = 47;    // i32
inline constexpr std::uint16_t kCaseReturnOne = 145;

// Built-in type System.Threading.Tasks.Task and its method 0, the IsCompleted check every script await runs.
inline constexpr std::uint8_t kBuiltinTask = 0x2E;
inline constexpr std::uint8_t kMethodIsCompleted = 0;

// Appends one instruction, encoded the way the program's code is.
inline void Emit(std::vector<std::uint8_t>& out, std::uint16_t caseId, std::uint64_t operand, bool obfuscated,
                 const script::OperandKeys& k, std::uint16_t opcodeMul) {
    std::uint16_t raw = obfuscated ? script::RawOpcode(caseId, opcodeMul) : caseId;
    out.push_back(static_cast<std::uint8_t>(raw));
    out.push_back(static_cast<std::uint8_t>(raw >> 8));
    std::uint64_t enc = obfuscated ? script::EncodeBlock(operand, k.a, k.mul) : operand;
    for (unsigned i = 0; i + 2u < script::kCaseLength[caseId]; ++i)
        out.push_back(static_cast<std::uint8_t>(enc >> (8 * i)));
}

// enter, push the caller's cells, push the task type, call the native with one more cell, return its task.
inline std::optional<std::vector<std::uint8_t>> Build(std::uint32_t argc, std::uint32_t typeHandle,
                                                      std::uint32_t nativeRva, bool obfuscated,
                                                      const script::OperandKeys& k = script::kXboxKeys,
                                                      std::uint16_t opcodeMul = script::kXboxOpcodeMul) {
    if (argc == 0 || argc > kMaxArgs) return std::nullopt;
    std::vector<std::uint8_t> out;
    Emit(out, kCaseEnter, argc << 4, obfuscated, k, opcodeMul);
    Emit(out, argc <= kBlockArgs ? kCaseLoadArgs4 : kCaseLoadArgs, static_cast<std::uint64_t>(argc) << 8, obfuscated, k,
         opcodeMul);
    Emit(out, kCasePushI32, typeHandle, obfuscated, k, opcodeMul);
    Emit(out, script::kCaseNativeCall,
         nativeRva | static_cast<std::uint64_t>(argc + 1) << 32 | static_cast<std::uint64_t>(1) << 40, obfuscated, k,
         opcodeMul);
    Emit(out, kCaseReturnOne, 0, obfuscated, k, opcodeMul);
    return out;
}

// enter with one cell (the task), push it, call Task.IsCompleted, return its bool.
inline std::vector<std::uint8_t> BuildIsCompleted(bool obfuscated, const script::OperandKeys& k = script::kXboxKeys,
                                                  std::uint16_t opcodeMul = script::kXboxOpcodeMul) {
    std::vector<std::uint8_t> out;
    Emit(out, kCaseEnter, 1 << 4, obfuscated, k, opcodeMul);
    Emit(out, kCaseLoadArgs4, 1 << 8, obfuscated, k, opcodeMul);
    Emit(out, script::kCaseTypeMethodCall, kMethodIsCompleted | kBuiltinTask << 8, obfuscated, k, opcodeMul);
    Emit(out, kCaseReturnOne, 0, obfuscated, k, opcodeMul);
    return out;
}
}  // namespace shvi::gta6::native_task
