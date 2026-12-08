// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#pragma once

#include <vector>
#include "common/common_types.h"

namespace VideoCore {

// One end of a vine segment: where the vine's middle runs, its radius, the way it runs, the way out
// of the wall it stands on and how far along the vine it is, in world units, and its bark's colour.
struct VineEnd {
    float x;
    float y;
    float z;
    float radius;
    float along_x;
    float along_y;
    float along_z;
    // The normal input's scale: the marker's normals are read as the game reads its arrays, so
    // the shader writes a unit normal divided by the scale the game multiplies it by.
    float normal_scale;
    float out_x;
    float out_y;
    float out_z;
    float length;
    // The bark's colour, 0 to 1, and how far the vine's middle is from its wall, in radii.
    float red;
    float green;
    float blue;
    float wall;
};

// A segment of a vine: the marker's tube segment drawn from `start` to `end`. Neighbouring
// segments of a vine share their end, so their rings meet.
struct VineInstance {
    VineEnd start;
    VineEnd end;
};
static_assert(sizeof(VineInstance) == 128);

// A scene's vines: the marker draw whose position array starts at `marker` (its normals at
// `normals`) is drawn once a segment.
struct VineScene {
    PAddr marker{};
    PAddr normals{};
    std::vector<VineInstance> instances;
};

} // namespace VideoCore
