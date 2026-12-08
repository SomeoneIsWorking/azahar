// Copyright 2023-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#include <string_view>
#include <fmt/format.h>

#include "video_core/lawn.h"
#include "video_core/pica/regs_rasterizer.h"
#include "video_core/shader/generator/glsl_shader_decompiler.h"
#include "video_core/shader/generator/glsl_shader_gen.h"
#include "video_core/shader/generator/shader_gen.h"
#include "video_core/vines.h"

using VSOutputAttributes = Pica::RasterizerRegs::VSOutputAttributes;

namespace Pica::Shader::Generator::GLSL {

constexpr std::string_view VSPicaUniformBlockDef = R"(
#ifdef VULKAN
layout (set = 0, binding = 0, std140) uniform vs_pica_data {
#else
layout (binding = 0, std140) uniform vs_pica_data {
#endif
    uint b;
    uvec4 i[4];
    vec4 f[96];
} uniforms;
)";

constexpr std::string_view VSUniformBlockDef = R"(
#ifdef VULKAN
layout (set = 0, binding = 1, std140) uniform vs_data {
#else
layout (binding = 1, std140) uniform vs_data {
#endif
    bool enable_clip1;
    bool flip_viewport;
    vec4 clip_coef;
    vec4 lawn_clock;
    vec4 lawn_trail[16];
    vec4 vine_player;
};

const vec2 EPSILON_Z = vec2(0.000001f, -1.00001f);

vec4 SanitizeVertex(vec4 vtx_pos) {
    float ndc_z = vtx_pos.z / vtx_pos.w;
    if (ndc_z > 0.f && ndc_z < EPSILON_Z[0]) {
        vtx_pos.z = 0.f;
    }
    if (ndc_z < -1.f && ndc_z > EPSILON_Z[1]) {
        vtx_pos.z = -vtx_pos.w;
    }
    return vtx_pos;
}
)";

static std::string GetVertexInterfaceDeclaration(bool is_output, bool use_clip_planes,
                                                 bool separable_shader) {
    std::string out;

    const auto append_variable = [&](std::string_view var, int location) {
        if (separable_shader) {
            out += fmt::format("layout (location={}) ", location);
        }
        out += fmt::format("{}{};\n", is_output ? "out " : "in ", var);
    };

    append_variable("vec4 primary_color", ATTRIBUTE_COLOR);
    append_variable("vec2 texcoord0", ATTRIBUTE_TEXCOORD0);
    append_variable("vec2 texcoord1", ATTRIBUTE_TEXCOORD1);
    append_variable("vec2 texcoord2", ATTRIBUTE_TEXCOORD2);
    append_variable("float texcoord0_w", ATTRIBUTE_TEXCOORD0_W);
    append_variable("vec4 normquat", ATTRIBUTE_NORMQUAT);
    append_variable("vec3 view", ATTRIBUTE_VIEW);

    if (is_output && separable_shader) {
        // gl_PerVertex redeclaration is required for separate shader object
        out += "out gl_PerVertex {\n";
        // Apple Silicon GPU drivers optimize more aggressively, which can create
        // too much variance and cause visual artifacting in games like Pokemon.
#ifdef __APPLE__
        out += "    invariant vec4 gl_Position;\n";
#else
        out += "    vec4 gl_Position;\n";
#endif
        if (use_clip_planes) {
            out += "    float gl_ClipDistance[2];\n";
        }
        out += "};\n";
    }

    return out;
}

std::string GenerateTrivialVertexShader(bool use_clip_planes, bool separable_shader) {
    std::string out;
    if (separable_shader) {
        out += "#extension GL_ARB_separate_shader_objects : enable\n";
    }

    out +=
        fmt::format("layout(location = {}) in vec4 vert_position;\n"
                    "layout(location = {}) in vec4 vert_color;\n"
                    "layout(location = {}) in vec2 vert_texcoord0;\n"
                    "layout(location = {}) in vec2 vert_texcoord1;\n"
                    "layout(location = {}) in vec2 vert_texcoord2;\n"
                    "layout(location = {}) in float vert_texcoord0_w;\n"
                    "layout(location = {}) in vec4 vert_normquat;\n"
                    "layout(location = {}) in vec3 vert_view;\n",
                    ATTRIBUTE_POSITION, ATTRIBUTE_COLOR, ATTRIBUTE_TEXCOORD0, ATTRIBUTE_TEXCOORD1,
                    ATTRIBUTE_TEXCOORD2, ATTRIBUTE_TEXCOORD0_W, ATTRIBUTE_NORMQUAT, ATTRIBUTE_VIEW);

    out += GetVertexInterfaceDeclaration(true, use_clip_planes, separable_shader);
    out += VSUniformBlockDef;

    out += R"(
void main() {
    primary_color = vert_color;
    texcoord0 = vert_texcoord0;
    texcoord1 = vert_texcoord1;
    texcoord2 = vert_texcoord2;
    texcoord0_w = vert_texcoord0_w;
    normquat = vert_normquat;
    view = vert_view;
    vec4 vtx_pos = SanitizeVertex(vert_position);
    if (flip_viewport) {
        vtx_pos.y = -vtx_pos.y;
    }
    gl_Position = vec4(vtx_pos.x, vtx_pos.y, -vtx_pos.z, vtx_pos.w);
)";
    if (use_clip_planes) {
        out += R"(
        gl_ClipDistance[0] = -vtx_pos.z; // fixed PICA clipping plane z <= 0
        if (enable_clip1) {
            gl_ClipDistance[1] = dot(clip_coef, vtx_pos);
        } else {
            gl_ClipDistance[1] = 0.0;
        }
        )";
    }

    out += "}\n";

    return out;
}

std::string_view MakeLoadPrefix(AttribLoadFlags flag) {
    if (True(flag & AttribLoadFlags::Float)) {
        return "";
    } else if (True(flag & AttribLoadFlags::Sint)) {
        return "i";
    } else if (True(flag & AttribLoadFlags::Uint)) {
        return "u";
    }
    return "";
}

// A lawn draw's tuft (VideoCore::LawnInstance) and the blade vertex placed in it, in world units:
// turned and set on the tuft's root, swaying, and bent away from the trail's points.
constexpr std::string_view LawnPrologue = R"(
layout(location = 16) in vec4 lawn_place;
layout(location = 17) in vec4 lawn_tint;

const float LAWN_SWAY = 0.08;
// A foot bends blades under its sole fully and its push fades out to LAWN_REACH units, a
// child's footprint: only a foot within LAWN_DEPTH of the tuft's root, up or down, bends it.
// A blade under the sole leans LAWN_LEAN of its height away from the foot and sinks LAWN_DROP.
const float LAWN_SOLE = 4.0;
const float LAWN_REACH = 11.0;
const float LAWN_DEPTH = 20.0;
const float LAWN_LEAN = 1.0;
const float LAWN_DROP = 0.5;

vec3 LawnPlace(vec3 blade) {
    float c = cos(lawn_place.w);
    float s = sin(lawn_place.w);
    vec3 at = vec3(c * blade.x + s * blade.z, blade.y, c * blade.z - s * blade.x);
    vec3 world = lawn_place.xyz + at;
    float rise = max(at.y, 0.0);
    float t = lawn_clock.x;
    float gust = sin(t * 0.06 + dot(world.xz, vec2(0.011, 0.007)) + lawn_tint.w) +
                 0.5 * sin(t * 0.11 + dot(world.xz, vec2(-0.009, 0.015)) + 2.0 * lawn_tint.w);
    world.xz += vec2(0.8, 0.6) * (LAWN_SWAY * rise * (gust + 0.8));
    vec2 away = vec2(0.0);
    float press = 0.0;
    for (int i = 0; i < 16; i++) {
        vec4 foot = lawn_trail[i];
        vec2 from = world.xz - foot.xz;
        float near = foot.w * (1.0 - smoothstep(LAWN_SOLE, LAWN_REACH, length(from))) *
                     step(abs(lawn_place.y - foot.y), LAWN_DEPTH);
        away += normalize(from + vec2(0.001, 0.0)) * near;
        press = max(press, near);
    }
    float lean = length(away);
    if (lean > 0.0) {
        world.xz += away / lean * (rise * LAWN_LEAN * press);
    }
    world.y -= rise * LAWN_DROP * press;
    return world;
}
)";

// A relief vine draw's two cells (VideoCore::VineStyle::Relief) and the marker's vertex placed on one. A relief
// vertex has x and y 0 or 1, the cell's corner, and z 0 (the first cell) or 2 (the second): the
// card's point there raised its corner's height off the card. A shadow vertex has z 1 or 3: the
// same corner on the wall behind the card, moved away from the key light by how far the vines
// stand off that wall. The card's own fragment shader draws the cell (the texture at the cell's
// coordinates, the card's colour) and shades it from the texture's normal map (FragmentModule's
// vine); what it is handed goes out in the interface's own variables.
constexpr std::string_view ReliefPrologue = R"(
layout(location = 16) in vec4 vine_first_corner;
layout(location = 17) in vec4 vine_first_across;
layout(location = 18) in vec4 vine_first_down;
layout(location = 19) in vec4 vine_first_bits;
layout(location = 20) in vec4 vine_second_corner;
layout(location = 21) in vec4 vine_second_across;
layout(location = 22) in vec4 vine_second_down;
layout(location = 23) in vec4 vine_second_bits;

// Heights are packed 12 bits each up to this many world units (tools/z3dmods/vine_walls.py).
const float VINE_HEIGHT_RANGE = 16.0;
// The relief lies down round the player (vine_player), so a climbing player's limbs stay in front
// of it: flat within VINE_CLEAR_NEAR world units of the axis up the player's body, VINE_BODY high,
// whole beyond VINE_CLEAR_FAR.
const float VINE_BODY = 50.0;
const float VINE_CLEAR_NEAR = 12.0;
const float VINE_CLEAR_FAR = 26.0;
// How far off the card the shadow is cast from, about the vines' middle height.
const float VINE_SHADOW_STAND = 5.0;
const float VINE_SHADOW_LIFT = 0.3;

vec3 vine_normal;
vec2 vine_uv;
float vine_shadow;
vec3 vine_out;
vec3 vine_columns;
vec3 vine_rows;
vec3 vine_color;

uint VineBits(float word) {
    return floatBitsToUint(word) & 0xFFFFFFu;
}

vec3 VinePlace(vec3 marker) {
    bool second = marker.z > 1.5;
    vec4 corner = second ? vine_second_corner : vine_first_corner;
    vec4 across = second ? vine_second_across : vine_first_across;
    vec4 down = second ? vine_second_down : vine_first_down;
    vec4 bits = second ? vine_second_bits : vine_first_bits;
    float lift = marker.z - (second ? 2.0 : 0.0);
    float step = bits.w;
    vine_out = normalize(cross(across.xyz, down.xyz)) * (step < 0.0 ? -1.0 : 1.0);
    vine_columns = normalize(across.xyz);
    vine_rows = normalize(down.xyz);
    uint rgb = VineBits(bits.z);
    vine_color = vec3(float(rgb & 255u), float((rgb >> 8) & 255u), float((rgb >> 16) & 255u)) / 255.0;
    uint first = VineBits(bits.x);
    uint last = VineBits(bits.y);
    vec4 heights = vec4(float(first & 4095u), float(first >> 12), float(last & 4095u), float(last >> 12)) /
                   4095.0 * VINE_HEIGHT_RANGE;
    vec3 base = corner.xyz + across.xyz * marker.x + down.xyz * marker.y;
    if (vine_player.w > 0.5) {
        vec3 foot = vine_player.xyz;
        vec3 nearest = vec3(foot.x, clamp(base.y, foot.y, foot.y + VINE_BODY), foot.z);
        heights *= smoothstep(VINE_CLEAR_NEAR, VINE_CLEAR_FAR, distance(base, nearest));
    }
    vine_uv = vec2(across.w + marker.x * abs(step), down.w - marker.y * abs(step));
    vine_normal = vine_out;
    if (lift > 0.5) {
        // The key light (FragmentModule's vine) casts the cell onto the wall.
        vec3 up = vec3(0.0, 1.0, 0.0) - vine_out * vine_out.y;
        up = length(up) > 0.001 ? normalize(up) : -vine_rows;
        vec3 light = normalize(vine_out * 0.7 + up * 0.6 + cross(up, vine_out) * 0.4);
        // Every cell slides as far, as if it stood VINE_SHADOW_STAND off the card, so the cells'
        // shadows tile as the cells do, none over another.
        float stand = VINE_SHADOW_STAND + corner.w;
        vec3 slide = (light - vine_out * dot(light, vine_out)) / max(dot(light, vine_out), 0.3);
        vine_shadow = 1.0;
        // A little off the wall, so the wall does not fight it for depth.
        return base - vine_out * max(corner.w - VINE_SHADOW_LIFT, 0.0) - slide * stand;
    }
    vine_shadow = 0.0;
    int index = int(marker.x + 0.5) + 2 * int(marker.y + 0.5);
    return base + vine_out * heights[index];
}
)";

// A tube vine draw's segment (VideoCore::VineStyle::Tubes) and the marker's vertex placed on it. A tube
// vertex's x and y go round the vine (cos and sin) and its z runs from the segment's start (0) to
// its end (1); each end carries its own frame, so the rings of neighbouring segments meet. A shadow
// vertex has z 2 to 3 and x -1 or 1: the strip the vine shades on its wall, across the vine and
// moved away from the light. What the vine shader (GenerateTubeFragmentShader) is handed goes out
// in the interface's own variables.
constexpr std::string_view TubePrologue = R"(
layout(location = 16) in vec4 vine_start;
layout(location = 17) in vec4 vine_start_along;
layout(location = 18) in vec4 vine_start_out;
layout(location = 19) in vec4 vine_start_bark;
layout(location = 20) in vec4 vine_end;
layout(location = 21) in vec4 vine_end_along;
layout(location = 22) in vec4 vine_end_out;
layout(location = 23) in vec4 vine_end_bark;

vec3 vine_normal;
vec2 vine_ring;
vec2 vine_length;
vec2 vine_light;
vec4 vine_bark;
float vine_shadow;

vec3 VinePlace(vec3 ring) {
    bool shadow = ring.z > 1.5;
    float t = shadow ? ring.z - 2.0 : ring.z;
    vec3 centre = mix(vine_start.xyz, vine_end.xyz, t);
    float radius = mix(vine_start.w, vine_end.w, t);
    vec3 along = normalize(mix(vine_start_along.xyz, vine_end_along.xyz, t));
    vec3 away = normalize(mix(vine_start_out.xyz, vine_end_out.xyz, t));
    vec3 side = away - along * dot(away, along);
    side = length(side) > 0.001 ? normalize(side) : normalize(cross(along, vec3(0.0, 1.0, 0.0)));
    vec3 other = cross(along, side);
    // The key light comes from above, a little to one side and off the wall.
    vec3 up = vec3(0.0, 1.0, 0.0) - away * away.y;
    up = length(up) > 0.001 ? normalize(up) : other;
    vec3 right = cross(up, away);
    vec3 light = normalize(away * 0.7 + up * 0.6 + right * 0.4);
    vine_light = vec2(dot(light, side), dot(light, other));
    vine_bark = mix(vine_start_bark, vine_end_bark, t);
    vine_length = vec2(mix(vine_start_out.w, vine_end_out.w, t), 0.0);
    if (shadow) {
        vine_shadow = 1.0;
        vine_ring = vec2(0.0, ring.x);
        vine_normal = away / mix(vine_start_along.w, vine_end_along.w, t);
        vec3 down = light - away * dot(light, away);
        float off = mix(vine_start_bark.w, vine_end_bark.w, t);
        vec3 wall = centre - away * radius * (off - 0.08) - down * radius * (0.6 + 0.3 * off);
        return wall + normalize(cross(away, along)) * ring.x * radius * 1.7;
    }
    vine_shadow = 0.0;
    vine_ring = ring.xy;
    vec3 normal = ring.x * side + ring.y * other;
    vine_normal = normal / mix(vine_start_along.w, vine_end_along.w, t);
    return centre + normal * radius;
}
)";

std::string GenerateTubeFragmentShader() {
    std::string out = "#extension GL_ARB_separate_shader_objects : enable\n";
    const auto input = [&](std::string_view var, int location) {
        out += fmt::format("layout (location = {}) in {};\n", location, var);
    };
    input("vec4 primary_color", ATTRIBUTE_COLOR);
    input("vec2 texcoord0", ATTRIBUTE_TEXCOORD0);
    input("vec2 texcoord1", ATTRIBUTE_TEXCOORD1);
    input("vec2 texcoord2", ATTRIBUTE_TEXCOORD2);
    input("float texcoord0_w", ATTRIBUTE_TEXCOORD0_W);
    input("vec4 normquat", ATTRIBUTE_NORMQUAT);
    input("vec3 view", ATTRIBUTE_VIEW);
    out += R"(
layout (location = 0) out vec4 color;

// texcoord0: where round the vine (x off the wall, y across it); texcoord1.x: how far along the
// vine, in world units; texcoord2: the key light round the vine; texcoord0_w: 1 on the shadow strip;
// normquat: the bark's colour (rgb).

// The shadow on the wall, as a share of the bark's colour.
const float SHADOW = 0.12;

float Hash(vec2 p) {
    return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453);
}

float Noise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(Hash(i), Hash(i + vec2(1.0, 0.0)), f.x),
               mix(Hash(i + vec2(0.0, 1.0)), Hash(i + vec2(1.0, 1.0)), f.x), f.y);
}

const float BAYER[16] = float[](0.0, 8.0, 2.0, 10.0, 12.0, 4.0, 14.0, 6.0,
                                3.0, 11.0, 1.0, 9.0, 15.0, 7.0, 13.0, 5.0);

void main() {
    if (texcoord0_w > 0.5) {
        // The shadow on the wall, darkest under the vine and fading to its edges.
        float fade = 1.0 - smoothstep(0.15, 1.0, abs(texcoord0.y));
        ivec2 cell = ivec2(gl_FragCoord.xy) & 3;
        if (fade * 0.85 <= (BAYER[cell.y * 4 + cell.x] + 0.5) / 16.0) {
            discard;
        }
        color = vec4(normquat.rgb * SHADOW, 1.0);
        return;
    }
    vec2 n = normalize(texcoord0);
    vec2 light = normalize(texcoord2);
    float lambert = max(dot(n, light), 0.0);
    // Bark grain: streaks running along the vine, broken now and then.
    float around = atan(n.y, n.x);
    float along = texcoord1.x;
    float grain = 0.5 * Noise(vec2(around * 6.0, along * 0.03)) +
                  0.3 * Noise(vec2(around * 14.0, along * 0.08)) +
                  0.2 * Noise(vec2(around * 30.0, along * 0.25));
    vec3 bark = normquat.rgb * (0.55 + 0.9 * grain);
    // Knots: small dark spots here and there on the vine, a lighter lip round them.
    float knot = Noise(vec2(along * 0.12, around * 2.5 + 10.0));
    bark *= 1.0 - 0.35 * smoothstep(0.72, 0.95, knot) + 0.1 * smoothstep(0.6, 0.72, knot);
    // The side against the wall is in the wall's shadow; the rim where it meets the wall darkest.
    float contact = smoothstep(-0.95, 0.15, n.x);
    float shade = 0.18 + 0.95 * lambert;
    vec3 lit = bark * shade * mix(0.35, 1.0, contact);
    // A soft highlight along the vine where the light glances towards the eye (off the wall).
    vec2 halfway = normalize(light + vec2(1.0, 0.0));
    lit += vec3(1.0, 0.9, 0.7) * 0.22 * pow(max(dot(n, halfway), 0.0), 18.0) * (0.6 + 0.4 * grain);
    color = vec4(lit, 1.0);
}
)";
    return out;
}

// An ivy draw's instance (VideoCore::IvyInstance) and the marker vertex placed by it, in world
// units: the marker's leaf (z 0: x across from -0.5 to 0.5, y from stalk 0 to tip 1) at the stem
// step's end, or the step itself (z 1 or 2: two crossed strips, x across, y along). The leaf cups
// and curls back, flutters, and is shaded by its cupped side's turn to a light from above;
// whatever hangs swings in the lawn's wind, more the freer it hangs. ivy_tint is what multiplies
// the colour the game's shader made. The scales are tools/z3dmods/ivy.py's.
constexpr std::string_view IvyPrologue = R"(
layout(location = 16) in vec4 ivy_place;
layout(location = 17) in vec4 ivy_axis;
layout(location = 18) in vec4 ivy_normal;
layout(location = 19) in vec4 ivy_tip;
layout(location = 20) in vec4 ivy_facing;
layout(location = 21) in vec4 ivy_color;
layout(location = 22) in vec4 ivy_hang;

const float IVY_STEM_WIDTH = 2.0;
const float IVY_LEAF_LENGTH = 16.0;
const float IVY_LEAF_WIDTH = 2.0;
const float IVY_LIGHT_SCALE = 2.0;
const float IVY_TINT = 2.0;
const float IVY_LEAF_SHARE = 0.75;
const float IVY_STALK = 0.3;
const float IVY_CUP = 0.18;
const float IVY_CURL = 0.12;
const float IVY_FLUTTER = 0.08;
const float IVY_SWING = 0.6;
const float IVY_STEM_LIGHT = 0.5;
const vec3 IVY_WIND = vec3(0.8, 0.0, 0.6);
const vec3 IVY_LIGHT = vec3(0.3, 0.8, 0.5);
const vec3 IVY_YELLOW = vec3(1.15, 1.0, 0.8);
const vec3 IVY_BLUE = vec3(0.85, 1.0, 1.1);

vec3 ivy_tint;

vec3 IvyUnit(vec3 v) {
    return v / max(length(v), 1e-6);
}

float IvyGust(vec3 world) {
    float t = lawn_clock.x;
    return sin(t * 0.06 + dot(world.xz, vec2(0.011, 0.007))) +
           0.5 * sin(t * 0.11 + dot(world.xz, vec2(-0.009, 0.015)));
}

vec3 IvyPlace(vec3 marker) {
    vec3 origin = ivy_place.xyz;
    float len = ivy_place.w;
    vec3 axis = IvyUnit(ivy_axis.xyz);
    vec3 normal = IvyUnit(ivy_normal.xyz);
    vec3 tint = ivy_color.rgb * IVY_TINT;
    if (marker.z < 0.5) {
        float leaf = ivy_normal.w * IVY_LEAF_LENGTH;
        vec3 tip = IvyUnit(ivy_tip.xyz);
        vec3 facing = IvyUnit(ivy_facing.xyz);
        vec3 side = IvyUnit(cross(facing, tip));
        vec3 base = origin + axis * len + normal * IVY_STALK;
        vec3 world = base + tip * (marker.y * leaf) +
                     side * (marker.x * IVY_LEAF_SHARE * ivy_tip.w * IVY_LEAF_WIDTH * leaf) +
                     facing * ((IVY_CUP * abs(marker.x) * 2.0 - IVY_CURL * marker.y * marker.y) * leaf);
        vec3 cupped = IvyUnit(facing - side * (sign(marker.x) * IVY_CUP * 2.0));
        float light = 0.82 + 0.3 * dot(cupped, normalize(IVY_LIGHT));
        world += facing * (ivy_facing.w * IVY_FLUTTER * marker.y * leaf *
                           sin(lawn_clock.x * 0.35 + ivy_color.w * 6.2831853));
        world += IVY_WIND * (IvyGust(base) * IVY_SWING * ivy_hang.y);
        ivy_tint = tint * mix(IVY_YELLOW, IVY_BLUE, ivy_hang.w) *
                   (ivy_hang.z * IVY_LIGHT_SCALE * light * (0.75 + 0.25 * marker.y));
        return world;
    }
    vec3 side = IvyUnit(cross(normal, axis));
    vec3 across = marker.z > 1.5 ? normal : side;
    vec3 world = origin + axis * (marker.y * len) + across * (marker.x * ivy_axis.w * IVY_STEM_WIDTH);
    world += IVY_WIND * (IvyGust(world) * IVY_SWING * mix(ivy_hang.x, ivy_hang.y, marker.y));
    ivy_tint = tint * IVY_STEM_LIGHT;
    return world;
}
)";

std::string GenerateVertexShader(const ShaderSetup& setup, const PicaVSConfig& config,
                                 const ExtraVSConfig& extra) {
    const bool separable_shader = extra.separable_shader;

    std::string out;
    if (separable_shader) {
        out += "#extension GL_ARB_separate_shader_objects : enable\n";
    }

    out += VSPicaUniformBlockDef;
    out += VSUniformBlockDef;

    std::array<bool, 16> used_regs{};
    const auto get_input_reg = [&used_regs](u32 reg) {
        ASSERT(reg < 16);
        used_regs[reg] = true;
        return fmt::format("vs_in_reg{}", reg);
    };

    const auto get_output_reg = [&](u32 reg) -> std::string {
        ASSERT(reg < 16);
        if (config.state.output_map[reg] < config.state.num_outputs) {
            return fmt::format("vs_out_attr{}", config.state.output_map[reg]);
        }
        return "";
    };

    auto program_source =
        DecompileProgram(setup.GetProgramCode(), setup.GetSwizzleData(), config.state.main_offset,
                         get_input_reg, get_output_reg, extra.sanitize_mul);

    if (program_source.empty()) {
        return "";
    }

    // input attributes declaration
    for (std::size_t i = 0; i < used_regs.size(); ++i) {
        if (used_regs[i]) {
            const auto flags = extra.load_flags[i];
            const std::string_view prefix = MakeLoadPrefix(flags);
            out +=
                fmt::format("layout(location = {0}) in {1}vec4 vs_in_typed_reg{0};\n", i, prefix);
            out += fmt::format("vec4 vs_in_reg{0};\n", i);
        }
    }
    out += '\n';

    // A lawn draw is the marker's one tuft drawn once a tuft of the scene, an ivy draw its leaf
    // and stem step once a leaf or step (video_core/lawn.h).
    const u8 lawn_mark = config.state.lawn;
    const bool ivy = lawn_mark != 0 && VideoCore::LawnKindOf(lawn_mark) == VideoCore::LawnKind::Ivy;
    const u32 lawn_position = lawn_mark != 0 ? VideoCore::LawnRegister(lawn_mark) + 1 : 0;
    if (lawn_position != 0) {
        out += ivy ? IvyPrologue : LawnPrologue;
    }
    // A vine draw's register holds its style above the position's input register plus one
    // (VINE_STYLE_SHIFT, video_core/vines.h).
    const u32 vine_position = config.state.vine & VideoCore::VINE_REGISTER_MASK;
    const u32 vine_style = config.state.vine >> VideoCore::VINE_STYLE_SHIFT;
    const bool tubes = vine_style == static_cast<u32>(VideoCore::VineStyle::Tubes);
    const u32 vine_normal = config.state.vine_normal;
    if (vine_position != 0) {
        out += tubes ? TubePrologue : ReliefPrologue;
    }

    if (extra.use_geometry_shader) {
        // output attributes declaration
        for (u32 i = 0; i < config.state.num_outputs; ++i) {
            if (separable_shader) {
                out += fmt::format("layout(location = {}) ", i);
            }
            out += fmt::format("out vec4 vs_out_attr{};\n", i);
        }
        out += "void EmitVtx() {}\n";
    } else {
        out += GetVertexInterfaceDeclaration(true, extra.use_clip_planes, separable_shader);

        // output attributes declaration
        for (u32 i = 0; i < config.state.num_outputs; ++i) {
            out += fmt::format("vec4 vs_out_attr{};\n", i);
        }

        const auto semantic_maps = config.state.gs_state.GetSemanticMaps();

        const auto semantic = [&state = config.state, &semantic_maps](
                                  VSOutputAttributes::Semantic slot_semantic) -> std::string {
            const u32 slot = static_cast<u32>(slot_semantic);
            const u32 attrib = semantic_maps[slot].attribute_index;
            const u32 comp = semantic_maps[slot].component_index;
            if (attrib < state.gs_state.gs_output_attributes_count) {
                return fmt::format("vs_out_attr{}.{}", attrib, "xyzw"[comp]);
            }
            return "1.0";
        };

        out += "vec4 GetVertexQuaternion() {\n";
        out += "    return vec4(" + semantic(VSOutputAttributes::QUATERNION_X) + ", " +
               semantic(VSOutputAttributes::QUATERNION_Y) + ", " +
               semantic(VSOutputAttributes::QUATERNION_Z) + ", " +
               semantic(VSOutputAttributes::QUATERNION_W) + ");\n";
        out += "}\n\n";

        out += "void EmitVtx() {\n";
        out += "    vec4 vtx_pos = vec4(" + semantic(VSOutputAttributes::POSITION_X) + ", " +
               semantic(VSOutputAttributes::POSITION_Y) + ", " +
               semantic(VSOutputAttributes::POSITION_Z) + ", " +
               semantic(VSOutputAttributes::POSITION_W) + ");\n";
        out += "    vtx_pos = SanitizeVertex(vtx_pos);\n";
        out += "    if (flip_viewport) {\n";
        out += "        vtx_pos.y = -vtx_pos.y;\n";
        out += "    }\n";
        out += "    gl_Position = vec4(vtx_pos.x, vtx_pos.y, -vtx_pos.z, vtx_pos.w);\n";
        if (extra.use_clip_planes) {
            out += "    gl_ClipDistance[0] = -vtx_pos.z;\n"; // fixed PICA clipping plane z <= 0
            out += "    if (enable_clip1) {\n";
            out += "        gl_ClipDistance[1] = dot(clip_coef, vtx_pos);\n";
            out += "    } else {\n";
            out += "        gl_ClipDistance[1] = 0.0;\n";
            out += "    }\n\n";
        }

        out += "    normquat = GetVertexQuaternion();\n";
        out += "    vec4 vtx_color = vec4(" + semantic(VSOutputAttributes::COLOR_R) + ", " +
               semantic(VSOutputAttributes::COLOR_G) + ", " +
               semantic(VSOutputAttributes::COLOR_B) + ", " +
               semantic(VSOutputAttributes::COLOR_A) + ");\n";
        out += "    primary_color = min(abs(vtx_color), vec4(1.0));\n\n";

        out += "    texcoord0 = vec2(" + semantic(VSOutputAttributes::TEXCOORD0_U) + ", " +
               semantic(VSOutputAttributes::TEXCOORD0_V) + ");\n";
        out += "    texcoord1 = vec2(" + semantic(VSOutputAttributes::TEXCOORD1_U) + ", " +
               semantic(VSOutputAttributes::TEXCOORD1_V) + ");\n\n";

        out += "    texcoord0_w = " + semantic(VSOutputAttributes::TEXCOORD0_W) + ";\n";
        out += "    view = vec3(" + semantic(VSOutputAttributes::VIEW_X) + ", " +
               semantic(VSOutputAttributes::VIEW_Y) + ", " + semantic(VSOutputAttributes::VIEW_Z) +
               ");\n\n";

        out += "    texcoord2 = vec2(" + semantic(VSOutputAttributes::TEXCOORD2_U) + ", " +
               semantic(VSOutputAttributes::TEXCOORD2_V) + ");\n\n";
        if (config.state.vine != 0 && tubes) {
            // A tube vine draw hands the bark shader its own values instead (TubePrologue).
            out += "    texcoord0 = vine_ring;\n";
            out += "    texcoord1 = vine_length;\n";
            out += "    texcoord2 = vine_light;\n";
            out += "    texcoord0_w = vine_shadow;\n";
            out += "    normquat = vine_bark;\n";
        } else if (config.state.vine != 0) {
            // A vine draw hands the card's fragment shader the cell's texture coordinates and
            // the card's colour, scaled as the marker's grey came out of the game's shader, and
            // the shading its own values (ReliefPrologue, FragmentModule's vine).
            out += "    texcoord0 = vine_uv;\n";
            out += "    primary_color = min(abs(vtx_color) * vec4(vine_color / 0.5, 1.0), "
                   "vec4(1.0));\n";
            out += "    normquat = vec4(vine_out, vine_shadow);\n";
            out += "    view = vine_columns;\n";
            out += "    texcoord1 = vine_rows.xy;\n";
            out += "    texcoord2 = vec2(vine_rows.z, 0.0);\n";
        }
        out += "}\n";
    }

    out += "bool exec_shader();\n\n";

    out += "\nvoid main() {\n";
    for (std::size_t i = 0; i < used_regs.size(); ++i) {
        if (used_regs[i]) {
            out += fmt::format("vs_in_reg{0} = vec4(vs_in_typed_reg{0});\n", i);
            if (True(extra.load_flags[i] & AttribLoadFlags::ZeroW)) {
                out += fmt::format("vs_in_reg{0}.w = 0;\n", i);
            }
        }
    }
    if (lawn_position != 0 && used_regs[lawn_position - 1]) {
        out += fmt::format("vs_in_reg{0}.xyz = {1}(vs_in_reg{0}.xyz);\n", lawn_position - 1,
                           ivy ? "IvyPlace" : "LawnPlace");
    }
    if (vine_position != 0 && used_regs[vine_position - 1]) {
        out += fmt::format("vs_in_reg{0}.xyz = VinePlace(vs_in_reg{0}.xyz);\n", vine_position - 1);
        if (vine_normal != 0 && used_regs[vine_normal - 1]) {
            // The marker's own normal, as the game loads it, has the length that undoes the
            // scale the game's shader multiplies normals by.
            out += tubes ? fmt::format("vs_in_reg{0}.xyz = vine_normal;\n", vine_normal - 1)
                         : fmt::format("vs_in_reg{0}.xyz = vine_normal * length(vs_in_reg{0}.xyz);\n",
                                       vine_normal - 1);
        }
    }
    for (u32 i = 0; i < config.state.num_outputs; ++i) {
        out += fmt::format("    vs_out_attr{} = vec4(0.0, 0.0, 0.0, 1.0);\n", i);
    }
    out += "\n    exec_shader();\n";
    const auto maps = config.state.gs_state.GetSemanticMaps();
    const auto set = [&](VSOutputAttributes::Semantic slot, std::string_view op, std::string_view value) {
        const auto& map = maps[static_cast<u32>(slot)];
        if (map.attribute_index < config.state.gs_state.gs_output_attributes_count) {
            out += fmt::format("    vs_out_attr{}.{} {} {};\n", map.attribute_index,
                               "xyzw"[map.component_index], op, value);
        }
    };
    if (lawn_position != 0) {
        // The tuft's or the ivy's colour multiplies the colour the game's shader made.
        const std::string_view tint = ivy ? "ivy_tint" : "lawn_tint";
        set(VSOutputAttributes::COLOR_R, "*=", fmt::format("{}.r", tint));
        set(VSOutputAttributes::COLOR_G, "*=", fmt::format("{}.g", tint));
        set(VSOutputAttributes::COLOR_B, "*=", fmt::format("{}.b", tint));
    }
    out += "    EmitVtx();\n}\n\n";

    out += program_source;

    return out;
}

static std::string GetGSCommonSource(const PicaGSConfigState& state,
                                     const ExtraFixedGSConfig& extra) {
    std::string out =
        GetVertexInterfaceDeclaration(true, extra.use_clip_planes, extra.separable_shader);
    out += VSUniformBlockDef;

    out += '\n';
    for (u32 i = 0; i < state.vs_output_attributes_count; ++i) {
        if (extra.separable_shader) {
            out += fmt::format("layout(location = {}) ", i);
        }
        out += fmt::format("in vec4 vs_out_attr{}[];\n", i);
    }

    out += R"(
struct Vertex {
)";
    out += fmt::format("    vec4 attributes[{}];\n", state.gs_output_attributes_count);
    out += "};\n\n";

    const auto semantic_maps = state.GetSemanticMaps();

    const auto semantic =
        [&state, &semantic_maps](VSOutputAttributes::Semantic slot_semantic) -> std::string {
        const u32 slot = static_cast<u32>(slot_semantic);
        const u32 attrib = semantic_maps[slot].attribute_index;
        const u32 comp = semantic_maps[slot].component_index;
        if (attrib < state.gs_output_attributes_count) {
            return fmt::format("vtx.attributes[{}].{}", attrib, "xyzw"[comp]);
        }
        return "1.0";
    };

    out += "vec4 GetVertexQuaternion(Vertex vtx) {\n";
    out += "    return vec4(" + semantic(VSOutputAttributes::QUATERNION_X) + ", " +
           semantic(VSOutputAttributes::QUATERNION_Y) + ", " +
           semantic(VSOutputAttributes::QUATERNION_Z) + ", " +
           semantic(VSOutputAttributes::QUATERNION_W) + ");\n";
    out += "}\n\n";

    out += "void EmitVtx(Vertex vtx, bool quats_opposite) {\n";
    out += "    vec4 vtx_pos = vec4(" + semantic(VSOutputAttributes::POSITION_X) + ", " +
           semantic(VSOutputAttributes::POSITION_Y) + ", " +
           semantic(VSOutputAttributes::POSITION_Z) + ", " +
           semantic(VSOutputAttributes::POSITION_W) + ");\n";
    out += "    vtx_pos = SanitizeVertex(vtx_pos);\n";
    out += "    if (flip_viewport) {\n";
    out += "        vtx_pos.y = -vtx_pos.y;\n";
    out += "    }\n";
    out += "    gl_Position = vec4(vtx_pos.x, vtx_pos.y, -vtx_pos.z, vtx_pos.w);\n";
    if (extra.use_clip_planes) {
        out += "    gl_ClipDistance[0] = -vtx_pos.z;\n"; // fixed PICA clipping plane z <= 0
        out += "    if (enable_clip1) {\n";
        out += "        gl_ClipDistance[1] = dot(clip_coef, vtx_pos);\n";
        out += "    } else {\n";
        out += "        gl_ClipDistance[1] = 0.0;\n";
        out += "    }\n\n";
    }

    out += "    vec4 vtx_quat = GetVertexQuaternion(vtx);\n";
    out += "    normquat = mix(vtx_quat, -vtx_quat, bvec4(quats_opposite));\n\n";

    out += "    vec4 vtx_color = vec4(" + semantic(VSOutputAttributes::COLOR_R) + ", " +
           semantic(VSOutputAttributes::COLOR_G) + ", " + semantic(VSOutputAttributes::COLOR_B) +
           ", " + semantic(VSOutputAttributes::COLOR_A) + ");\n";
    out += "    primary_color = min(abs(vtx_color), vec4(1.0));\n\n";

    out += "    texcoord0 = vec2(" + semantic(VSOutputAttributes::TEXCOORD0_U) + ", " +
           semantic(VSOutputAttributes::TEXCOORD0_V) + ");\n";
    out += "    texcoord1 = vec2(" + semantic(VSOutputAttributes::TEXCOORD1_U) + ", " +
           semantic(VSOutputAttributes::TEXCOORD1_V) + ");\n\n";

    out += "    texcoord0_w = " + semantic(VSOutputAttributes::TEXCOORD0_W) + ";\n";
    out += "    view = vec3(" + semantic(VSOutputAttributes::VIEW_X) + ", " +
           semantic(VSOutputAttributes::VIEW_Y) + ", " + semantic(VSOutputAttributes::VIEW_Z) +
           ");\n\n";

    out += "    texcoord2 = vec2(" + semantic(VSOutputAttributes::TEXCOORD2_U) + ", " +
           semantic(VSOutputAttributes::TEXCOORD2_V) + ");\n\n";

    out += "    EmitVertex();\n";
    out += "}\n";

    out += R"(
bool AreQuaternionsOpposite(vec4 qa, vec4 qb) {
    return (dot(qa, qb) < 0.0);
}

void EmitPrim(Vertex vtx0, Vertex vtx1, Vertex vtx2) {
    EmitVtx(vtx0, false);
    EmitVtx(vtx1, AreQuaternionsOpposite(GetVertexQuaternion(vtx0), GetVertexQuaternion(vtx1)));
    EmitVtx(vtx2, AreQuaternionsOpposite(GetVertexQuaternion(vtx0), GetVertexQuaternion(vtx2)));
    EndPrimitive();
}
)";

    return out;
};

std::string GenerateFixedGeometryShader(const PicaFixedGSConfig& config,
                                        const ExtraFixedGSConfig& extra) {
    const bool separable_shader = extra.separable_shader;

    std::string out;
    if (separable_shader) {
        out += "#extension GL_ARB_separate_shader_objects : enable\n";
    }

    out += R"(
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;

)";

    out += GetGSCommonSource(config.state, extra);

    out += R"(
void main() {
    Vertex prim_buffer[3];
)";
    for (u32 vtx = 0; vtx < 3; ++vtx) {
        out += fmt::format("    prim_buffer[{}].attributes = vec4[{}](", vtx,
                           config.state.gs_output_attributes_count);
        for (u32 i = 0; i < config.state.vs_output_attributes_count; ++i) {
            out += fmt::format("{}vs_out_attr{}[{}]", i == 0 ? "" : ", ", i, vtx);
        }
        out += ");\n";
    }
    out += "    EmitPrim(prim_buffer[0], prim_buffer[1], prim_buffer[2]);\n";
    out += "}\n";

    return out;
}
} // namespace Pica::Shader::Generator::GLSL
