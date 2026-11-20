// Watches ~/.local/share/framefx/user/shaders, parses custom shaders, compiles the
// chain and publishes it to the layer.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "framefx_shm.h"
#include "preset.h"
#include "user_shader.h"

class ShaderManager {
 public:
  explicit ShaderManager(framefx::Shm* shm) : shm_(shm) {}

  // Re-reads files whose size/mtime changed. Returns true if anything changed.
  bool rescan();

  // Makes the layer run `states`. Recompiles only when the generated source
  // changed; on a compile error the last working chain stays active.
  void sync(const std::vector<framefx::UserShaderState>& states);

  std::array<float, framefx::kMaxUserParams> values(const std::vector<framefx::UserShaderState>& states) const {
    return framefx::pack_values(states, library_);
  }

  const std::map<std::string, framefx::UserShader>& library() const { return library_; }
  const std::map<std::string, std::string>& parse_errors() const { return parse_errors_; }
  const std::string& compile_error() const { return compile_error_; }
  const std::vector<std::string>& warnings() const { return warnings_; }

 private:
  struct Stamp {
    int64_t mtime_ns = 0;
    int64_t size = 0;
  };

  framefx::Shm* shm_;
  std::map<std::string, Stamp> stamps_;
  std::map<std::string, framefx::UserShader> library_;
  std::map<std::string, std::string> parse_errors_;
  std::string compile_error_;
  std::vector<std::string> warnings_;
  std::string last_glsl_;
  bool published_ = false;
};

// For `framefx-overlay --check-shader file.glsl`: parse + compile one shader
// as a chain on its own. Prints the result; returns a process exit code.
int check_shader_file(const std::string& path);
