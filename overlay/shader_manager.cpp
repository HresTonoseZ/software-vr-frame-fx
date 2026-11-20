#include "shader_manager.h"

#include <cstdio>
#include <set>

#include <dirent.h>
#include <sys/stat.h>

#include "shader_compiler.h"

namespace fxp = framefx;

namespace {

bool ends_with(const std::string& s, const char* suffix) {
  const size_t n = std::char_traits<char>::length(suffix);
  return s.size() > n && s.compare(s.size() - n, n, suffix) == 0;
}

std::string base_name(const std::string& path) {
  const size_t slash = path.find_last_of('/');
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

}  // namespace

bool ShaderManager::rescan() {
  const std::string dir = fxp::shaders_dir();
  std::set<std::string> seen;
  bool changed = false;

  if (DIR* d = opendir(dir.c_str())) {
    while (dirent* e = readdir(d)) {
      const std::string file = e->d_name;
      if (!ends_with(file, ".glsl")) continue;
      struct stat st {};
      if (stat((dir + "/" + file).c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
      seen.insert(file);
      const Stamp now{int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec, int64_t(st.st_size)};
      auto it = stamps_.find(file);
      if (it != stamps_.end() && it->second.mtime_ns == now.mtime_ns && it->second.size == now.size) continue;
      stamps_[file] = now;
      changed = true;

      std::string text, err;
      fxp::UserShader sh;
      library_.erase(file);
      parse_errors_.erase(file);
      if (!fxp::read_text_file(dir + "/" + file, text))
        parse_errors_[file] = file + ": не удалось прочитать файл";
      else if (!fxp::parse_user_shader(file, text, sh, &err))
        parse_errors_[file] = err;
      else
        library_[file] = std::move(sh);
    }
    closedir(d);
  }

  for (auto it = stamps_.begin(); it != stamps_.end();) {
    if (seen.count(it->first)) {
      ++it;
      continue;
    }
    library_.erase(it->first);
    parse_errors_.erase(it->first);
    it = stamps_.erase(it);
    changed = true;
  }
  if (changed) last_glsl_.clear();  // force a rebuild on the next sync
  return changed;
}

void ShaderManager::sync(const std::vector<fxp::UserShaderState>& states) {
  fxp::Chain chain = fxp::build_chain(states, library_, fxp::fragment_template());
  warnings_ = chain.warnings;
  if (published_ && chain.glsl == last_glsl_) return;
  last_glsl_ = chain.glsl;

  if (chain.glsl.empty()) {
    fxp::spv_write(shm_, nullptr, 0);
    compile_error_.clear();
    published_ = true;
    return;
  }

  std::vector<uint32_t> spv;
  std::string log;
  if (!compile_fragment(chain.glsl, spv, log)) {
    compile_error_ = log.empty() ? "ошибка компиляции" : log;
    std::fprintf(stderr, "[framefx-overlay] shader chain failed:\n%s\n", compile_error_.c_str());
    if (!published_) {
      fxp::spv_write(shm_, nullptr, 0);  // nothing working yet: run the built-in pass
      published_ = true;
    }
    return;
  }
  if (!fxp::spv_write(shm_, spv.data(), spv.size())) {
    compile_error_ = "шейдер слишком большой";
    return;
  }
  compile_error_.clear();
  published_ = true;
}

int check_shader_file(const std::string& path) {
  std::string text, err;
  if (!fxp::read_text_file(path, text)) {
    std::fprintf(stderr, "cannot read %s\n", path.c_str());
    return 2;
  }
  const std::string file = base_name(path);
  fxp::UserShader sh;
  if (!fxp::parse_user_shader(file, text, sh, &err)) {
    std::printf("ОШИБКА: %s\n", err.c_str());
    return 1;
  }
  std::map<std::string, fxp::UserShader> lib{{file, sh}};
  fxp::UserShaderState st;
  st.file = file;
  fxp::Chain chain = fxp::build_chain({st}, lib, fxp::fragment_template());
  for (const std::string& w : chain.warnings) std::printf("предупреждение: %s\n", w.c_str());
  std::vector<uint32_t> spv;
  std::string log;
  if (!compile_fragment(chain.glsl, spv, log)) {
    std::printf("ОШИБКА компиляции:\n%s\n", log.c_str());
    return 1;
  }
  std::printf("OK: \"%s\" (%s), параметров: %zu, SPIR-V: %zu слов\n", sh.name.c_str(),
              sh.pre_stage ? "до LUT" : "после LUT", sh.params.size(), spv.size());
  for (const fxp::ShaderParam& p : sh.params)
    std::printf("  %-16s %s  [%g .. %g] = %g\n", p.id.c_str(), p.label.c_str(), p.min, p.max, p.def);
  return 0;
}
