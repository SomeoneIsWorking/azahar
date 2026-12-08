// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#pragma once

#include <cstddef>
#include <string_view>
#include "video_core/renderer_vulkan/vk_common.h"

VK_DEFINE_HANDLE(VmaAllocation)

namespace Vulkan {

class Instance;
class Scheduler;

// A host-written vertex buffer of per-instance data a marker's draw is drawn with (the lawn's
// tufts, the vines' segments), filled once and read by every draw until it is filled again.
class InstanceBuffer {
public:
    InstanceBuffer(const Instance& instance, Scheduler& scheduler);
    ~InstanceBuffer();
    InstanceBuffer(const InstanceBuffer&) = delete;
    InstanceBuffer& operator=(const InstanceBuffer&) = delete;

    // Replaces the buffer with `size` bytes from `data`; `what` names it in a failure.
    void Fill(const void* data, std::size_t size, std::string_view what);
    void Release();

    [[nodiscard]] vk::Buffer Handle() const {
        return buffer;
    }

private:
    const Instance& instance;
    Scheduler& scheduler;
    vk::Buffer buffer{};
    VmaAllocation allocation{};
};

} // namespace Vulkan
