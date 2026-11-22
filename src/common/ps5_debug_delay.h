// SPDX-License-Identifier: GPL-3.0-or-later
// (diagnostics) A causal test of what a frame waits for (docs/ps5/critical-path.md): a place burns
// EDEN_PS5_DELAY_<NAME>_US microseconds, and the frame time says whether it is on the critical path.

#pragma once

#include <atomic>
#include <cstdlib>

#include "common/common_types.h"

namespace Common {

inline std::atomic<u64> g_ps5_delay_frame{};

inline u64 Ps5DelayTicks(const char* name) {
    const char* const value = std::getenv(name);
    return value != nullptr ? std::strtoull(value, nullptr, 10) * 1596 : 0; // (the console's TSC, per us)
}

inline void Ps5DebugDelay(u64 ticks) {
#if defined(__x86_64__)
    if (ticks == 0) {
        return;
    }
    for (const u64 start = __builtin_ia32_rdtsc(); __builtin_ia32_rdtsc() - start < ticks;) {
        __builtin_ia32_pause();
    }
#else
    (void)ticks;
#endif
}

} // namespace Common
