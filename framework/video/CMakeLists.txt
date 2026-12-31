# Keep the sequence writer and offline inspection usable without a window.
add_library(dream_sequence STATIC render_sequence.cpp ninja_commands.cpp)
target_include_directories(dream_sequence PUBLIC ${DREAM_ROOT}/framework)
target_link_libraries(dream_sequence PUBLIC dream::render)
dream_target_defaults(dream_sequence)
add_library(dream::sequence ALIAS dream_sequence)

add_executable(dream_render_sequence sequence_main.cpp)
# Preserve the command path used by existing developer scripts.
set_target_properties(dream_render_sequence PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/../boot")
target_link_libraries(dream_render_sequence PRIVATE dream::sequence)
dream_target_defaults(dream_render_sequence)
if(TARGET dream::render_window)
  target_link_libraries(dream_render_sequence PRIVATE dream::render_window)
  target_compile_definitions(dream_render_sequence PRIVATE DREAM_WITH_RENDERER)
  if(WIN32 AND TARGET SDL3::SDL3-shared)
    add_custom_command(TARGET dream_render_sequence POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:SDL3::SDL3-shared>"
              "$<TARGET_FILE_DIR:dream_render_sequence>")
  endif()
endif()

if(TARGET dream::render_window OR DREAM_BUILD_TESTS)
  find_package(Threads REQUIRED)
  add_library(dream_video_queue STATIC video_queue.cpp)
  target_include_directories(dream_video_queue PUBLIC
    ${DREAM_ROOT}/framework ${DREAM_ROOT}/framework/render/include)
  target_link_libraries(dream_video_queue PUBLIC dream::runtime dream::patches Threads::Threads)
  dream_target_defaults(dream_video_queue)
  add_library(dream::video ALIAS dream_video_queue)

  # A game can select live rendering after the framework has been configured.
  function(dream_add_ninja_sources)
    target_sources(dream_video_queue PRIVATE
      "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/ninja_matcher.cpp"
      "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/ninja_live.cpp"
      "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/kamui_handoff.cpp")
  endfunction()
  if(DREAM_NINJA_LIVE OR DREAM_BUILD_TESTS)
    dream_add_ninja_sources()
  endif()
endif()
