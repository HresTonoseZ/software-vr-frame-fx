cmake_minimum_required(VERSION 3.22)
project(framefx VERSION 1.2.1 LANGUAGES C CXX)

option(FRAMEFX_BUILD_LAYER "Build the Vulkan layer" ON)
option(FRAMEFX_BUILD_PANEL "Build the settings panel" ON)
option(FRAMEFX_BUILD_TESTS "Build unit tests for the shared core" ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
add_compile_options(-Wall -Wextra -Wno-missing-field-initializers)

include(FetchContent)
set(FETCHCONTENT_QUIET OFF)

FetchContent_Declare(json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(json)

# ---------------------------------------------------------------- core --
add_library(framefx_core STATIC
  common/shm.cpp
  common/preset.cpp
  common/color.cpp
  common/apply.cpp)
target_include_directories(framefx_core PUBLIC common)
target_link_libraries(framefx_core PUBLIC nlohmann_json::nlohmann_json)
set_target_properties(framefx_core PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
find_package(Threads REQUIRED)
target_link_libraries(framefx_core PUBLIC Threads::Threads)

# --------------------------------------------------------------- layer --
if(FRAMEFX_BUILD_LAYER)
  FetchContent_Declare(vulkan_headers
    GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
    GIT_TAG v1.3.280
    GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(vulkan_headers)

  find_program(GLSLANG glslangValidator REQUIRED)
  set(SPV_DIR ${CMAKE_BINARY_DIR}/spv)
  file(MAKE_DIRECTORY ${SPV_DIR})
  function(framefx_shader src var out)
    add_custom_command(
      OUTPUT ${SPV_DIR}/${out}
      COMMAND ${GLSLANG} -V --target-env vulkan1.0 --vn ${var} -o ${SPV_DIR}/${out} ${CMAKE_SOURCE_DIR}/shaders/${src}
      DEPENDS ${CMAKE_SOURCE_DIR}/shaders/${src}
      COMMENT "glslang ${src}")
  endfunction()
  framefx_shader(fullscreen.vert kFullscreenVertSpv fullscreen_vert_spv.h)
  framefx_shader(framefx.frag kFramefxFragSpv framefx_frag_spv.h)
  framefx_shader(lens_scan.comp kLensScanCompSpv lens_scan_comp_spv.h)

  add_library(VkLayer_framefx SHARED
    layer/layer.cpp
    layer/log.cpp
    ${SPV_DIR}/fullscreen_vert_spv.h
    ${SPV_DIR}/framefx_frag_spv.h
    ${SPV_DIR}/lens_scan_comp_spv.h)
  target_include_directories(VkLayer_framefx PRIVATE layer ${SPV_DIR})
  target_link_libraries(VkLayer_framefx PRIVATE framefx_core Vulkan::Headers ${CMAKE_DL_LIBS})
  set_target_properties(VkLayer_framefx PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
  # Loaded into Valve's process: carry our own C++ runtime, export only the entry point.
  target_link_options(VkLayer_framefx PRIVATE -static-libstdc++ -static-libgcc -Wl,--no-undefined -Wl,--exclude-libs,ALL)

  install(TARGETS VkLayer_framefx LIBRARY DESTINATION .)
  install(FILES layer/VkLayer_framefx.json.in DESTINATION .)

  # Image and GPU-time bench (tests/bench): runs the layer on the real GPU with a
  # headless surface. Never part of a release build.
  option(FRAMEFX_BUILD_BENCH "Build the layer bench (test hooks in the layer)" OFF)
  if(FRAMEFX_BUILD_BENCH)
    target_compile_definitions(VkLayer_framefx PRIVATE FRAMEFX_TEST_HOOKS)
    add_executable(framefx_bench tests/bench/pass_bench.cpp)
    target_link_libraries(framefx_bench PRIVATE framefx_core Vulkan::Headers ${CMAKE_DL_LIBS})
    file(READ ${CMAKE_SOURCE_DIR}/layer/VkLayer_framefx.json.in _json)
    string(REPLACE "@FRAMEFX_LAYER_LIBRARY@" "$<TARGET_FILE:VkLayer_framefx>" _json "${_json}")
    file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/bench_layer/VkLayer_framefx.json CONTENT "${_json}")
  endif()
endif()

# --------------------------------------------------------------- panel --
if(FRAMEFX_BUILD_PANEL)
  FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.91.5
    GIT_SHALLOW TRUE)
  # OpenVR (controller haptics): only its one header (openvr.h), downloaded and checked; the runtime
  # library comes from the installed SteamVR and is loaded at runtime (panel/openvr_loader.cpp).
  # The whole OpenVR repository is ~200 MB, so it is not cloned.
  set(openvr_SOURCE_DIR "${CMAKE_BINARY_DIR}/_deps/openvr")
  if(NOT EXISTS "${openvr_SOURCE_DIR}/headers/openvr.h")
    file(DOWNLOAD https://raw.githubusercontent.com/ValveSoftware/openvr/v2.5.1/headers/openvr.h
      "${openvr_SOURCE_DIR}/headers/openvr.h"
      EXPECTED_HASH SHA256=94e5545370159c85f87cd6e15dd3739f7c919fc7a6e869f5e4ed463533a07ed0
      TLS_VERIFY ON)
  endif()
  FetchContent_MakeAvailable(imgui)

  find_package(X11 REQUIRED)
  find_library(EGL_LIB EGL REQUIRED)
  find_library(GLES_LIB GLESv2 REQUIRED)

  add_executable(framefx-panel
    panel/main.cpp
    panel/cli.cpp
    panel/autostart.cpp
    panel/panel.cpp
    panel/x11_window.cpp
    panel/gl_context.cpp
    panel/png_write.cpp
    panel/haptics.cpp
    panel/openvr_loader.cpp
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp)
  target_include_directories(framefx-panel PRIVATE panel ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends ${X11_INCLUDE_DIR}
    ${openvr_SOURCE_DIR}/headers)
  # EGL_NO_X11: keep Xlib's macros out of every file that includes EGL.
  target_compile_definitions(framefx-panel PRIVATE IMGUI_IMPL_OPENGL_ES3 EGL_NO_X11)
  # Version, source commit and GitHub repository (set by CI): About page and `framefx update`.
  set(FRAMEFX_COMMIT "$ENV{GITHUB_SHA}" CACHE STRING "source commit of this build")
  set(FRAMEFX_REPO "$ENV{GITHUB_REPOSITORY}" CACHE STRING "owner/name of the GitHub repository")
  target_compile_definitions(framefx-panel PRIVATE FRAMEFX_VERSION="${PROJECT_VERSION}"
    FRAMEFX_COMMIT="${FRAMEFX_COMMIT}" FRAMEFX_REPO="${FRAMEFX_REPO}")
  target_link_libraries(framefx-panel PRIVATE framefx_core ${X11_LIBRARIES} ${EGL_LIB} ${GLES_LIB} ${CMAKE_DL_LIBS})
  target_link_options(framefx-panel PRIVATE -static-libstdc++ -static-libgcc)

  install(TARGETS framefx-panel RUNTIME DESTINATION .)
  install(FILES panel/icon.png DESTINATION .)
endif()
install(DIRECTORY presets/ DESTINATION presets FILES_MATCHING PATTERN "*.json")
install(FILES LICENSE DESTINATION .)
install(PROGRAMS packaging/install.sh packaging/uninstall.sh packaging/probe.sh packaging/update.sh DESTINATION .)
# VERSION next to the program: the installer shows it, and the About page reads
# the one in app.previous/ to offer a rollback.
file(WRITE "${CMAKE_BINARY_DIR}/VERSION" "${PROJECT_VERSION}\n")
install(FILES "${CMAKE_BINARY_DIR}/VERSION" DESTINATION .)

# --------------------------------------------------------------- tests --
if(FRAMEFX_BUILD_TESTS)
  enable_testing()
  add_executable(framefx_tests tests/test_core.cpp)
  target_link_libraries(framefx_tests PRIVATE framefx_core)
  target_compile_definitions(framefx_tests PRIVATE FRAMEFX_PRESETS_DIR="${CMAKE_SOURCE_DIR}/presets")
  add_test(NAME core COMMAND framefx_tests)

  if(FRAMEFX_BUILD_LAYER)
    # Compile-checks the shaders even without a GPU.
    add_custom_target(shaders_check ALL DEPENDS ${SPV_DIR}/fullscreen_vert_spv.h ${SPV_DIR}/framefx_frag_spv.h
      ${SPV_DIR}/lens_scan_comp_spv.h)
  endif()
endif()
