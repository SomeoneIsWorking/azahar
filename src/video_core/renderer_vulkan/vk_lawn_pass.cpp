// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string_view>
#include "common/assert.h"
#include "common/logging/log.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_lawn_pass.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/shader/generator/shader_uniforms.h"

#include <vk_mem_alloc.h>

namespace Vulkan {

namespace {

// Cells whose centre is within each distance of the eye, in world units, draw the marker's
// blades divided by the same entry of LAWN_THINNING; farther cells draw none.
constexpr std::array<float, 3> LAWN_RINGS = {450.0f, 900.0f, 1500.0f};
constexpr std::array<u32, 3> LAWN_THINNING = {1, 2, 4};
// Cells more than this far off the camera's heading, in its cosine, are behind the view.
constexpr float LAWN_SIDE = 0.4f;
// Ivy within this distance of the eye, in world units, draws; it never thins.
constexpr float IVY_REACH = 1500.0f;

// The marker's first indices a run draws: whole blades, at least one.
u32 BladeIndices(u32 index_count, u32 detail) {
    return std::max(3u, index_count / detail / 3 * 3);
}

} // namespace

LawnPass::LawnPass(const Instance& instance_, Scheduler& scheduler_, VideoCore::LawnKind kind_)
    : instance{instance_}, scheduler{scheduler_}, kind{kind_},
      supported{instance.MaxVertexInputAttributes() >= LAWN_LOCATION + LawnInputs(kind) &&
                instance.MaxVertexInputBindings() > LAWN_BINDING} {
    if (!supported) {
        LOG_WARNING(Render_Vulkan, "No {}: the device takes {} vertex inputs and {} bindings",
                    Name(), instance.MaxVertexInputAttributes(), instance.MaxVertexInputBindings());
    }
}

std::string_view LawnPass::Name() const {
    return kind == VideoCore::LawnKind::Ivy ? "ivy" : "lawn";
}

std::size_t LawnPass::Count() const {
    return kind == VideoCore::LawnKind::Ivy ? scene->ivy.size() : scene->instances.size();
}

LawnPass::~LawnPass() {
    Release();
    Report("blades", blades_drawn);
    Report("draws", draws_made);
}

void LawnPass::Report(std::string_view what, std::vector<u32>& counts) const {
    if (counts.empty()) {
        return;
    }
    u64 total = 0;
    for (const u32 count : counts) {
        total += count;
    }
    std::sort(counts.begin(), counts.end());
    const auto at = [&](std::size_t percent) {
        return counts[(counts.size() - 1) * percent / 100];
    };
    LOG_INFO(Render_Vulkan, "[perf] {} {}: p50 {} p99 {} max {} {}/{} draw, total {} {}", Name(),
             what, at(50), at(99), counts.back(), what, Name(), total, what);
}

void LawnPass::Set(std::shared_ptr<const VideoCore::LawnScene> scene_) {
    scene = std::move(scene_);
    uploaded = false;
    runs.clear();
}

bool LawnPass::Claims(PAddr position_array) const {
    return supported && scene && scene->marker == position_array && Count() != 0;
}

void LawnPass::Prepare(Pica::Shader::Generator::VSUniformData& vs_data) {
    if (!uploaded) {
        Upload();
    }
    const VideoCore::LawnView view = scene->view();
    vs_data.lawn_clock = Common::Vec4f{view.ticks, 0.0f, 0.0f, 0.0f};
    for (std::size_t i = 0; i < VideoCore::LawnTrailPoints; i++) {
        const auto& point = view.trail[i];
        vs_data.lawn_trail[i] = Common::Vec4f{point[0], point[1], point[2], point[3]};
    }
    Pick(view);
}

void LawnPass::Upload() {
    // The buffer may still be read by recorded draws.
    scheduler.Finish();
    Release();
    uploaded = true;
    const bool ivy = kind == VideoCore::LawnKind::Ivy;
    const vk::DeviceSize size = ivy ? scene->ivy.size() * sizeof(VideoCore::IvyInstance)
                                    : scene->instances.size() * sizeof(VideoCore::LawnInstance);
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
        LOG_CRITICAL(Render_Vulkan, "Failed allocating the {}'s {} instances with error {}", Name(),
                     Count(), result);
        UNREACHABLE();
    }
    buffer = vk::Buffer{unsafe_buffer};
    std::memcpy(info.pMappedData,
                ivy ? static_cast<const void*>(scene->ivy.data()) : scene->instances.data(), size);
    vmaFlushAllocation(instance.GetAllocator(), allocation, 0, VK_WHOLE_SIZE);
}

void LawnPass::Release() {
    if (buffer) {
        vmaDestroyBuffer(instance.GetAllocator(), static_cast<VkBuffer>(buffer), allocation);
        buffer = vk::Buffer{};
        allocation = {};
    }
}

void LawnPass::Pick(const VideoCore::LawnView& view) {
    runs.clear();
    const VideoCore::LawnScene& lawn = *scene;
    const float heading_x = view.at[0] - view.eye[0];
    const float heading_z = view.at[2] - view.eye[2];
    const float heading = std::hypot(heading_x, heading_z);
    const float half_cell = lawn.cell * 0.75f;
    const bool ivy = kind == VideoCore::LawnKind::Ivy;
    const float far = (ivy ? IVY_REACH : LAWN_RINGS.back()) + half_cell;
    const auto clamp_to = [](float value, u32 count) {
        return static_cast<u32>(std::clamp(value, 0.0f, static_cast<float>(count - 1)));
    };
    const u32 low_column = clamp_to((view.eye[0] - far - lawn.low_x) / lawn.cell, lawn.columns);
    const u32 high_column = clamp_to((view.eye[0] + far - lawn.low_x) / lawn.cell, lawn.columns);
    const u32 low_row = clamp_to((view.eye[2] - far - lawn.low_z) / lawn.cell, lawn.rows);
    const u32 high_row = clamp_to((view.eye[2] + far - lawn.low_z) / lawn.cell, lawn.rows);
    for (u32 row = low_row; row <= high_row; row++) {
        const float centre_z = lawn.low_z + (static_cast<float>(row) + 0.5f) * lawn.cell;
        for (u32 column = low_column; column <= high_column; column++) {
            const u32 cell = row * lawn.columns + column;
            const u32 first = lawn.cell_starts[cell];
            const u32 last = lawn.cell_starts[cell + 1];
            if (first == last) {
                continue;
            }
            const float centre_x = lawn.low_x + (static_cast<float>(column) + 0.5f) * lawn.cell;
            const float x = centre_x - view.eye[0];
            const float z = centre_z - view.eye[2];
            const float distance = std::hypot(x, z);
            if (heading > 0.0f && distance > half_cell &&
                (x * heading_x + z * heading_z) / (distance * heading) <
                    LAWN_SIDE - half_cell / distance) {
                continue;
            }
            const auto ring = std::find_if(LAWN_RINGS.begin(), LAWN_RINGS.end(),
                                           [&](float reach) { return distance < reach; });
            if (ivy ? distance >= IVY_REACH : ring == LAWN_RINGS.end()) {
                continue;
            }
            // Ivy draws all of its marker: its leaf and its stem step are both whole.
            const u32 detail = ivy ? 1u : LAWN_THINNING[ring - LAWN_RINGS.begin()];
            if (!runs.empty() && runs.back().first + runs.back().count == first &&
                runs.back().detail == detail) {
                runs.back().count += last - first;
            } else {
                runs.push_back({first, last - first, detail});
            }
        }
    }
}

void LawnPass::Record(u32 index_count, s32 vertex_offset) {
    if (runs.empty()) {
        return;
    }
    u32 blades = 0;
    for (const Run& run : runs) {
        blades += run.count * (BladeIndices(index_count, run.detail) / 3);
    }
    blades_drawn.push_back(blades);
    draws_made.push_back(static_cast<u32>(runs.size()));
    scheduler.Record(
        [buffer = buffer, runs = runs, index_count, vertex_offset](vk::CommandBuffer cmdbuf) {
            cmdbuf.bindVertexBuffers(LAWN_BINDING, buffer, vk::DeviceSize{0});
            for (const Run& run : runs) {
                cmdbuf.drawIndexed(BladeIndices(index_count, run.detail), run.count, 0,
                                   vertex_offset, run.first);
            }
        });
}

} // namespace Vulkan
