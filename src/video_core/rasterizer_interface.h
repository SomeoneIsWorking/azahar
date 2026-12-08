// Copyright 2015-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#pragma once

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include "common/common_types.h"

namespace Pica {
struct OutputVertex;
}

namespace Pica {
struct DisplayTransferConfig;
struct MemoryFillConfig;
} // namespace Pica

namespace VideoCore {

struct LawnScene;
struct VineScene;
struct VinePlayer;

/// The cache's tracked state for a leak check, one line per surface, dirty interval, cached page
/// run and texture cube, keyed by what the line describes
using CacheState = std::map<std::string, std::string>;

enum class LoadCallbackStage {
    Prepare,
    Preload,
    Decompile,
    Build,
    Complete,
};
using DiskResourceLoadCallback =
    std::function<void(LoadCallbackStage, std::size_t, std::size_t, const std::string&)>;

class RasterizerInterface {
public:
    virtual ~RasterizerInterface() = default;

    /// Queues the primitive formed by the given vertices for rendering
    virtual void AddTriangle(const Pica::OutputVertex& v0, const Pica::OutputVertex& v1,
                             const Pica::OutputVertex& v2) = 0;

    /// Draw the current batch of triangles
    virtual void DrawTriangles() = 0;

    /// Notify rasterizer that all caches should be flushed to 3DS memory
    virtual void FlushAll() = 0;

    /// Notify rasterizer that any caches of the specified region should be flushed to 3DS memory
    virtual void FlushRegion(PAddr addr, u32 size) = 0;

    /// Notify rasterizer that any caches of the specified region should be invalidated
    virtual void InvalidateRegion(PAddr addr, u32 size) = 0;

    /// Notify rasterizer that any caches of the specified region should be flushed to 3DS memory
    /// and invalidated
    virtual void FlushAndInvalidateRegion(PAddr addr, u32 size) = 0;

    /// Removes as much state as possible from the rasterizer in preparation for a save/load state
    virtual void ClearAll(bool flush) = 0;

    /// Attempt to use a faster method to perform a display transfer with is_texture_copy = 0
    virtual bool AccelerateDisplayTransfer(const Pica::DisplayTransferConfig&) {
        return false;
    }

    /// Makes screen `screen`'s in-between image from a display transfer, leaving the transfer's
    /// output memory alone; it stands in for the frame before the one that will show at `shown_at`
    virtual bool MakeInBetween(const Pica::DisplayTransferConfig&, u32 screen, PAddr shown_at) {
        return false;
    }

    /// Opens and closes the overlay a replay's GPU work runs in: the cache's state at the close is
    /// its state at the open, and the replay's draws land in copies
    virtual void OpenOverlay() {}
    virtual void CloseOverlay() {}

    /// Reads the cache's tracked state back, surface contents included; slow, for checks only
    virtual CacheState CaptureCacheState() {
        return {};
    }

    /// Attempt to use a faster method to perform a display transfer with is_texture_copy = 1
    virtual bool AccelerateTextureCopy(const Pica::DisplayTransferConfig&) {
        return false;
    }

    /// Attempt to use a faster method to fill a region
    virtual bool AccelerateFill(const Pica::MemoryFillConfig&) {
        return false;
    }

    /// Attempt to draw using hardware shaders
    virtual bool AccelerateDrawBatch([[maybe_unused]] bool is_indexed) {
        return false;
    }

    virtual void LoadDefaultDiskResources(
        [[maybe_unused]] const std::atomic_bool& stop_loading,
        [[maybe_unused]] const DiskResourceLoadCallback& callback) {}

    virtual void SwitchDiskResources([[maybe_unused]] u64 title_id) {}

    /// The lawn drawn at its marker's draw from now on; none draws no lawn
    virtual void SetLawn([[maybe_unused]] std::shared_ptr<const LawnScene> lawn) {}

    /// The vines drawn at their marker's draw from now on; none draws no vines
    virtual void SetVines([[maybe_unused]] std::shared_ptr<const VineScene> vines) {}

    /// Where the player stands for the vines from the next frame on
    virtual void SetVinePlayer([[maybe_unused]] const VinePlayer& player) {}

    /// The ivy drawn at its marker's draw from now on; none draws no ivy
    virtual void SetIvy([[maybe_unused]] std::shared_ptr<const LawnScene> ivy) {}

    static void SetSwitchDiskResourcesCallback(const DiskResourceLoadCallback& callback) {
        switch_disk_resources_callback = callback;
    }

    void SetAccurateMul(bool accurate_mul_) {
        accurate_mul = accurate_mul_;
    }

protected:
    bool accurate_mul = false;

    // Rasterizer gets destroyed on reboot, so make the callback
    // static until a better solution is found.
    static DiskResourceLoadCallback switch_disk_resources_callback;
};
} // namespace VideoCore
