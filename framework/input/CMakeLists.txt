# The window thread owns SDL device handles. Boot and ImGui only see snapshots.
add_library(dream_input STATIC device_manager.cpp controller_db.cpp input_mapper.cpp input_capture.cpp)
target_include_directories(dream_input PUBLIC ${DREAM_ROOT}/framework
  PRIVATE ${DREAM_ROOT}/framework/render/include ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(dream_input PUBLIC SDL3::SDL3)
dream_target_defaults(dream_input)
add_library(dream::input ALIAS dream_input)

if(WIN32)
  set(_db "${DREAM_ROOT}/third_party/SDL_GameControllerDB/gamecontrollerdb.txt")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_db}")
  file(STRINGS "${_db}" _rows REGEX "^[0-9a-fA-F]+,.*platform:Windows,")
  set(_data "")
  foreach(_row IN LISTS _rows)
    string(APPEND _data "R\"db(${_row})db\",\n")
  endforeach()
  file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/controller_db.inc" CONTENT "${_data}")
endif()

if(DREAM_BUILD_TESTS)
  function(dream_input_test name)
    add_executable(dream_${name}_tests tests/test_${name}.cpp)
    target_link_libraries(dream_${name}_tests PRIVATE dream::input)
    target_include_directories(dream_${name}_tests PRIVATE ${DREAM_ROOT}/framework/render/include)
    dream_target_defaults(dream_${name}_tests)
    if(WIN32 AND TARGET SDL3::SDL3-shared)
      add_custom_command(TARGET dream_${name}_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:SDL3::SDL3-shared>"
                "$<TARGET_FILE_DIR:dream_${name}_tests>")
    endif()
    add_test(NAME input.${name} COMMAND dream_${name}_tests)
  endfunction()
  dream_input_test(devices)
endif()
