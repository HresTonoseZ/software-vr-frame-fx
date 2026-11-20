// GLSL -> SPIR-V for the generated post-process shader (glslang, in-process).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Compiles a Vulkan GLSL fragment shader. On failure `log` holds glslang's
// messages; file names/lines refer to the user's .glsl thanks to #line.
bool compile_fragment(const std::string& source, std::vector<uint32_t>& spirv, std::string& log);
