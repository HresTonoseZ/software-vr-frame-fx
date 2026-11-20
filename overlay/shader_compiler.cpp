#include "shader_compiler.h"

#include <mutex>

#include <SPIRV/GlslangToSpv.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>

bool compile_fragment(const std::string& source, std::vector<uint32_t>& spirv, std::string& log) {
  static std::once_flag once;
  std::call_once(once, [] { glslang::InitializeProcess(); });

  const auto messages = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules);
  glslang::TShader shader(EShLangFragment);
  const char* text = source.c_str();
  const char* name = "framefx-chain";
  shader.setStringsWithLengthsAndNames(&text, nullptr, &name, 1);
  shader.setEnvInput(glslang::EShSourceGlsl, EShLangFragment, glslang::EShClientVulkan, 100);
  shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_0);
  shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);

  if (!shader.parse(GetDefaultResources(), 450, false, messages)) {
    log = shader.getInfoLog();
    return false;
  }
  glslang::TProgram program;
  program.addShader(&shader);
  if (!program.link(messages)) {
    log = program.getInfoLog();
    return false;
  }
  std::vector<unsigned int> words;
  glslang::GlslangToSpv(*program.getIntermediate(EShLangFragment), words);
  spirv.assign(words.begin(), words.end());
  log.clear();
  return !spirv.empty();
}
