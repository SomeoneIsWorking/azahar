// Copyright 2017 Citra Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#pragma once

#include <functional>
#include <optional>
#include <string>
#include "video_core/pica/shader_setup.h"

namespace Pica::Shader::Generator::GLSL {

using RegGetter = std::function<std::string(u32)>;

/**
 * Which of the bool uniforms the program asks for when they have the values `bools` (bit n is
 * uniform n). Compiled for those values, the program is the same for every other value that agrees
 * on the uniforms asked for.
 */
u32 AskedBools(const Pica::ProgramCode& program_code, u32 main_offset, u32 bools);

std::string DecompileProgram(const Pica::ProgramCode& program_code,
                             const Pica::SwizzleData& swizzle_data, u32 main_offset,
                             const RegGetter& inputreg_getter, const RegGetter& outputreg_getter,
                             bool sanitize_mul, std::optional<u32> bools);

} // namespace Pica::Shader::Generator::GLSL
