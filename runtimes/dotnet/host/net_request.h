#pragma once
#include <shvi/shvi.h>

#include <algorithm>
#include <cstdint>

namespace shvi::script {

// Shared with NetRequest in ScriptHookVI.Net/Native.cs.
struct NetRequest {
    std::int32_t op;
    std::int32_t n;
    std::uint64_t data[48];
    std::uint64_t ret[16];

    void InvokeNative(const shvi_api* api) {
        api->native_init(data[0]);
        for (int i = 1; i < n; ++i) api->native_push64(data[i]);
        // native_call returns four slots. Serve clears the rest of the reply before dispatch.
        std::copy_n(api->native_call(), 4, ret);
    }
};

}  // namespace shvi::script
