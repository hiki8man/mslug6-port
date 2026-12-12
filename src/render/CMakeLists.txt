# Shared PowerVR decoding is available in headless and windowed builds.
# The window target selects one graphics API at configure time.
add_library(dream_render STATIC
  src/display_list.cpp
  src/texture.cpp
  src/framebuffer.cpp
  src/background.cpp
  src/fog.cpp
  src/overlay.cpp
  src/input.cpp
  src/input_menu.cpp
)
target_include_directories(dream_render PUBLIC include)
target_link_libraries(dream_render PUBLIC dream::runtime)
dream_target_defaults(dream_render)
add_library(dream::render ALIAS dream_render)

# The device-independent half is tested on every runner, with or without a GPU.
if(DREAM_BUILD_TESTS)
  add_executable(dream_render_tests tests/test_display_list.cpp tests/test_texture.cpp tests/test_framebuffer.cpp tests/test_presentation.cpp tests/test_tsp.cpp tests/test_background.cpp tests/test_fog.cpp tests/test_overlay.cpp tests/test_input.cpp tests/test_input_menu.cpp ${DREAM_ROOT}/src/runtime/tests/test_main.cpp)
  target_link_libraries(dream_render_tests PRIVATE dream::render)
  target_include_directories(dream_render_tests SYSTEM PRIVATE ${DREAM_ROOT}/third_party/doctest)
  dream_target_defaults(dream_render_tests)
  add_test(NAME render.unit COMMAND dream_render_tests)
endif()

if(NOT DREAM_RENDERER)
  return()
endif()

find_package(SDL3 QUIET CONFIG)
if(NOT SDL3_FOUND)
  if(DREAM_DX11 OR DREAM_DX9 OR DREAM_OPENGL)
    message(FATAL_ERROR "The selected graphics backend needs SDL3. Set SDL3_DIR to its CMake package directory.")
  endif()
  message(STATUS "dream::render: SDL3 is missing; windowed rendering is skipped")
  return()
endif()

if(NOT DREAM_DX11 AND NOT DREAM_DX9 AND NOT DREAM_OPENGL)
  find_package(Vulkan QUIET)
  if(NOT Vulkan_FOUND)
    message(STATUS "dream::render: Vulkan is missing; windowed rendering is skipped")
    return()
  endif()
  find_program(DREAM_GLSLC NAMES glslc HINTS ${Vulkan_GLSLC_EXECUTABLE} "$ENV{VULKAN_SDK}/bin")
  if(NOT DREAM_GLSLC)
    message(STATUS "dream::render: no glslc; the Vulkan backend is skipped")
    return()
  endif()
endif()

set(_imgui_dir ${DREAM_ROOT}/third_party/imgui)
add_library(dream_imgui STATIC
  ${_imgui_dir}/imgui.cpp
  ${_imgui_dir}/imgui_draw.cpp
  ${_imgui_dir}/imgui_tables.cpp
  ${_imgui_dir}/imgui_widgets.cpp
  ${_imgui_dir}/backends/imgui_impl_sdl3.cpp
)
target_include_directories(dream_imgui SYSTEM PUBLIC ${_imgui_dir} ${_imgui_dir}/backends)
target_link_libraries(dream_imgui PUBLIC SDL3::SDL3)
target_compile_features(dream_imgui PUBLIC cxx_std_20)

set(_window_sources src/vk/window.cpp src/vk/arcade_input.cpp src/vk/imgui_overlay.cpp)
set(_shader_dir ${CMAKE_CURRENT_BINARY_DIR}/shaders)
file(MAKE_DIRECTORY ${_shader_dir})

if(DREAM_DX11 OR DREAM_DX9)
  find_program(DREAM_FXC NAMES fxc
    HINTS "$ENV{WindowsSdkVerBinPath}/x64" "$ENV{WindowsSdkDir}/bin/$ENV{WindowsSDKVersion}/x64"
    REQUIRED)
  if(DREAM_DX9)
    set(_backend dx9)
    set(_model 3_0)
    set(_api_libraries d3d9)
    set(_definitions DREAM_WITH_DX9 DREAM_RENDER_ON_WINDOW_THREAD)
  else()
    set(_backend dx11)
    set(_model 5_0)
    set(_api_libraries d3d11 dxgi d3dcompiler)
    set(_definitions DREAM_WITH_DX11)
  endif()

  set(_hlsl ${CMAKE_CURRENT_SOURCE_DIR}/shaders/pvr_${_backend}.hlsl)
  set(_headers)
  foreach(_entry geometry_vertex geometry_pixel present_vertex present_pixel)
    if(_entry MATCHES "vertex$")
      set(_profile vs_${_model})
    else()
      set(_profile ps_${_model})
    endif()
    set(_name ${_backend}_${_entry})
    set(_out ${_shader_dir}/${_name}.h)
    add_custom_command(
      OUTPUT ${_out}
      COMMAND ${DREAM_FXC} /nologo /O3 /T ${_profile} /E ${_entry}
              /Fh ${_out} /Vn ${_name} ${_hlsl}
      DEPENDS ${_hlsl}
      COMMENT "fxc ${_name}"
      VERBATIM)
    list(APPEND _headers ${_out})
  endforeach()

  target_sources(dream_imgui PRIVATE ${_imgui_dir}/backends/imgui_impl_${_backend}.cpp)
  target_link_libraries(dream_imgui PRIVATE ${_api_libraries})
  set(_target dream_render_${_backend})
  add_library(${_target} STATIC ${_window_sources} src/${_backend}/renderer.cpp ${_headers})
  target_include_directories(${_target} PUBLIC include PRIVATE ${_shader_dir})
  target_link_libraries(${_target} PUBLIC dream::render SDL3::SDL3
                        PRIVATE dream_imgui ${_api_libraries})
  target_compile_definitions(${_target} PUBLIC ${_definitions})
  dream_target_defaults(${_target})
  add_library(dream::render_window ALIAS ${_target})
  message(STATUS "dream::render: ${_backend} enabled (fxc ${DREAM_FXC})")
  return()
endif()

if(DREAM_OPENGL)
  find_package(OpenGL REQUIRED)
  target_sources(dream_imgui PRIVATE ${_imgui_dir}/backends/imgui_impl_opengl3.cpp)
  target_link_libraries(dream_imgui PRIVATE ${CMAKE_DL_LIBS})
  add_library(dream_render_gl STATIC ${_window_sources} src/gl/renderer.cpp)
  target_include_directories(dream_render_gl PUBLIC include)
  target_link_libraries(dream_render_gl PUBLIC dream::render SDL3::SDL3
                        PRIVATE dream_imgui OpenGL::GL)
  target_compile_definitions(dream_render_gl PUBLIC DREAM_WITH_OPENGL DREAM_RENDER_ON_WINDOW_THREAD)
  dream_target_defaults(dream_render_gl)
  add_library(dream::render_window ALIAS dream_render_gl)
  message(STATUS "dream::render: OpenGL 3.3 enabled")
  return()
endif()

# Shaders are compiled to SPIR-V at build time and embedded, so a release build carries no shader
# source and needs no compiler at run time. glslc ships with the Vulkan SDK.
set(_spv_dir ${_shader_dir})
set(_spv_headers)
foreach(_shader triangle.vert triangle.frag geometry.vert geometry.frag present.vert present.frag
                sprite_linear_softening.comp sprite_scale_nx_plus.comp sprite_xbrz.comp)
  string(REPLACE "." "_" _sym ${_shader})
  set(_out ${_spv_dir}/${_sym}.h)
  # glslc -mfmt=c emits a bare initialiser list; wrap it in a declaration so the header can just
  # be included.
  add_custom_command(
    OUTPUT ${_out}
    COMMAND ${DREAM_GLSLC} --target-env=vulkan1.1 -O
            -mfmt=c -o ${_out}.inc ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${_shader}
    COMMAND ${CMAKE_COMMAND} -DIN=${_out}.inc -DOUT=${_out} -DSYM=${_sym}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/wrap_spirv.cmake
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${_shader}
            ${CMAKE_CURRENT_SOURCE_DIR}/cmake/wrap_spirv.cmake
    COMMENT "glslc ${_shader}"
    VERBATIM)
  list(APPEND _spv_headers ${_out})
endforeach()
add_custom_target(dream_render_shaders DEPENDS ${_spv_headers})

add_library(dream_render_vk STATIC
  src/vk/context.cpp
  ${_window_sources}
  src/vk/resources.cpp
  src/vk/renderer.cpp
  src/vk/sprite_filter.cpp
  src/vk/texture_cache.cpp
  src/vk/offscreen.cpp
  src/vk/present.cpp
)
add_dependencies(dream_render_vk dream_render_shaders)
target_include_directories(dream_render_vk PUBLIC include PRIVATE ${_spv_dir})
target_link_libraries(dream_render_vk PUBLIC dream::render Vulkan::Vulkan SDL3::SDL3 PRIVATE dream_imgui)
if(NOT WIN32)
  find_package(Threads REQUIRED)
  target_link_libraries(dream_render_vk PUBLIC Threads::Threads)
endif()
target_compile_definitions(dream_render_vk PUBLIC DREAM_WITH_VULKAN)
dream_target_defaults(dream_render_vk)
target_sources(dream_imgui PRIVATE ${_imgui_dir}/backends/imgui_impl_vulkan.cpp)
target_link_libraries(dream_imgui PRIVATE Vulkan::Vulkan)
add_library(dream::render_vk ALIAS dream_render_vk)
add_library(dream::render_window ALIAS dream_render_vk)

# A standalone check that the whole graphics stack works on this machine: opens a window and draws
# a triangle. Not a test (it needs a display); run it by hand.
add_executable(dream_render_probe src/probe_main.cpp)
add_dependencies(dream_render_probe dream_render_shaders)
target_include_directories(dream_render_probe PRIVATE ${_spv_dir})
target_link_libraries(dream_render_probe PRIVATE dream::render_vk)
dream_target_defaults(dream_render_probe)
# Draws a captured display list in a window: the fastest way to see whether the decoder and the
# renderer agree with the hardware. Capture one with `crazytaxi_boot --dump-ta FILE`.
add_executable(dream_render_view src/view_main.cpp)
add_dependencies(dream_render_view dream_render_shaders)
target_include_directories(dream_render_view PRIVATE ${_spv_dir})
target_link_libraries(dream_render_view PRIVATE dream::render_vk)
dream_target_defaults(dream_render_view)

message(STATUS "dream::render: Vulkan backend enabled (glslc ${DREAM_GLSLC})")
