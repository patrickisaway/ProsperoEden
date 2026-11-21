// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string_view>

#include "common/common_types.h"
// The overlay's baked font: how far each character moves the pen, and how large its box is.
#include "video_core/renderer_vulkan/present/perf_overlay_advances.h"

// The performance overlay (the perf_overlay setting), ProsperoEden's: a chip in the frame's corner with one line,
//   VLK 1920X1080 27/60FPS 37.0MS 98% MEM 11.6/13.2G GFX 4.1G
// the renderer, the game's own picture, the frames a second the game makes (and, with frame generation, the frames
// a second shown), the last second's longest frame, the emulation speed when it is not 100%, the memory pool
// taken and its size, and the graphics' part of it. The numbers are coloured by how good they are.
// The frontend measures and sets the figures once a frame; WindowAdaptPass draws the line with perf_overlay.frag,
// whose font (perf_overlay_text.glsl, Montserrat Medium baked into the shader) needs no texture.
namespace Vulkan::PerfOverlay {

/// Frames a second over windows of a second, and the longest interval in the last one. A gap over half a second
/// (a load) starts over instead of counting as a frame rate.
struct Clock {
    double start{-1}, last{-1}, fps{-1}, worst_ms{}, window_worst_ms{};
    unsigned frames{};
    void Present(double now) {
        if (last >= 0 && now - last > 0.5) {
            start = last = now;
            fps = -1;
            worst_ms = 0;
            window_worst_ms = 0;
            frames = 0;
            return;
        }
        if (last >= 0) {
            window_worst_ms = (std::max)(window_worst_ms, (now - last) * 1000.0);
        }
        last = now;
        if (start < 0) {
            start = now;
            return;
        }
        ++frames;
        if (now - start >= 1.0) {
            fps = frames / (now - start);
            worst_ms = window_worst_ms;
            window_worst_ms = 0;
            frames = 0;
            start = now;
        }
    }
};

/// The characters of the line that fit in a Line's words: four to a word, and a 0 after the last.
inline constexpr size_t TextMax = 111;
/// Where the chip stands in a picture 1080 rows high: that far in from the top left corner.
inline constexpr u32 BoxX = 6, BoxY = 4;

/// The fragment shader's push constants (128 bytes, what Vulkan guarantees): the line, four characters to a
/// word; the chip's width, and where it is drawn the picture's height; its corner; and how it is drawn.
struct Line {
    std::array<u32, 28> glyphs{};
    u32 width{}; ///< 0 draws nothing
    u32 x{BoxX}, y{BoxY};
    u32 mode{};
};
static_assert(sizeof(Line) == 128);
/// `mode`: the overlay's mark, its size (the scale times two, in three bits: 2 is 1x) and its colours.
inline constexpr u32 ModeOverlay = 0x80000000u, ModeSize1x = 2u << 28, ModeColours = 0x08000000u;

/// What the frontend measured.
struct Stats {
    double fps{-1};        ///< Frames a second the game makes; below 0 before the first second is over
    double shown_fps{-1};  ///< Frames a second presented, frame generation's included; below 0: as fps
    double worst_ms{};     ///< The last second's longest game frame
    double speed{100};     ///< Emulation speed in percent
    u64 memory_free{}, memory_total{}; ///< The memory pool, in bytes; total 0: not known
    u64 graphics{};        ///< Of what is taken, what the graphics hold; 0: not known
    bool set{};
};

/// The game's own picture, as the renderer last composed it (0 before the first frame).
inline std::atomic<u32> guest_width{0}, guest_height{0};

inline Line MakeLine(const Stats& stats) {
    char line[192]{};
    char piece[64]{};
    size_t used = 0;
    // A piece opens with a space, which is dropped where the line is still empty.
    const auto put = [&](const char* value) {
        const char* const text = used == 0 && *value == ' ' ? value + 1 : value;
        const size_t take = (std::min)(std::strlen(text), TextMax - used);
        std::memcpy(line + used, text, take);
        used += take;
    };
    put("VLK");
    if (const u32 width = guest_width.load(std::memory_order_relaxed),
        height = guest_height.load(std::memory_order_relaxed);
        width != 0 && height != 0) {
        std::snprintf(piece, sizeof(piece), " %uX%u", width, height); // (the baked font has capitals only)
        put(piece);
    }
    if (stats.fps < 0) {
        put(" --FPS --MS");
    } else {
        // With frame generation the display is handed frames the game never made: both rates.
        if (stats.shown_fps < stats.fps + 1.5) {
            std::snprintf(piece, sizeof(piece), " %.0fFPS", stats.fps);
        } else {
            std::snprintf(piece, sizeof(piece), " %.0f/%.0fFPS", stats.fps, stats.shown_fps);
        }
        put(piece);
        std::snprintf(piece, sizeof(piece), " %.1fMS", stats.worst_ms);
        put(piece);
    }
    // Speed only when it is not a full 100: the rates already say the rest.
    if (stats.fps >= 0 && std::fabs(stats.speed - 100.0) > 0.5) {
        std::snprintf(piece, sizeof(piece), " %.0f%%", stats.speed);
        put(piece);
    }
    if (stats.memory_total != 0) {
        constexpr double GiB = 1073741824.0;
        std::snprintf(piece, sizeof(piece), " MEM %.1f/%.1fG",
                      static_cast<double>(stats.memory_total -
                                          (std::min)(stats.memory_free, stats.memory_total)) / GiB,
                      static_cast<double>(stats.memory_total) / GiB);
        put(piece);
        if (stats.graphics != 0) {
            std::snprintf(piece, sizeof(piece), " GFX %.1fG", static_cast<double>(stats.graphics) / GiB);
            put(piece);
        }
    }
    Line result;
    std::memcpy(result.glyphs.data(), line, used); // (the words after it stay 0: the shader stops there)
    // The chip holds the line and a margin of kHudPadUnits either side of it.
    result.width = static_cast<u32>(
        std::lround(HudTextWidth(std::string_view{line, used}, kHudCapUnits) + 2 * kHudPadUnits));
    result.mode = ModeOverlay | ModeSize1x | ModeColours;
    return result;
}

namespace Detail {
inline std::mutex lock;
inline Stats stats;
} // namespace Detail

/// The frontend, once a frame.
inline void Set(const Stats& stats) {
    std::scoped_lock lock{Detail::lock};
    Detail::stats = stats;
    Detail::stats.set = true;
}

/// The renderer: what to draw (not set before the frontend measured anything).
inline Stats Get() {
    std::scoped_lock lock{Detail::lock};
    return Detail::stats;
}

} // namespace Vulkan::PerfOverlay
