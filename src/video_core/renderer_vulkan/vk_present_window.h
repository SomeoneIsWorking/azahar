// Copyright 2023-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <vector>
#include <queue>
#include "common/polyfill_thread.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"

VK_DEFINE_HANDLE(VmaAllocation)

namespace Frontend {
class EmuWindow;
}

namespace Vulkan {

class Instance;
class Swapchain;
class Scheduler;
class RenderManager;

struct Frame {
    u32 width;
    u32 height;
    VmaAllocation allocation;
    vk::Framebuffer framebuffer;
    vk::Image image;
    vk::ImageView image_view;
    vk::Semaphore render_ready;
    vk::Fence present_done;
    vk::CommandBuffer cmdbuf;
};

class PresentWindow final {
public:
    explicit PresentWindow(Frontend::EmuWindow& emu_window, const Instance& instance,
                           Scheduler& scheduler, bool low_refresh_rate);
    ~PresentWindow();

    /// Waits for all queued frames to finish presenting.
    void WaitPresent();

    /// Returns the last used render frame.
    Frame* GetRenderFrame();

    /// Recreates the render frame to match provided parameters.
    void RecreateFrame(Frame* frame, u32 width, u32 height);

    /// Queues the provided frame for presentation.
    void Present(Frame* frame);

    /// The frontend has another native window, or the same one back
    void NotifySurfaceChanged();

    /// `shown_` is called on the presenting thread once the window system took an image. Set before
    /// the first frame.
    void OnShown(std::function<void()> shown_) {
        shown = std::move(shown_);
    }

    /// Presents every frame handed over, then destroys the swapchain, and on Android the surface,
    /// since a window there takes one producer. The next frame presented makes them again.
    void ReleaseSwapchain();

    [[nodiscard]] vk::RenderPass Renderpass() const noexcept {
        return present_renderpass;
    }

    u32 ImageCount() const noexcept {
        return swapchain.GetImageCount();
    }

    vk::Format GetSurfaceFormat() const noexcept {
        return swapchain.GetSurfaceFormat().format;
    }

private:
    void PresentThread(std::stop_token token);

    void CopyToSwapchain(Frame* frame);

    /// Makes the swapchain, and the surface when there is none, for frames of this one's size;
    /// false while there is no window to present to.
    bool MakeSwapchain(const Frame* frame);

    /// Stops presenting for good and tells the frontend, once.
    void LoseDisplay();

    /// Waits until the window's queues are done with what they were given.
    void WaitQueues();

    /// Destroys the swapchain and its surface.
    void DestroySurface();

    /// Takes a frame that is not shown: only its semaphore and fence are settled.
    void DropFrame(Frame* frame);

    /// Gives a presented or dropped frame back for the next image.
    void FreeFrame(Frame* frame);

    vk::RenderPass CreateRenderpass();

private:
    std::function<void()> shown;
    Frontend::EmuWindow& emu_window;
    const Instance& instance;
    Scheduler& scheduler;
    bool low_refresh_rate;
    vk::SurfaceKHR surface;
    Swapchain swapchain;
    vk::CommandPool command_pool;
    vk::Queue graphics_queue;
    /// Its own one on MoltenVK, else the graphics queue.
    vk::Queue window_queue;
    vk::RenderPass present_renderpass;
    std::vector<Frame> swap_chain;
    std::queue<Frame*> free_queue;
    std::queue<Frame*> present_queue;
    std::chrono::steady_clock::time_point window_slow_until{};
    std::condition_variable free_cv;
    std::condition_variable_any frame_cv;
    std::mutex swapchain_mutex;
    std::mutex queue_mutex;
    std::jthread present_thread;
    bool vsync_enabled{};
    bool blit_supported;
    bool use_present_thread{true};
    /// The native window `surface` is made on, and one whose surface was lost: nothing is made on
    /// that until the frontend says so.
    void* surface_window{};
    void* lost_window{};
    bool display_lost{};
};

} // namespace Vulkan
