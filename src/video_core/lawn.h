// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#pragma once

#include <array>
#include <functional>
#include <vector>
#include "common/common_types.h"

namespace VideoCore {

// A tuft of a lawn: where its root stands, its turn about y in radians, its colour and its sway
// phase in radians. The colour multiplies the marker's colour output.
struct LawnInstance {
    float x;
    float y;
    float z;
    float turn;
    float red;
    float green;
    float blue;
    float phase;
};
static_assert(sizeof(LawnInstance) == 32);

inline constexpr std::size_t LawnTrailPoints = 16;

// What a lawn draw reads when the marker draws: the game's tick count with an in-between's
// fraction, the camera, and the points the lawn bends away from (x, y, z, how hard 0 to 1).
struct LawnView {
    float ticks{};
    std::array<float, 3> eye{};
    std::array<float, 3> at{};
    std::array<std::array<float, 4>, LawnTrailPoints> trail{};
};

// A scene's lawn: the marker draw whose position array starts at `marker` is drawn once a tuft,
// the tufts sorted by the cells of a grid on x and z.
struct LawnScene {
    PAddr marker{};
    float low_x{};
    float low_z{};
    float cell{};
    u32 columns{};
    u32 rows{};
    // A cell's first tuft, rows of columns, and one past the last tuft.
    std::vector<u32> cell_starts;
    std::vector<LawnInstance> instances;
    // Called at the marker's draw, in the guest state that draw was made in.
    std::function<LawnView()> view;
};

} // namespace VideoCore
