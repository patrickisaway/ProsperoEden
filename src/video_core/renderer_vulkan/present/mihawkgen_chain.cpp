// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

#include "common/fs/path_util.h"
#include "common/logging.h"
#include "video_core/renderer_vulkan/present/mihawkgen_chain.h"
// (after the renderer's Vulkan headers: the bridge names Vulkan's types and includes none)
#include "video_core/renderer_vulkan/present/mihawkgen_bridge.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/vulkan_common/vulkan_device.h"

#ifdef __PROSPERO__
// (the PS5's driver is linked in: its entry is the loader, as in vulkan_instance.cpp)
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance instance,
                                                                             const char* name);
#endif

namespace Vulkan {
namespace {

constexpr VkFormat Format = VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkImageSubresourceRange Colour{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

std::vector<char> ReadWeights() {
    std::vector<std::filesystem::path> places;
    if (const char* const named = std::getenv("LICHII_MIHAWKGEN_WEIGHTS")) {
        places.emplace_back(named);
    }
    places.push_back(Common::FS::GetEdenPath(Common::FS::EdenPath::EdenDir) / "mihawkgen" / "network.fgw");
    for (const auto& place : places) {
        if (std::ifstream file{place, std::ios::binary}) {
            return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
        }
    }
    return {};
}

VkImageMemoryBarrier Barrier(VkImage image, VkAccessFlags from_access, VkAccessFlags to_access,
                             VkImageLayout from, VkImageLayout to) {
    return VkImageMemoryBarrier{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = from_access,
        .dstAccessMask = to_access,
        .oldLayout = from,
        .newLayout = to,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = Colour,
    };
}

VkImageBlit WholeImage(VkExtent2D extent) {
    const VkOffset3D end{static_cast<s32>(extent.width), static_cast<s32>(extent.height), 1};
    return VkImageBlit{
        .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .srcOffsets = {VkOffset3D{0, 0, 0}, end},
        .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .dstOffsets = {VkOffset3D{0, 0, 0}, end},
    };
}

} // Anonymous namespace

MihawkGenChain::MihawkGenChain(const Device& device, MemoryAllocator& memory_allocator,
                               VkExtent2D extent_)
    : extent{extent_} {
#ifdef __PROSPERO__
    const std::vector<char> weights = ReadWeights();
    if (weights.empty()) {
        LOG_ERROR(Render_Vulkan, "MihawkGen: no network.fgw (the title's mihawkgen folder, or the user "
                                 "folder's)");
        return;
    }
    char error[256]{};
    if (!MihawkGen::Create(vk_icdGetInstanceProcAddr, device.GetInstance(), device.GetPhysical(),
                           *device.GetLogical(), extent.width, extent.height, Slots, weights.data(),
                           weights.size(), error, sizeof(error))) {
        LOG_ERROR(Render_Vulkan, "MihawkGen: {}", error);
        return;
    }
    const auto make = [&](Target& target, VkImageUsageFlags usage) {
        target.image = memory_allocator.CreateImage(VkImageCreateInfo{
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = Format,
            .extent = {extent.width, extent.height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = usage,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .queueFamilyIndexCount = 0,
            .pQueueFamilyIndices = nullptr,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        });
        target.view = device.GetLogical().CreateImageView(VkImageViewCreateInfo{
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .image = *target.image,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = Format,
            .components = {},
            .subresourceRange = Colour,
        });
    };
    for (Target& frame : frames) {
        make(frame, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    }
    for (Target& target : generated) {
        make(target, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                         VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    }
    valid = true;
    LOG_INFO(Render_Vulkan, "MihawkGen: the network is ready for {}x{} frames", extent.width,
             extent.height);
#else
    (void)device;
    (void)memory_allocator;
    LOG_ERROR(Render_Vulkan, "MihawkGen is built for the PS5 only");
#endif
}

MihawkGenChain::~MihawkGenChain() {
    if (valid) {
        MihawkGen::Destroy();
    }
}

void MihawkGenChain::Process(Scheduler& scheduler, VkImage current_frame) {
    if (!valid) {
        return;
    }
    newer ^= 1;
    kept = (std::min)(kept + 1, 2U);
    scheduler.Record([source = current_frame, target = *frames[newer].image,
                      region = WholeImage(extent)](vk::CommandBuffer cmdbuf) {
        // The present frame is in GENERAL and goes back to it; the kept copy ends up readable by the network.
        const std::array before{
            Barrier(source,
                    VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                        VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL),
            Barrier(target, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL),
        };
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                   VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                   VK_PIPELINE_STAGE_TRANSFER_BIT,
                               VK_PIPELINE_STAGE_TRANSFER_BIT, 0, {}, {}, before);
        // (a blit, not a copy: the present frame's format need not be the network's)
        cmdbuf.BlitImage(source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, region, VK_FILTER_NEAREST);
        const std::array after{
            Barrier(source, VK_ACCESS_TRANSFER_READ_BIT,
                    VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL),
            Barrier(target, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
        };
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                   VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                               0, {}, {}, after);
    });
}

void MihawkGenChain::Generate(Scheduler& scheduler, VkImage destination, f32 t) {
    if (!IsReady()) {
        return;
    }
    const u32 slot = next_slot;
    next_slot = (next_slot + 1) % Slots;
    scheduler.Record([slot, t, destination, previous = *frames[newer ^ 1].view,
                      next = *frames[newer].view, output = *generated[slot].image,
                      output_view = *generated[slot].view,
                      region = WholeImage(extent)](vk::CommandBuffer cmdbuf) {
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, {}, {},
                               Barrier(output, 0, VK_ACCESS_SHADER_WRITE_BIT,
                                       VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL));
        MihawkGen::Record(*cmdbuf, slot, previous, next, t, output_view);
        const std::array before{
            Barrier(output, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                    VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL),
            Barrier(destination, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL),
        };
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               0, {}, {}, before);
        cmdbuf.BlitImage(output, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, destination,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, region, VK_FILTER_NEAREST);
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                   VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                               0, {}, {},
                               Barrier(destination, VK_ACCESS_TRANSFER_WRITE_BIT,
                                       VK_ACCESS_SHADER_READ_BIT |
                                           VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                       VK_IMAGE_LAYOUT_GENERAL));
    });
}

} // namespace Vulkan
