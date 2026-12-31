# Shared PowerVR decoding is available in headless and windowed builds.
# The Windows combined build includes Vulkan, D3D11, D3D9Ex and OpenGL 3.3.
add_library(dream_render STATIC
  src/display_list.cpp
  src/texture.cpp
  src/sprite_atlas.cpp
  src/sprite_filter.cpp
  src/linear_sprite_atlas.cpp
  src/joined_sprite_atlas.cpp
  src/framebuffer.cpp
  src/background.cpp
  src/fog.cpp
  src/overlay.cpp
  src/input.cpp
  src/arcade_input.cpp
  src/input_menu.cpp
)
target_include_directories(dream_render PUBLIC include)
target_link_libraries(dream_render PUBLIC dream::runtime)
if(DREAM_EXTRA_FILTERS)
  target_compile_definitions(dream_render PUBLIC DREAM_EXTRA_FILTERS)
endif()
if(DREAM_NATIVE_SCALE)
  target_compile_definitions(dream_render PUBLIC DREAM_NATIVE_SCALE)
endif()
dream_target_defaults(dream_render)
add_library(dream::render ALIAS dream_render)

# The device-independent half is tested on every runner, with or without a GPU.
if(DREAM_BUILD_TESTS)
  add_executable(dream_render_tests tests/test_backend.cpp tests/test_display_list.cpp tests/test_texture.cpp
    tests/test_sprite_atlas.cpp tests/test_linear_sprite_atlas.cpp
    tests/test_joined_sprite_atlas.cpp tests/test_strip_batch.cpp
    tests/test_framebuffer.cpp
    tests/test_presentation.cpp tests/test_tsp.cpp tests/test_background.cpp tests/test_fog.cpp
    tests/test_overlay.cpp tests/test_input.cpp tests/test_input_menu.cpp
    ${DREAM_ROOT}/framework/input/tests/test_profiles.cpp
    ${DREAM_ROOT}/framework/runtime/tests/test_main.cpp)
  target_link_libraries(dream_render_tests PRIVATE dream::render)
  target_include_directories(dream_render_tests SYSTEM PRIVATE ${DREAM_ROOT}/third_party/doctest)
  dream_target_defaults(dream_render_tests)
  add_test(NAME render.unit COMMAND dream_render_tests)
endif()

if(NOT DREAM_RENDERER)
  return()
endif()

if(NOT SDL3_FOUND)
  if(DREAM_DX11 OR DREAM_VULKAN_DX11 OR DREAM_WINDOWS_DX_GL)
    message(FATAL_ERROR "Direct3D 11 needs SDL3. Set SDL3_DIR to its CMake package directory.")
  endif()
  message(STATUS "dream::render: SDL3 is missing; windowed rendering is skipped")
  return()
endif()

if(NOT DREAM_DX11 AND NOT DREAM_WINDOWS_DX_GL)
  find_package(Vulkan QUIET)
  if(NOT Vulkan_FOUND)
    if(DREAM_VULKAN_DX11)
      message(FATAL_ERROR "The combined build needs Vulkan SDK headers and import library")
    endif()
    message(STATUS "dream::render: Vulkan is missing; windowed rendering is skipped")
    return()
  endif()
  find_program(DREAM_GLSLC NAMES glslc HINTS ${Vulkan_GLSLC_EXECUTABLE} "$ENV{VULKAN_SDK}/bin")
  if(NOT DREAM_GLSLC)
    if(DREAM_VULKAN_DX11)
      message(FATAL_ERROR "The combined build needs glslc")
    endif()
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

set(_window_sources
  frontend/device.cpp
  frontend/presenter.cpp
  src/window.cpp
  ui/devices.cpp
  ui/navigation.cpp
  ui/options.cpp
  ui/overlay.cpp
  ui/style.cpp
  ui/widgets.cpp
  ui/config.cpp
  ui/menus/input.cpp
  ui/menus/video.cpp
  ui/menus/audio.cpp
  ui/menus/arcade.cpp
  ui/menus/patches.cpp
)
set(_shader_dir ${CMAKE_CURRENT_BINARY_DIR}/shaders)
file(MAKE_DIRECTORY ${_shader_dir})

if(DREAM_DX11 OR DREAM_VULKAN_DX11 OR DREAM_WINDOWS_DX_GL)
  find_program(DREAM_FXC NAMES fxc
    HINTS "$ENV{WindowsSdkVerBinPath}/x64" "$ENV{WindowsSdkDir}/bin/$ENV{WindowsSDKVersion}/x64"
    REQUIRED)
  function(dream_compile_pvr_shaders backend model result)
    set(_hlsl ${CMAKE_CURRENT_SOURCE_DIR}/shaders/pvr_${backend}.hlsl)
    set(_headers)
    set(_entries geometry_vertex geometry_pixel present_vertex present_pixel)
    if(backend STREQUAL "dx11")
      list(APPEND _entries atlas_vertex atlas_pixel)
    endif()
    foreach(_entry IN LISTS _entries)
      if(_entry MATCHES "vertex$")
        set(_profile vs_${model})
      else()
        set(_profile ps_${model})
      endif()
      set(_name ${backend}_${_entry})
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
    set(${result} ${_headers} PARENT_SCOPE)
  endfunction()
  dream_compile_pvr_shaders(dx11 5_0 _dx11_headers)

  foreach(_filter linear_softening xbrz)
    set(_out ${_shader_dir}/dx11_sprite_${_filter}.h)
    set(_kernel ${CMAKE_CURRENT_SOURCE_DIR}/shaders/sprite_${_filter}.inc)
    set(_sprite_hlsl ${CMAKE_CURRENT_SOURCE_DIR}/shaders/sprite_dx11.hlsl)
    add_custom_command(
      OUTPUT ${_out}
      COMMAND ${DREAM_FXC} /nologo /O3 /T cs_5_0 /E main /D SPRITE_${_filter}=1
              /Fh ${_out} /Vn dx11_sprite_${_filter} ${_sprite_hlsl}
      DEPENDS ${_sprite_hlsl} ${_kernel}
      COMMENT "fxc sprite_${_filter}"
      VERBATIM)
    list(APPEND _dx11_headers ${_out})
  endforeach()

  set(_composite_hlsl ${CMAKE_CURRENT_SOURCE_DIR}/shaders/composite_dx11.hlsl)
  foreach(_entry composite_vertex restore_pixel copy_depth)
    if(_entry MATCHES "vertex$")
      set(_profile vs_5_0)
    else()
      set(_profile ps_5_0)
    endif()
    set(_out ${_shader_dir}/dx11_${_entry}.h)
    add_custom_command(
      OUTPUT ${_out}
      COMMAND ${DREAM_FXC} /nologo /O3 /T ${_profile} /E ${_entry}
              /Fh ${_out} /Vn dx11_${_entry} ${_composite_hlsl}
      DEPENDS ${_composite_hlsl}
      COMMENT "fxc dx11_${_entry}"
      VERBATIM)
    list(APPEND _dx11_headers ${_out})
  endforeach()

  # Keep the overlay usable on Windows 7 without the optional D3DCompiler update.
  set(_imgui_hlsl ${_imgui_dir}/backends/imgui_impl_dx11.hlsl)
  foreach(_stage vs ps)
    set(_out ${_shader_dir}/imgui_dx11_${_stage}.h)
    add_custom_command(
      OUTPUT ${_out}
      COMMAND ${DREAM_FXC} /nologo /O3 /T ${_stage}_4_0 /E ${_stage}_main
              /Fh ${_out} /Vn imgui_dx11_${_stage} ${_imgui_hlsl}
      DEPENDS ${_imgui_hlsl}
      VERBATIM)
    target_sources(dream_imgui PRIVATE ${_out})
  endforeach()
  target_include_directories(dream_imgui PRIVATE ${_shader_dir})
  target_sources(dream_imgui PRIVATE ${_imgui_dir}/backends/imgui_impl_dx11.cpp)
  target_link_libraries(dream_imgui PRIVATE d3d11 dxgi)
  if(DREAM_DX11)
    add_library(dream_render_dx11 STATIC ${_window_sources} src/dx11/renderer.cpp ${_dx11_headers})
    target_include_directories(dream_render_dx11 PUBLIC include PRIVATE ${_shader_dir})
    target_link_libraries(dream_render_dx11 PUBLIC dream::render SDL3::SDL3 dream::input
                          PRIVATE dream_imgui d3d11 dxgi)
    target_compile_definitions(dream_render_dx11 PUBLIC DREAM_WITH_DX11)
    dream_target_defaults(dream_render_dx11)
    add_library(dream::render_window ALIAS dream_render_dx11)
    message(STATUS "dream::render: Direct3D 11 enabled (fxc ${DREAM_FXC})")
    return()
  endif()
endif()

function(dream_add_windows_drivers target)
  dream_compile_pvr_shaders(dx9 3_0 _dx9_headers)
  target_sources(dream_imgui PRIVATE ${_imgui_dir}/backends/imgui_impl_dx9.cpp
                                     ${_imgui_dir}/backends/imgui_impl_opengl3.cpp)
  target_sources(${target} PRIVATE src/dx11/renderer.cpp ${_dx11_headers}
                                   src/dx9/renderer.cpp ${_dx9_headers} src/gl/renderer.cpp)
  target_compile_definitions(${target} PUBLIC DREAM_WITH_DX11 DREAM_WITH_DX9 DREAM_WITH_OPENGL)
  target_link_libraries(${target} PRIVATE d3d11 dxgi d3d9)
  add_library(dream::render_window ALIAS ${target})
endfunction()

if(DREAM_WINDOWS_DX_GL)
  add_library(dream_render_windows STATIC ${_window_sources})
  target_include_directories(dream_render_windows PUBLIC include PRIVATE ${_shader_dir})
  target_link_libraries(dream_render_windows PUBLIC dream::render SDL3::SDL3 dream::input PRIVATE dream_imgui)
  target_compile_definitions(dream_render_windows PUBLIC DREAM_WITH_DX9_CLASSIC)
  dream_add_windows_drivers(dream_render_windows)
  dream_target_defaults(dream_render_windows)
  message(STATUS "dream::render: Direct3D 11, 9Ex, 9 and OpenGL 3.3 (no Vulkan)")
  return()
endif()

# Shaders are compiled to SPIR-V at build time and embedded, so a release build carries no shader
# source and needs no compiler at run time. glslc ships with the Vulkan SDK.
set(_spv_dir ${_shader_dir})
set(_spv_headers)
# Some portable glslc wrappers ignore -D. Generate the packed variant from the same source
# so the position and interpolation code cannot drift between the two vertex layouts.
set(_geometry ${CMAKE_CURRENT_SOURCE_DIR}/shaders/geometry.vert)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_geometry}")
file(READ "${_geometry}" _glsl)
string(REPLACE "#version 450" "#version 450\n#define AW_VK_PACKED 1" _glsl "${_glsl}")
file(GENERATE OUTPUT "${_spv_dir}/geometry_packed.vert" CONTENT "${_glsl}")
foreach(_shader triangle.vert triangle.frag geometry.vert geometry.frag present.vert present.frag
                geometry_packed.vert composite.vert blit.frag restore.frag copy_depth.frag
                sprite_linear_softening.comp sprite_xbrz.comp)
  string(REPLACE "." "_" _sym ${_shader})
  set(_source ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${_shader})
  if(_shader STREQUAL "geometry_packed.vert")
    set(_source ${_spv_dir}/${_shader})
  endif()
  set(_out ${_spv_dir}/${_sym}.h)
  set(_kernel_deps)
  if(_shader MATCHES "^sprite_")
    string(REPLACE ".comp" ".inc" _kernel ${_shader})
    list(APPEND _kernel_deps ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${_kernel}
                            ${CMAKE_CURRENT_SOURCE_DIR}/shaders/sprite_vulkan.inc)
  endif()
  # glslc -mfmt=c emits a bare initialiser list; wrap it in a declaration so the header can just
  # be included.
  add_custom_command(
    OUTPUT ${_out}
    COMMAND ${DREAM_GLSLC} --target-env=vulkan1.1 -O
            -mfmt=c -o ${_out}.inc ${_source}
    COMMAND ${CMAKE_COMMAND} -DIN=${_out}.inc -DOUT=${_out} -DSYM=${_sym}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/wrap_spirv.cmake
    DEPENDS ${_source} ${_kernel_deps}
            ${CMAKE_CURRENT_SOURCE_DIR}/cmake/wrap_spirv.cmake
    COMMENT "glslc ${_shader}"
    VERBATIM)
  list(APPEND _spv_headers ${_out})
endforeach()
add_custom_target(dream_render_shaders DEPENDS ${_spv_headers})

add_library(dream_render_vk STATIC
  src/vk/context.cpp
  frontend/device_vulkan.cpp
  src/vk/swapchain.cpp
  ${_window_sources}
  src/vk/resources.cpp
  src/vk/renderer.cpp
  src/vk/sprite_filter.cpp
  src/vk/texture_cache.cpp
  src/vk/offscreen.cpp
  src/vk/composite.cpp
  src/vk/present.cpp
)
add_dependencies(dream_render_vk dream_render_shaders)
target_include_directories(dream_render_vk PUBLIC include PRIVATE ${_spv_dir})
target_link_libraries(dream_render_vk PUBLIC dream::render Vulkan::Vulkan SDL3::SDL3 dream::input PRIVATE dream_imgui)
if(NOT WIN32)
  find_package(Threads REQUIRED)
  target_link_libraries(dream_render_vk PUBLIC Threads::Threads)
endif()
target_compile_definitions(dream_render_vk PUBLIC DREAM_WITH_VULKAN)
if(DREAM_VULKAN_DX11)
  dream_add_windows_drivers(dream_render_vk)
  # A missing Vulkan loader must not prevent startup with another driver.
  target_link_libraries(dream_render_vk INTERFACE delayimp)
  if(MSVC)
    target_link_options(dream_render_vk INTERFACE /DELAYLOAD:vulkan-1.dll)
  elseif(MINGW AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    target_link_options(dream_render_vk INTERFACE "LINKER:--delayload=vulkan-1.dll")
  else()
    message(FATAL_ERROR "The combined Vulkan build requires MSVC or LLVM-MinGW with delay imports")
  endif()
endif()
dream_target_defaults(dream_render_vk)
target_sources(dream_imgui PRIVATE ${_imgui_dir}/backends/imgui_impl_vulkan.cpp)
target_link_libraries(dream_imgui PRIVATE Vulkan::Vulkan)
add_library(dream::render_vk ALIAS dream_render_vk)
if(NOT DREAM_VULKAN_DX11)
  add_library(dream::render_window ALIAS dream_render_vk)
endif()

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

if(DREAM_VULKAN_DX11)
  message(STATUS "dream::render: Vulkan, D3D11, D3D9Ex and OpenGL 3.3 enabled (glslc ${DREAM_GLSLC}, fxc ${DREAM_FXC})")
else()
  message(STATUS "dream::render: Vulkan backend enabled (glslc ${DREAM_GLSLC})")
endif()
