# Configure the only game in this checkout. No game code or dump is needed by the framework.
option(DREAM_WIN32_GUI "Build the game without a Windows console" OFF)

function(aw_add_game)
  cmake_parse_arguments(G "" "HLE_DEFS;HLE_NAMESPACE;HOOK;PARTS;NETPLAY_ENTRY" "SOURCES;LIBRARIES;HOOK_DEPS" ${ARGN})
  if(G_UNPARSED_ARGUMENTS OR G_KEYWORDS_MISSING_VALUES)
    message(FATAL_ERROR "Invalid aw_add_game arguments: ${G_UNPARSED_ARGUMENTS} ${G_KEYWORDS_MISSING_VALUES}")
  endif()
  if(NOT G_PARTS)
    set(G_PARTS 1)
  endif()
  if(NOT G_PARTS MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "PARTS must be positive")
  endif()
  find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
  set(_tools "${DREAM_ROOT}/tools")
  set(_config "${CMAKE_CURRENT_SOURCE_DIR}/game.toml")
  set(_manifest "${CMAKE_CURRENT_SOURCE_DIR}/cartridge.toml")
  set(_profile "${CMAKE_CURRENT_BINARY_DIR}/profile")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${_config}" "${_manifest}" "${_tools}/awtool/main.py"
    "${_tools}/awtool/project.py" "${_tools}/awtool/cartridge.py")
  execute_process(COMMAND "${Python3_EXECUTABLE}" -B "${_tools}/awtool/main.py"
    configure --root "${DREAM_ROOT}" --out "${_profile}" COMMAND_ERROR_IS_FATAL ANY)
  include("${_profile}/project.cmake")

  # Compile every handwritten adapter even on CI, where no dump is available.
  set(_entry main.cpp)
  if(DREAM_NETPLAY)
    set(_entry "")
    if(NOT G_NETPLAY_ENTRY)
      if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/netplay/main.cpp")
        set(G_NETPLAY_ENTRY netplay/main.cpp)
      else()
        set(G_NETPLAY_ENTRY "${_tools}/templates/game/netplay/main.cpp")
      endif()
    endif()
    list(APPEND G_LIBRARIES dream_netplay_headless)
  endif()
  add_library(aw_game_support OBJECT ${_entry} game.cpp ${G_SOURCES})
  target_include_directories(aw_game_support PUBLIC "${DREAM_ROOT}" PRIVATE "${_profile}")
  target_link_libraries(aw_game_support PUBLIC dream::boot dream::translator ${G_LIBRARIES})
  dream_target_defaults(aw_game_support)
  if(DREAM_NETPLAY)
    # Compile entry points independently, even in source-only builds. A new
    # adapter uses one main.cpp with the same registrations for both programs.
    add_library(aw_lan_entry OBJECT ${G_NETPLAY_ENTRY})
    target_compile_definitions(aw_lan_entry PRIVATE AW_NETPLAY_DRIVER=1)
    target_link_libraries(aw_lan_entry PRIVATE aw_game_support)
    dream_target_defaults(aw_lan_entry)
    if(DREAM_RENDERER)
      add_library(aw_boot_entry OBJECT main.cpp)
      target_link_libraries(aw_boot_entry PRIVATE aw_game_support)
      dream_target_defaults(aw_boot_entry)
    endif()
  endif()

  set(_payload "${DREAM_ROOT}/local/extracted/${AW_GAME_ID}_payload.bin")
  if(NOT EXISTS "${_payload}")
    message(STATUS "No prepared payload. Building the framework and adapter only.")
    return()
  endif()
  file(SIZE "${_payload}" _actual_size)
  if(NOT _actual_size EQUAL AW_PAYLOAD_SIZE)
    message(FATAL_ERROR "Wrong payload size. Run tools/prepare.py with this game's dump.")
  endif()

  set(_gen "${CMAKE_CURRENT_BINARY_DIR}/gen")
  set(_units "")
  math(EXPR _last "${G_PARTS} - 1")
  foreach(i RANGE 0 ${_last})
    if(i LESS 10)
      set(i "0${i}")
    endif()
    list(APPEND _units "${_gen}/${AW_GAME_ID}_part_${i}.cpp")
  endforeach()
  set(_headers "${_gen}/${AW_GAME_ID}.h")
  foreach(unit IN LISTS AW_RELOC_UNITS)
    list(APPEND _units "${_gen}/${unit}.cpp")
    list(APPEND _headers "${_gen}/${unit}.h")
  endforeach()
  set(_args "")
  set(_deps "${_config}" "${_manifest}" "${_payload}" "${_tools}/translate.py"
      "${_tools}/split_generated_unit.py" "${_tools}/awtool/cartridge.py")
  set(AW_TRANSLATION_CANDIDATES "" CACHE FILEPATH "Developer-reviewed SH-4 candidates.toml")
  if(AW_TRANSLATION_CANDIDATES)
    list(APPEND _args --candidates "${AW_TRANSLATION_CANDIDATES}")
    list(APPEND _deps "${AW_TRANSLATION_CANDIDATES}")
  endif()
  if(AW_SYMBOLS)
    list(APPEND _deps "${CMAKE_CURRENT_SOURCE_DIR}/${AW_SYMBOLS}")
  endif()
  if(G_HLE_DEFS)
    if(NOT G_HLE_NAMESPACE)
      message(FATAL_ERROR "HLE_DEFS requires HLE_NAMESPACE")
    endif()
    list(APPEND _args --hle-defs "${CMAKE_CURRENT_SOURCE_DIR}/${G_HLE_DEFS}" --hle-namespace "${G_HLE_NAMESPACE}")
    list(APPEND _deps "${CMAKE_CURRENT_SOURCE_DIR}/${G_HLE_DEFS}")
  endif()
  if(G_HOOK)
    list(APPEND _args --hook "${CMAKE_CURRENT_SOURCE_DIR}/${G_HOOK}")
    foreach(file IN ITEMS "${G_HOOK}" ${G_HOOK_DEPS})
      list(APPEND _deps "${CMAKE_CURRENT_SOURCE_DIR}/${file}")
    endforeach()
  endif()
  add_custom_command(OUTPUT ${_units} ${_headers}
    BYPRODUCTS "${_gen}/${AW_GAME_ID}.cpp"
    COMMAND "${Python3_EXECUTABLE}" -B "${_tools}/translate.py"
      --translator "$<TARGET_FILE:dream-translate>" --config "${_config}"
      --id "${AW_GAME_ID}" --out "${_gen}" --parts ${G_PARTS} ${_args}
    DEPENDS dream-translate ${_deps}
    COMMENT "Translating ${AW_GAME_ID} and splitting generated code" VERBATIM)

  set(_target "${AW_GAME_ID}_boot")
  set(_executables "")
  if(DREAM_NETPLAY)
    # Bind both entry points to the prepared SH-4 program. File paths and
    # host linker timestamps are deliberately absent from the handshake.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_payload}")
    execute_process(
      COMMAND "${Python3_EXECUTABLE}" -B -c
        "import pathlib,sys,zlib; print(zlib.crc32(pathlib.Path(sys.argv[1]).read_bytes()))"
        "${_payload}"
      OUTPUT_VARIABLE _payload_crc OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    target_compile_definitions(aw_game_support PUBLIC AW_NETPLAY_PAYLOAD_CRC32=${_payload_crc}u)
    target_compile_definitions(dream_netplay_headless PRIVATE AW_NETPLAY_PAYLOAD_CRC32=${_payload_crc}u)
    add_library(aw_translated OBJECT ${_units})
    target_link_libraries(aw_translated PRIVATE aw_game_support)
    dream_target_defaults(aw_translated)
    # Keep both MSVC link lines short. Long Ninja response files can
    # misdecode non-ASCII paths to the Win7 thunk and graphics import libs.
    # Keep all dispatch tables, including units referenced by registration only.
    add_library(aw_program STATIC $<TARGET_OBJECTS:aw_translated>)
    set(_driver "${AW_GAME_ID}_lan")
    add_executable(${_driver} $<TARGET_OBJECTS:aw_lan_entry>)
    list(APPEND _executables ${_driver})
    if(DREAM_RENDERER)
      add_executable(${_target} $<TARGET_OBJECTS:aw_boot_entry>)
      list(APPEND _executables ${_target})
    endif()
  else()
    add_executable(${_target} ${_units})
    list(APPEND _executables ${_target})
  endif()
  foreach(_exe IN LISTS _executables)
    target_link_libraries(${_exe} PRIVATE aw_game_support)
    if(DREAM_NETPLAY)
      target_link_libraries(${_exe} PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,aw_program>")
    endif()
    dream_target_defaults(${_exe})
    if(WIN32 AND TARGET dream::render_window AND TARGET SDL3::SDL3-shared)
      add_custom_command(TARGET ${_exe} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:SDL3::SDL3-shared>"
                "$<TARGET_FILE_DIR:${_exe}>/SDL3.dll" VERBATIM)
    endif()
  endforeach()
  if(TARGET dream::render_window AND DREAM_WINDOWS_THUNK AND (DREAM_VULKAN_DX11 OR DREAM_XP_WINDOW))
    if(NOT TARGET SDL3::SDL3-shared)
      message(FATAL_ERROR "The Windows compatibility package requires shared SDL3")
    endif()
    add_custom_command(TARGET ${_target} POST_BUILD
      COMMAND ${Python3_EXECUTABLE} "${DREAM_ROOT}/tools/check_windows_imports.py" ${DREAM_WINDOWS_COMPAT}
              "$<TARGET_FILE:${_target}>" "$<TARGET_FILE_DIR:${_target}>/SDL3.dll"
      VERBATIM)
  endif()
  if(WIN32 AND DREAM_WIN32_GUI)
    set_target_properties(${_target} PROPERTIES WIN32_EXECUTABLE TRUE)
    if(MSVC)
      target_link_options(${_target} PRIVATE /ENTRY:mainCRTStartup)
    endif()
  endif()
  # Generated resume stubs may not read resume_pc and branch tails may be unreachable.
  # Keep normal warning settings for every handwritten target.
  if(MSVC AND DREAM_WERROR)
    set_source_files_properties(${_units} PROPERTIES COMPILE_OPTIONS "/wd4189;/wd4702")
  elseif(NOT MSVC)
    set_source_files_properties(${_units} PROPERTIES COMPILE_OPTIONS "-O1")
  endif()
endfunction()
