// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdlib>

#include "common/common_types.h"
#include "common/settings.h"

namespace VideoCommon::WritebackSwitches {

inline constexpr u64 DuskbloodsNetworkTestProgramId = 0x0400D1D02399A000ULL;

[[nodiscard]] constexpr bool DuskbloodsDefault(u64 program_id) {
    return program_id == DuskbloodsNetworkTestProgramId;
}

/// Whether the collector's write-backs run for every game, not only the one they were made for: dropped
/// GPU-written images keep their data instead of loading stale or zero pages over it (garbled text or
/// black detail maps where another image samples them). EDEN_NX2_WRITEBACK_ALL: 1 on, 0 off; unset: off
/// until its cost is measured on more games (Fritchii f644bc83dd fixed the same symptom in its own way).
[[nodiscard]] inline bool WritebackForEveryGame() {
    static const bool on = [] {
        const char* const value = std::getenv("EDEN_NX2_WRITEBACK_ALL");
        return value != nullptr && value[0] == '1';
    }();
    return on;
}

[[nodiscard]] inline bool DuskbloodsDefault() {
    return WritebackForEveryGame() || DuskbloodsDefault(Settings::GetCurrentProgramID());
}

[[nodiscard]] inline bool AnyWritebackOn() {
    return DuskbloodsDefault();
}

[[nodiscard]] inline bool UploadStale() {
    return DuskbloodsDefault();
}

} // namespace VideoCommon::WritebackSwitches
