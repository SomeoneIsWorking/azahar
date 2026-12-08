// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#include <cstring>
#include "common/assert.h"
#include "common/logging/log.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_instance_buffer.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

#include <vk_mem_alloc.h>

namespace Vulkan {

InstanceBuffer::InstanceBuffer(const Instance& instance_, Scheduler& scheduler_)
    : instance{instance_}, scheduler{scheduler_} {}

InstanceBuffer::~InstanceBuffer() {
    Release();
}

void InstanceBuffer::Fill(const void* data, std::size_t size, std::string_view what) {
    // The buffer may still be read by recorded draws.
    scheduler.Finish();
    Release();
    const VkBufferCreateInfo buffer_info = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size,
        .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
    };
    const VmaAllocationCreateInfo alloc_info = {
        .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
                 VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO,
    };
    VkBuffer unsafe_buffer{};
    VmaAllocationInfo info{};
    const VkResult result = vmaCreateBuffer(instance.GetAllocator(), &buffer_info, &alloc_info,
                                            &unsafe_buffer, &allocation, &info);
    if (result != VK_SUCCESS) [[unlikely]] {
        LOG_CRITICAL(Render_Vulkan, "Failed allocating {} ({} bytes) with error {}", what, size,
                     result);
        UNREACHABLE();
    }
    buffer = vk::Buffer{unsafe_buffer};
    std::memcpy(info.pMappedData, data, size);
    vmaFlushAllocation(instance.GetAllocator(), allocation, 0, VK_WHOLE_SIZE);
}

void InstanceBuffer::Release() {
    if (buffer) {
        vmaDestroyBuffer(instance.GetAllocator(), static_cast<VkBuffer>(buffer), allocation);
        buffer = vk::Buffer{};
        allocation = {};
    }
}

} // namespace Vulkan
