// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#pragma once

#include <memory>
#include <string_view>
#include <vector>
#include "video_core/lawn.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/renderer_vulkan/vk_instance_buffer.h"

namespace Pica::Shader::Generator {
struct VSUniformData;
}

namespace Vulkan {

class Instance;
class Scheduler;

// A scene's lawn (video_core/lawn.h): the marker's draw drawn once a tuft near the camera, fewer
// of its blades the farther the tuft's cell. Or a scene's ivy, the same way, its marker whole.
class LawnPass {
public:
    explicit LawnPass(const Instance& instance, Scheduler& scheduler, VideoCore::LawnKind kind);
    ~LawnPass();
    LawnPass(const LawnPass&) = delete;
    LawnPass& operator=(const LawnPass&) = delete;

    void Set(std::shared_ptr<const VideoCore::LawnScene> scene);

    // Whether a draw with this position array is the lawn's marker.
    [[nodiscard]] bool Claims(PAddr position_array) const;

    [[nodiscard]] VideoCore::LawnKind Kind() const {
        return kind;
    }

    // Reads the view of the draw of a marker of `index_count` indices into the uniforms, uploads
    // the tufts when the scene is new, and picks the cells to draw. Called at the marker's draw
    // before its uniforms upload.
    void Prepare(Pica::Shader::Generator::VSUniformData& vs_data, u32 index_count);

    // Records the marker's draw of `index_count` indices once a picked tuft; its vertex and
    // index buffers are bound.
    void Record(u32 index_count, s32 vertex_offset);

    // A run of tufts and the share of the marker's blades they draw.
    struct Run {
        u32 first;
        u32 count;
        float share;
    };

private:
    void Pick(const VideoCore::LawnView& view);
    // One [perf] line of a count per lawn draw, at the pass's end.
    void Report(std::string_view what, std::vector<u32>& counts) const;
    [[nodiscard]] std::string_view Name() const;
    // The scene's instances of this pass's kind.
    [[nodiscard]] std::size_t Count() const;

    const Instance& instance;
    Scheduler& scheduler;
    const VideoCore::LawnKind kind;
    const bool supported;
    std::shared_ptr<const VideoCore::LawnScene> scene;
    bool uploaded = false;
    InstanceBuffer buffer;
    std::vector<Run> runs;
    std::vector<u32> blades_drawn;
    std::vector<u32> draws_made;
};

} // namespace Vulkan
