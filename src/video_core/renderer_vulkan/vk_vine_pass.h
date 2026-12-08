// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#pragma once

#include <memory>
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/renderer_vulkan/vk_instance_buffer.h"
#include "video_core/shader/generator/shader_uniforms.h"
#include "video_core/vines.h"

namespace Vulkan {

class Instance;
class Scheduler;

// A scene's vines (video_core/vines.h): the marker drawn once an instance.
class VinePass {
public:
    explicit VinePass(const Instance& instance, Scheduler& scheduler);

    void Set(std::shared_ptr<const VideoCore::VineScene> scene);

    // The style the scene's vines are drawn in.
    [[nodiscard]] VideoCore::VineStyle Style() const {
        return scene ? scene->style : VideoCore::VineStyle::Relief;
    }

    // Whether a draw with this position array is the vines' marker.
    [[nodiscard]] bool Claims(PAddr position_array) const;
    // Whether this array is the marker's normals.
    [[nodiscard]] bool ClaimsNormals(PAddr array) const;

    // Where the player stands from now on.
    void SetPlayer(const VideoCore::VinePlayer& player_) {
        player = player_;
    }

    // Uploads the instances when the scene is new and hands the shader the player. Called at the
    // marker's draw.
    void Prepare(Pica::Shader::Generator::VSUniformData& vs_data);

    // Records the marker's draw of `index_count` indices once a segment; its vertex and index
    // buffers are bound.
    void Record(u32 index_count, s32 vertex_offset);

private:
    const bool supported;
    std::shared_ptr<const VideoCore::VineScene> scene;
    bool uploaded = false;
    VideoCore::VinePlayer player;
    InstanceBuffer buffer;
    Scheduler& scheduler;
};

} // namespace Vulkan
