// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#pragma once

#include <array>
#include <vector>
#include "common/common_types.h"

namespace VideoCore {

// A cell of a climbing vine card's relief: a square of the card's texture, `size` texels a side,
// stood out of the card by the height its painted vines are inflated to (tools/z3dmods/vine_walls.py).
// Its corners are the card's point at the square's corner (`x`, `y`, `z`) and that point moved
// across the square along the texture's columns (`across`) and rows (`down`), each raised `heights`
// off the card (the corners in that order, then the far one), and its texture coordinates likewise.
// It also casts its shadow onto the wall `wall` behind the card.
struct VineInstance {
    float x;
    float y;
    float z;
    float wall;
    float across_x;
    float across_y;
    float across_z;
    float unused0;
    float down_x;
    float down_y;
    float down_z;
    float unused1;
    // The way out of the card, and the marker's normal scale: the marker's normals are read as the
    // game reads its arrays, so the shader writes a unit normal divided by the scale the game
    // multiplies it by.
    float out_x;
    float out_y;
    float out_z;
    float normal_scale;
    // The texture coordinates at the first corner and their steps across and down the cell.
    float u;
    float v;
    float u_step;
    float v_step;
    std::array<float, 4> heights;
    // The card's vertex colour there, 0 to 1.
    float red;
    float green;
    float blue;
    float unused2;
    std::array<float, 4> unused3;
};
static_assert(sizeof(VineInstance) == 128);

// A scene's vines: the marker draw whose position array starts at `marker` (its normals at
// `normals`) is drawn once a cell.
struct VineScene {
    PAddr marker{};
    PAddr normals{};
    std::vector<VineInstance> instances;
};

} // namespace VideoCore
