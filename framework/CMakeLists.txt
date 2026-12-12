# Audio, the window, the cartridge prompt and Windows packaging share one SDL target.
if(DREAM_RENDERER AND DREAM_WINDOWS_THUNK AND (DREAM_VULKAN_DX11 OR DREAM_XP_WINDOW))
  find_package(SDL3 CONFIG REQUIRED GLOBAL)
else()
  find_package(SDL3 QUIET CONFIG)
endif()

add_subdirectory(runtime)
add_subdirectory(render)
add_subdirectory(audio)
add_subdirectory(aw)
add_subdirectory(rom)
add_subdirectory(patches)
add_subdirectory(boot)
