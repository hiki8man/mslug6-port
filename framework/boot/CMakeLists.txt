add_library(dream_boot STATIC
  boot_main.cpp
  boot_cli.cpp
  boot_debug.cpp
  boot_diagnostics.cpp
  boot_machine.cpp
  boot_socd.cpp
  boot_profile.cpp
)
target_link_libraries(dream_boot PUBLIC dream::aw dream::patches PRIVATE dream::translator dream::rom)
if(TARGET dream::render_window)
  target_sources(dream_boot PRIVATE boot_video.cpp boot_window.cpp)
  target_link_libraries(dream_boot PUBLIC dream::render_window)
  target_compile_definitions(dream_boot PUBLIC DREAM_WITH_RENDERER)
endif()
if(TARGET dream_audio)
  target_link_libraries(dream_boot PRIVATE dream::audio)
  target_compile_definitions(dream_boot PRIVATE DREAM_WITH_AUDIO)
endif()
dream_target_defaults(dream_boot)
add_library(dream::boot ALIAS dream_boot)
