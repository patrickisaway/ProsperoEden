// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>

#include "common/common_types.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Vulkan {

class Device;
class Scheduler;

/// MihawkGen's neural frame generation (PS5_MihawkGen), in the shape of OpticalFlowFrameGen: the frames presented are
/// kept as the last two in R8G8B8A8 (what the network reads), a frame between them is generated into an image of
/// the chain's own and blitted into the present frame. Its weights are the file LICHII_MIHAWKGEN_WEIGHTS names
/// (the title's own copy), else <user folder>/mihawkgen/network.fgw.
class MihawkGenChain {
public:
    explicit MihawkGenChain(const Device& device, MemoryAllocator& memory_allocator, VkExtent2D extent);
    ~MihawkGenChain();

    /// Whether the generator was made (the weights were found and the network built).
    [[nodiscard]] bool IsValid() const {
        return valid;
    }

    /// The frame just composed (in GENERAL, left in GENERAL) becomes the newer of the two kept.
    void Process(Scheduler& scheduler, VkImage current_frame);

    /// Two frames are kept: one can be generated between them.
    [[nodiscard]] bool IsReady() const {
        return valid && kept >= 2;
    }

    /// The frame at `t` between the last two, into `destination` (left in GENERAL).
    void Generate(Scheduler& scheduler, VkImage destination, f32 t);

private:
    static constexpr u32 Slots = 4; ///< Generated frames in flight: three a game frame at most, and one over

    struct Target {
        vk::Image image;
        vk::ImageView view;
    };

    VkExtent2D extent;
    std::array<Target, 2> frames;          ///< The last two presented, frames[newer] the later
    std::array<Target, Slots> generated;   ///< What the network writes, a slot each
    u32 newer{};
    u32 kept{};
    u32 next_slot{};
    bool valid{};
};

} // namespace Vulkan
