#pragma once

#include "games/gta6/vi_native_task.h"
#include "games/gta6/vi_vehicle_experiment.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>

namespace shvi::gta6::native_task {

inline constexpr std::uintptr_t kPreferredDistance = 16u << 20;

// Both wrappers use the same program on build 1794606036. Keep the same 4 KiB
// clearance as the tail check, including when the import table follows the code.
inline std::uintptr_t NearStart(std::uintptr_t code, std::uint32_t codeSize, std::uintptr_t imports, std::uint32_t count) {
    static_assert(kProgram == vehicle_experiment::kProgram);
    if (!code || code > UINTPTR_MAX - kPreferredDistance || codeSize != vehicle_experiment::kCodeSize) return 0;
    if (!imports || !count || count >= 4096) return 0;
    const auto bytes = count * script::import::kStride;
    if (imports > UINTPTR_MAX - bytes) return 0;
    const auto end = std::max(code + codeSize, imports + bytes);
    if (end - code >= kPreferredDistance - 0x1000) return 0;
    return end + 0x1000;
}

// The VM keeps unsigned 32-bit offsets from the program code. Only a new reservation
// belongs to the host, even when the compatibility layer has reserved an entire window.
struct PageSearch {
    SYSTEM_INFO info{};
    unsigned reserved = 0, committed = 0, attempts = 0;
    DWORD queryError = 0, allocError = 0;

    PageSearch() { GetSystemInfo(&info); }

    std::uintptr_t Allocate(std::uintptr_t first, std::uintptr_t limit) {
        const auto mask = static_cast<std::uintptr_t>(info.dwAllocationGranularity) - 1;
        const auto page = info.dwPageSize;
        while (first < limit) {
            const auto candidate = (first + mask) & ~mask;
            if (!candidate || candidate < first || candidate >= limit || limit - candidate < page) break;
            auto* address = reinterpret_cast<void*>(candidate);
            MEMORY_BASIC_INFORMATION memory{};
            if (!VirtualQuery(address, &memory, sizeof(memory))) {
                queryError = GetLastError();
                break;
            }
            const auto next = reinterpret_cast<std::uintptr_t>(memory.BaseAddress) + memory.RegionSize;
            if (next <= candidate) break;
            if (memory.State == MEM_RESERVE) ++reserved;
            if (memory.State == MEM_COMMIT) ++committed;
            if (memory.State == MEM_FREE && next - candidate >= page) {
                ++attempts;
                void* p = VirtualAlloc(address, page, MEM_RESERVE | MEM_COMMIT, PAGE_READONLY);
                if (p == address) return candidate;
                if (p) VirtualFree(p, 0, MEM_RELEASE);
                else allocError = GetLastError();
            }
            first = next;
        }
        return 0;
    }
};

}  // namespace shvi::gta6::native_task
