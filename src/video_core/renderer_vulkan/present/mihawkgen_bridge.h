// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstdint>

// MihawkGen's generator (PS5_MihawkGen, framegen/include/framegen.h) behind plain Vulkan handles. Its sources call
// Vulkan through volk's global pointers, so they and mihawkgen_bridge.cpp are one library compiled with volk.h in
// front of them; the renderer keeps its own dispatch and includes this header after its Vulkan headers.
namespace MihawkGen {

/// Makes the generator for frames of this size and loads the network's weights (network.fgw's bytes). `slots`
/// (1 to 8): how many generated frames may be in flight at once. false with `error` saying which call failed.
bool Create(PFN_vkGetInstanceProcAddr loader, VkInstance instance, VkPhysicalDevice physical_device,
            VkDevice device, uint32_t width, uint32_t height, uint32_t slots, const void* weights,
            size_t weights_size, char* error, size_t error_size);
void Destroy();

/// Records the passes that write the frame at `t` (0 < t < 1) between `previous` and `next` into `output`. The
/// caller owns the barriers: the two inputs are R8G8B8A8_UNORM views in SHADER_READ_ONLY_OPTIMAL, `output` a storage
/// view of an R8G8B8A8_UNORM image in GENERAL. A slot is not used again until its command buffer has completed.
void Record(VkCommandBuffer cmd, uint32_t slot, VkImageView previous, VkImageView next, float t,
            VkImageView output);

} // namespace MihawkGen
