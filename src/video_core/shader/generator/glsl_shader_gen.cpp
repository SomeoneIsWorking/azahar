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
    vec4 lawn_falloff;
    vec4 lawn_marker;
    vec4 lawn_trail[16];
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

// The blade by its distance from the eye: spread out with its tuft, and drawn into the tuft's root
// as it nears the distance where it goes. Blade n of N goes where the share n / N still stands.
vec3 LawnThinned(vec3 blade) {
    float rank = (float(gl_VertexIndex / 3) + 0.5) / lawn_marker.x;
    float gone = min(lawn_falloff.x / sqrt(rank), lawn_falloff.y);
    float distance = length(lawn_place.xz - lawn_clock.yw);
    float stands = 1.0 - smoothstep(gone * (1.0 - lawn_falloff.z), gone, distance);
    float spread = clamp(distance / lawn_falloff.x, 1.0, lawn_falloff.w);
    return blade * vec3(spread, 1.0, spread) * stands;
}

vec3 LawnPlace(vec3 marker) {
    vec3 blade = LawnThinned(marker);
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

    auto program_source = DecompileProgram(
        setup.GetProgramCode(), setup.GetSwizzleData(), config.state.main_offset, get_input_reg,
        get_output_reg, extra.sanitize_mul,
        config.state.bools_known ? std::optional<u32>{config.state.bools} : std::nullopt);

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
    for (u32 i = 0; i < config.state.num_outputs; ++i) {
        out += fmt::format("    vs_out_attr{} = vec4(0.0, 0.0, 0.0, 1.0);\n", i);
    }
    out += "\n    exec_shader();\n";
    const auto maps = config.state.gs_state.GetSemanticMaps();
    const auto set = [&](VSOutputAttributes::Semantic slot, std::string_view op,
                         std::string_view value) {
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
