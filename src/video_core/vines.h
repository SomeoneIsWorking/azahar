// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#pragma once

#include <array>
#include <vector>
#include "common/common_types.h"

namespace VideoCore {

// How a scene's vines are drawn: each style has its own marker model, its own instance layout and
// its own vertex prologue (shader/generator/glsl_shader_gen.cpp), and the install writes each
// style's files side by side (tools/z3dmods/vine_walls.py, vine_tubes.py). Ivy, the player's other
// 3D choice, is the lawn's (video_core/lawn.h).
enum class VineStyle : u8 {
    // The climbing card's painting in relief: two cells an instance, each 16 floats (the card's
    // point at the cell's corner and the wall's distance behind it, the cell's edges along the
    // texture's columns and rows with its first texture coordinates, then the corners' heights,
    // the card's colour and the cell's texture step as bits), drawn by the card's own fragment
    // shader shaded from its texture's normal map, then its shadow multiplied onto the wall.
    Relief = 0,
    // Designed bark vines: a tube segment an instance, two ends of 16 floats each (where the
    // vine's middle runs and its radius, the way it runs and the normal scale, the way out of the
    // wall and how far along the vine, the bark's colour and the distance from the wall), drawn
    // with the vines' own bark fragment shader.
    Tubes = 1,
};
// A vine draw's vertex layout keeps its style above its position's input register plus one.
inline constexpr u32 VINE_STYLE_SHIFT = 5;
inline constexpr u32 VINE_REGISTER_MASK = (1u << VINE_STYLE_SHIFT) - 1;

// One instance of a scene's vines, 32 floats laid out as its style says.
struct VineInstance {
    std::array<float, 32> words;
};
static_assert(sizeof(VineInstance) == 128);

// Where the player stands, which the relief lies down round so a climbing player stays in front
// of it; `present` false for none.
struct VinePlayer {
    std::array<float, 3> position{};
    bool present{};
};

// A scene's vines: the marker draw whose position array starts at `marker` (its normals at
// `normals`) is drawn once an instance, in `style`.
struct VineScene {
    PAddr marker{};
    PAddr normals{};
    VineStyle style{};
    std::vector<VineInstance> instances;
};

} // namespace VideoCore
