// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <vector>

#include "common/common_types.h"
#include "video_core/engines/maxwell_3d.h"

namespace Vulkan {

class GraphicsPipeline;

/// The graphics pipeline lookup without FixedPipelineState::Refresh (PipelineCache::CleanLookupHit,
/// vk_pipeline_cache_clean.cpp): the registers Refresh reads, as they were at the last Refresh.
struct PipelineCleanLookup {
    struct Range {
        u32 first;
        u32 count;
    };
    bool built{};
    std::vector<Range> ranges;     ///< Read by every Refresh
    std::vector<Range> xfb_ranges; ///< Read while transform feedback is enabled
    std::vector<u32> snapshot;     ///< ranges' words at the last Refresh
    std::vector<u32> xfb_snapshot;
    std::array<u64, 6> hashes{};   ///< graphics_key.unique_hashes at the last Refresh
    const Tegra::Engines::Maxwell3D* maxwell3d{};
    Tegra::Engines::Maxwell3D::Regs::PrimitiveTopology topology{};
    Tegra::Engines::Maxwell3D::EngineHint engine_state{};
    bool squashed_iterated_blend{};
    /// current_pipeline when its key was graphics_key after the last Refresh, else null.
    GraphicsPipeline* pipeline{};
    u64 hits{}, misses{}, verified{}, mismatches{};
};

} // namespace Vulkan
