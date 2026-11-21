// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// (compiled with -include volk.h, as MihawkGen's own units are: see mihawkgen_bridge.h)
#include "framegen.h"

#include "video_core/renderer_vulkan/present/mihawkgen_bridge.h"

namespace MihawkGen {
namespace {
fg_context* g_context = nullptr;
} // namespace

bool Create(PFN_vkGetInstanceProcAddr loader, VkInstance instance, VkPhysicalDevice physical_device,
            VkDevice device, uint32_t width, uint32_t height, uint32_t slots, const void* weights,
            size_t weights_size, char* error, size_t error_size) {
    Destroy();
    // The generator's Vulkan calls go through the renderer's own driver entry.
    volkInitializeCustom(loader);
    volkLoadInstanceOnly(instance);
    volkLoadDevice(device);
    const fg_create_info info{device, physical_device, width, height, slots, VK_FORMAT_R8G8B8A8_UNORM, 0, 0};
    if (fg_context_create(&info, &g_context, error, error_size) != VK_SUCCESS) {
        g_context = nullptr;
        return false;
    }
    if (fg_context_load_network(g_context, weights, weights_size, error, error_size) != VK_SUCCESS) {
        Destroy();
        return false;
    }
    return true;
}

void Destroy() {
    if (g_context != nullptr) {
        fg_context_destroy(g_context);
        g_context = nullptr;
    }
}

void Record(VkCommandBuffer cmd, uint32_t slot, VkImageView previous, VkImageView next, float t,
            VkImageView output) {
    // (the network reads the two colour frames only; the depth and motion views are unused by it)
    const fg_frame_pair pair{previous, next, previous, next, next, t, 0, 0, 0, 0};
    fg_record_generate(g_context, cmd, slot, FG_METHOD_NEURAL, &pair, output);
}

} // namespace MihawkGen
