// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// The graphics pipeline lookup without FixedPipelineState::Refresh. The key is (unique_hashes,
// FixedPipelineState), and Refresh's output depends only on the registers listed in
// BuildCleanWatch, the dirty flags VertexInput and ViewportSwizzles (it recomputes those groups only
// while they are set), dynamic_features (set once), the draw's topology, the engine hint and one
// setting. While all of these equal their values at the last Refresh and the flags are clear,
// Refresh would write the same key and Next(graphics_key) would return current_pipeline: the lookup
// returns it without either. Refresh ran on every lookup, about 1 us of each draw's 10 us on the PS5's
// GPU back thread. From Dr. Sergio's work in zortos293/Lichii#166 as carried in Fritchii (13a51aeca3),
// without its dirty-flag shortcuts: this tree rebuilds blending whatever Dirty::Blending says.
//
// EDEN_NX2_PIPELINE_CLEAN=0 turns it off. EDEN_NX2_PIPELINE_CLEAN_VERIFY=1 runs Refresh on every hit
// as well and logs where the key would have differed (a register missing from the watch list).

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "common/logging.h"
#include "common/settings.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_state_tracker.h"

namespace Vulkan {
namespace {

bool CleanEnabled() {
    static const bool enabled = [] {
        const char* const value = std::getenv("EDEN_NX2_PIPELINE_CLEAN");
        return value == nullptr || value[0] != '0';
    }();
    return enabled;
}

bool CleanVerify() {
    static const bool verify = [] {
        const char* const value = std::getenv("EDEN_NX2_PIPELINE_CLEAN_VERIFY");
        return value != nullptr && value[0] == '1';
    }();
    return verify;
}

} // Anonymous namespace

void PipelineCache::BuildCleanWatch() {
    using Range = PipelineCleanLookup::Range;
    using Maxwell = Tegra::Engines::Maxwell3D::Regs;
    PipelineCleanLookup& clean = *clean_lookup;
    const Maxwell& regs = maxwell3d->regs;
    const DynamicFeatures& features = dynamic_features;
    const auto watch_into = [&regs](std::vector<Range>& ranges, const auto& field) {
        const auto offset = static_cast<size_t>(reinterpret_cast<const char*>(&field) -
                                                reinterpret_cast<const char*>(&regs));
        const size_t first = offset / sizeof(u32);
        const size_t last = (offset + sizeof(field) + sizeof(u32) - 1) / sizeof(u32);
        ranges.push_back({static_cast<u32>(first), static_cast<u32>(last - first)});
    };
    std::vector<Range> ranges;
    const auto watch = [&](const auto& field) { watch_into(ranges, field); };

    // FixedPipelineState::Refresh, always:
    watch(regs.transform_feedback_enabled);
    watch(regs.depth_mode);
    watch(regs.polygon_mode_front);
    watch(regs.tessellation);
    watch(regs.patch_vertices);
    watch(regs.anti_alias_samples_mode);
    watch(regs.blend);                    // ComputeAttachment0DualSourceBlend, the attachments
    watch(regs.blend_per_target_enabled); // the same
    watch(regs.blend_per_target);         // the same
    watch(regs.alpha_test_enabled);
    watch(regs.alpha_test_func);
    watch(regs.alpha_test_ref);
    watch(regs.mandated_early_z);
    watch(regs.zeta_enable);
    watch(regs.zeta.format);
    watch(regs.window_origin);
    watch(regs.provoking_vertex);
    watch(regs.conservative_raster_enable);
    watch(regs.line_anti_alias_enable);
    watch(regs.anti_alias_alpha_control);
    watch(regs.depth_bounds);
    watch(regs.line_stipple_params);
    for (const auto& rt : regs.rt) {
        watch(rt.format);
    }
    watch(regs.point_size);
    // Dirty::VertexInput (both branches) and the static vertex repack:
    watch(regs.vertex_attrib_format);
    const bool repack = !features.has_dynamic_vertex_input && features.has_static_vertex_repack;
    if (!features.has_dynamic_vertex_input) {
        watch(regs.vertex_stream_instances);
        for (const auto& stream : regs.vertex_streams) {
            watch(stream.frequency);
        }
    }
    if (!features.has_extended_dynamic_state || repack) {
        // Strides (DynamicState::Refresh's vertex_strides, the repack): each stream's first word.
        for (const auto& stream : regs.vertex_streams) {
            const auto offset = static_cast<size_t>(reinterpret_cast<const char*>(&stream) -
                                                    reinterpret_cast<const char*>(&regs));
            ranges.push_back({static_cast<u32>(offset / sizeof(u32)), 1});
        }
    }
    // Dirty::ViewportSwizzles:
    for (const auto& viewport : regs.viewport_transform) {
        watch(viewport.swizzle);
    }
    // DynamicState::Refresh (no extended dynamic state):
    if (!features.has_extended_dynamic_state) {
        watch(regs.gl_front_face);
        watch(regs.stencil_front_op);
        watch(regs.stencil_two_side_enable);
        watch(regs.stencil_back_op);
        watch(regs.stencil_enable);
        watch(regs.depth_write_enabled);
        watch(regs.depth_bounds_enable);
        watch(regs.depth_test_enable);
        watch(regs.depth_test_func);
        watch(regs.gl_cull_face);
        watch(regs.gl_cull_test_enabled);
    }
    // DynamicState::Refresh2:
    if (!features.has_extended_dynamic_state_2_logic_op) {
        watch(regs.logic_op);
        if (!features.has_extended_dynamic_state_2) {
            watch(regs.polygon_offset_point_enable);
            watch(regs.polygon_offset_line_enable);
            watch(regs.polygon_offset_fill_enable);
            watch(regs.rasterize_enable);
            watch(regs.primitive_restart);
        }
    }
    // BlendingAttachment::Refresh (no extended dynamic state 3 blending), rebuilt on every Refresh:
    if (!features.has_extended_dynamic_state_3_blend) {
        watch(regs.color_mask_common);
        watch(regs.color_mask);
        watch(regs.iterated_blend);
    }
    // DynamicState::Refresh3:
    if (!features.has_dynamic_state3_logic_op_enable) {
        watch(regs.logic_op);
    }
    if (!features.has_dynamic_state3_depth_clamp_enable) {
        watch(regs.viewport_clip_control);
    }
    if (!features.has_dynamic_state3_line_stipple_enable) {
        watch(regs.line_stipple_enable);
    }

    // Sorted and merged: contiguous words compare as one block.
    const auto merge = [](std::vector<Range> input) {
        std::ranges::sort(input, {}, &Range::first);
        std::vector<Range> merged;
        for (const Range& range : input) {
            if (!merged.empty() && range.first <= merged.back().first + merged.back().count) {
                const u32 end = (std::max)(merged.back().first + merged.back().count,
                                           range.first + range.count);
                merged.back().count = end - merged.back().first;
            } else {
                merged.push_back(range);
            }
        }
        return merged;
    };
    clean.ranges = merge(std::move(ranges));
    // RefreshXfbState, while transform_feedback_enabled (watched above) is set:
    std::vector<Range> xfb_ranges;
    watch_into(xfb_ranges, regs.transform_feedback.controls);
    watch_into(xfb_ranges, regs.stream_out_layout);
    clean.xfb_ranges = merge(std::move(xfb_ranges));

    size_t words = 0;
    for (const Range& range : clean.ranges) {
        words += range.count;
    }
    clean.snapshot.assign(words, 0);
    size_t xfb_words = 0;
    for (const Range& range : clean.xfb_ranges) {
        xfb_words += range.count;
    }
    clean.xfb_snapshot.assign(xfb_words, 0);
    clean.built = true;
    LOG_INFO(Render_Vulkan, "Pipeline lookup without Refresh: watching {} register words in {} ranges{}",
             words, clean.ranges.size(), CleanVerify() ? " (verified against Refresh)" : "");
}

bool PipelineCache::CleanLookupHit() {
    if (!CleanEnabled()) {
        return false;
    }
    PipelineCleanLookup& clean = *clean_lookup;
    if (!clean.built) {
        BuildCleanWatch();
    }
    const auto& flags = maxwell3d->dirty.flags;
    bool hit = clean.pipeline != nullptr && clean.pipeline == current_pipeline &&
               clean.maxwell3d == maxwell3d && !flags[Dirty::VertexInput] &&
               !flags[Dirty::ViewportSwizzles] && clean.hashes == graphics_key.unique_hashes &&
               clean.topology == maxwell3d->draw_manager.draw_state.topology &&
               clean.engine_state == maxwell3d->engine_state &&
               clean.squashed_iterated_blend == Settings::values.use_squashed_iterated_blend;
    if (hit) {
        const u32* const words = maxwell3d->regs.reg_array.data();
        const u32* saved = clean.snapshot.data();
        for (const auto& range : clean.ranges) {
            if (std::memcmp(words + range.first, saved, range.count * sizeof(u32)) != 0) {
                hit = false;
                break;
            }
            saved += range.count;
        }
        if (hit && maxwell3d->regs.transform_feedback_enabled != 0) {
            saved = clean.xfb_snapshot.data();
            for (const auto& range : clean.xfb_ranges) {
                if (std::memcmp(words + range.first, saved, range.count * sizeof(u32)) != 0) {
                    hit = false;
                    break;
                }
                saved += range.count;
            }
        }
    }
    if (!hit) {
        ++clean.misses;
        clean.pipeline = nullptr;
        return false;
    }
    ++clean.hits;
    if (CleanVerify()) {
        // Refresh writes the same key, or a register is missing from the watch list.
        GraphicsPipelineCacheKey check = graphics_key;
        check.state.Refresh(*maxwell3d, dynamic_features);
        ++clean.verified;
        if (!(check == graphics_key) && clean.mismatches++ < 32) {
            LOG_ERROR(Render_Vulkan, "Pipeline lookup without Refresh: the key would have changed "
                                     "({} mismatches in {} checks)",
                      clean.mismatches, clean.verified);
        }
    }
    return true;
}

void PipelineCache::CleanLookupNote(bool usable) {
    if (!CleanEnabled()) {
        return;
    }
    PipelineCleanLookup& clean = *clean_lookup;
    clean.pipeline = usable ? current_pipeline : nullptr;
    if (clean.pipeline == nullptr) {
        return;
    }
    const u32* const words = maxwell3d->regs.reg_array.data();
    u32* saved = clean.snapshot.data();
    for (const auto& range : clean.ranges) {
        std::memcpy(saved, words + range.first, range.count * sizeof(u32));
        saved += range.count;
    }
    if (maxwell3d->regs.transform_feedback_enabled != 0) {
        saved = clean.xfb_snapshot.data();
        for (const auto& range : clean.xfb_ranges) {
            std::memcpy(saved, words + range.first, range.count * sizeof(u32));
            saved += range.count;
        }
    }
    clean.hashes = graphics_key.unique_hashes;
    clean.maxwell3d = maxwell3d;
    clean.topology = maxwell3d->draw_manager.draw_state.topology;
    clean.engine_state = maxwell3d->engine_state;
    clean.squashed_iterated_blend = Settings::values.use_squashed_iterated_blend;
}

} // namespace Vulkan
