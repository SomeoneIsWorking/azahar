// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#include "common/logging/log.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_vine_pass.h"

namespace Vulkan {

VinePass::VinePass(const Instance& instance, Scheduler& scheduler_)
    : supported{instance.MaxVertexInputAttributes() >= VINE_LOCATION + VINE_INPUTS &&
                instance.MaxVertexInputBindings() > LAWN_BINDING},
      buffer{instance, scheduler_}, scheduler{scheduler_} {
    if (!supported) {
        LOG_WARNING(Render_Vulkan, "No vines: the device takes {} vertex inputs and {} bindings",
                    instance.MaxVertexInputAttributes(), instance.MaxVertexInputBindings());
    }
}

void VinePass::Set(std::shared_ptr<const VideoCore::VineScene> scene_) {
    scene = std::move(scene_);
    uploaded = false;
}

bool VinePass::Claims(PAddr position_array) const {
    return supported && scene && scene->marker == position_array && !scene->instances.empty();
}

bool VinePass::ClaimsNormals(PAddr array) const {
    return supported && scene && scene->normals == array && !scene->instances.empty();
}

void VinePass::Prepare(Pica::Shader::Generator::VSUniformData& vs_data) {
    if (!uploaded) {
        uploaded = true;
        buffer.Fill(scene->instances.data(),
                    scene->instances.size() * sizeof(VideoCore::VineInstance), "the vines' instances");
    }
    vs_data.vine_player = Common::Vec4f{player.position[0], player.position[1],
                                        player.position[2], player.present ? 1.0f : 0.0f};
}

void VinePass::Record(u32 index_count, s32 vertex_offset) {
    const u32 count = static_cast<u32>(scene->instances.size());
    scheduler.Record([buffer = buffer.Handle(), count, index_count,
                      vertex_offset](vk::CommandBuffer cmdbuf) {
        cmdbuf.bindVertexBuffers(LAWN_BINDING, buffer, vk::DeviceSize{0});
        cmdbuf.drawIndexed(index_count, count, 0, vertex_offset, 0);
    });
}

} // namespace Vulkan
