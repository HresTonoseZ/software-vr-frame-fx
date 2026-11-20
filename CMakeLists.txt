cmake_minimum_required(VERSION 3.22)
project(framefx VERSION 0.3.0 LANGUAGES C CXX)

option(FRAMEFX_BUILD_LAYER "Build the Vulkan layer" ON)
option(FRAMEFX_BUILD_OVERLAY "Build the SteamVR dashboard overlay" ON)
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

  add_library(VkLayer_framefx SHARED
    layer/layer.cpp
    layer/log.cpp
    ${SPV_DIR}/fullscreen_vert_spv.h
    ${SPV_DIR}/framefx_frag_spv.h)
  target_include_directories(VkLayer_framefx PRIVATE layer ${SPV_DIR})
  target_link_libraries(VkLayer_framefx PRIVATE framefx_core Vulkan::Headers ${CMAKE_DL_LIBS})
  set_target_properties(VkLayer_framefx PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
  # Loaded into Valve's process: carry our own C++ runtime, export only the entry point.
  target_link_options(VkLayer_framefx PRIVATE -static-libstdc++ -static-libgcc -Wl,--no-undefined -Wl,--exclude-libs,ALL)

  install(TARGETS VkLayer_framefx LIBRARY DESTINATION .)
  install(FILES layer/VkLayer_framefx.json.in DESTINATION .)
endif()

# ------------------------------------------------------------- overlay --
if(FRAMEFX_BUILD_OVERLAY)
  # Headers only (SOURCE_SUBDIR points nowhere so nothing is built); the
  # OpenVR runtime library is loaded from the installed SteamVR at runtime.
  FetchContent_Declare(openvr
    GIT_REPOSITORY https://github.com/ValveSoftware/openvr.git
    GIT_TAG v2.5.1
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR headers-only)
  FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.91.5
    GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(openvr imgui)

  find_library(EGL_LIB EGL REQUIRED)
  find_library(GLES_LIB GLESv2 REQUIRED)

  add_executable(framefx-overlay
    overlay/main.cpp
    overlay/panel.cpp
    overlay/gl_context.cpp
    overlay/png_write.cpp
    overlay/openvr_loader.cpp
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp)
  target_include_directories(framefx-overlay PRIVATE
    overlay ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends ${openvr_SOURCE_DIR}/headers)
  target_compile_definitions(framefx-overlay PRIVATE IMGUI_IMPL_OPENGL_ES3)
  target_link_libraries(framefx-overlay PRIVATE framefx_core ${EGL_LIB} ${GLES_LIB} ${CMAKE_DL_LIBS})
  target_link_options(framefx-overlay PRIVATE -static-libstdc++ -static-libgcc)

  install(TARGETS framefx-overlay RUNTIME DESTINATION .)
  install(FILES overlay/framefx.vrmanifest overlay/icon.png DESTINATION .)
endif()

install(DIRECTORY presets/ DESTINATION presets FILES_MATCHING PATTERN "*.json")
install(PROGRAMS packaging/install.sh packaging/probe.sh DESTINATION .)

# --------------------------------------------------------------- tests --
if(FRAMEFX_BUILD_TESTS)
  enable_testing()
  add_executable(framefx_tests tests/test_core.cpp)
  target_link_libraries(framefx_tests PRIVATE framefx_core)
  target_compile_definitions(framefx_tests PRIVATE FRAMEFX_PRESETS_DIR="${CMAKE_SOURCE_DIR}/presets")
  add_test(NAME core COMMAND framefx_tests)

  if(FRAMEFX_BUILD_LAYER)
    # Compile-checks the shaders even without a GPU.
    add_custom_target(shaders_check ALL DEPENDS ${SPV_DIR}/fullscreen_vert_spv.h ${SPV_DIR}/framefx_frag_spv.h)
  endif()
endif()
