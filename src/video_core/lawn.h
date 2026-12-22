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

// Ivy over a wall (tools/z3dmods/ivy.py): a stem step and the leaf at its end, both of the
// marker. The step starts at `origin`, `length` long; the bytes after it are signed (of 127) for
// axis and stem width, wall normal and leaf length, leaf tip and width, leaf facing and flutter,
// then unsigned (of 255) for the card's tint and the phase, the hang at the step's start and end,
// the leaf's light and hue. ivy.py says what each byte's 1 stands for; the shader reads them so.
struct IvyInstance {
    std::array<float, 3> origin;
    float length;
    std::array<s8, 16> directions;
    std::array<u8, 8> shades;
};
static_assert(sizeof(IvyInstance) == 40);

// What a marker draws once an instance of: a lawn's tufts or a wall's ivy.
enum class LawnKind : u8 { Grass = 0, Ivy = 1 };

// A marker draw's mark in the vertex layout and shader config: its position's input register
// plus one, plus 16 for ivy; 0 for a draw of one instance.
constexpr u8 LawnMark(u32 position_register, LawnKind kind) {
    return static_cast<u8>(position_register + 1 + 16 * static_cast<u32>(kind));
}
constexpr u32 LawnRegister(u8 mark) {
    return (mark - 1u) % 16u;
}
constexpr LawnKind LawnKindOf(u8 mark) {
    return static_cast<LawnKind>((mark - 1u) / 16u);
}

inline constexpr std::size_t LawnTrailPoints = 16;

// How a lawn thins with its distance from the eye, in world units: the marker's blades all stand
// up to `full`, past it a share of them that falls with the distance squared, as a tuft's area on
// the screen does, and none from `reach`. The marker's first blades are the last to go.
struct LawnFalloff {
    float full{370.0f};
    float reach{2600.0f};
    // A blade shrinks into its tuft's root over the last part of its way to where it goes.
    float fade{0.3f};
    // Tufts spread and their blades widen with the distance past `full`, up to this many times.
    float spread{2.0f};
};

// What a lawn draw reads when the marker draws: the game's tick count with an in-between's
// fraction, the camera, and the points the lawn bends away from (x, y, z, how hard 0 to 1).
struct LawnView {
    float ticks{};
    std::array<float, 3> eye{};
    std::array<float, 3> at{};
    std::array<std::array<float, 4>, LawnTrailPoints> trail{};
};

// A scene's lawn: the marker draw whose position array starts at `marker` is drawn once a tuft,
// the tufts sorted by the cells of a grid on x and z. A scene's ivy is the same with its own
// marker, `ivy` in place of `instances`.
struct LawnScene {
    LawnKind kind{LawnKind::Grass};
    PAddr marker{};
    float low_x{};
    float low_z{};
    float cell{};
    u32 columns{};
    u32 rows{};
    // A cell's first tuft, rows of columns, and one past the last tuft.
    std::vector<u32> cell_starts;
    std::vector<LawnInstance> instances;
    std::vector<IvyInstance> ivy;
    // Called at the marker's draw, in the guest state that draw was made in.
    std::function<LawnView()> view;
};

} // namespace VideoCore
