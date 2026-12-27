# Pack the translated COFF units on the developer's machine. Only the
# program module (framework.dll or data/core.aot) owns its linker tables.
function(aw_add_framework_core driver count)
  set(_out "${CMAKE_CURRENT_BINARY_DIR}/aot")
  set(_cache "${_out}/core.aot")
  set(_pack "${DREAM_ROOT}/tools/aot/pack.py")

  # libzstd must match the build Python's architecture, even for cross builds.
  set(AW_AOT_ZSTD_LIBRARY "" CACHE FILEPATH "Zstd encoder DLL for the build Python")
  if(AW_AOT_ZSTD_LIBRARY)
    set(_zstd "${AW_AOT_ZSTD_LIBRARY}")
  else()
    get_filename_component(_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
    set(_zstd "${_bin}/libzstd.dll")
  endif()
  if(NOT TARGET zstd OR WITH_SYSTEM_ZSTD)
    message(FATAL_ERROR "Zstd AOT needs the bundled static libchdr zstd decoder")
  endif()
  set(_codec --codec zstd --zstd-library "${_zstd}")
  target_compile_definitions(${driver} PRIVATE AW_CORE_ZSTD=1)
  target_include_directories(${driver} SYSTEM PRIVATE "$<TARGET_PROPERTY:zstd,SOURCE_DIR>")
  target_link_libraries(${driver} PRIVATE zstd)
  execute_process(COMMAND "${Python3_EXECUTABLE}" -B "${_pack}" ${_codec} --check-codec
    RESULT_VARIABLE _result ERROR_VARIABLE _error)
  if(NOT _result EQUAL 0)
    message(FATAL_ERROR "Set AW_AOT_ZSTD_LIBRARY to match ${Python3_EXECUTABLE}.\n${_error}")
  endif()
  math(EXPR _bits "${CMAKE_SIZEOF_VOID_P} * 8")
  math(EXPR _last "${count} - 1")
  set(_objects "")
  foreach(i RANGE 0 ${_last})
    list(APPEND _objects "${_out}/unit${i}.obj")
  endforeach()
  add_custom_command(OUTPUT ${_objects} "${_out}/aw_cache.inc" "${_cache}" "${_out}/aw_cache.sha256"
    COMMAND "${Python3_EXECUTABLE}" -B "${_pack}" ${_codec} --bits ${_bits} --out "${_out}"
            "$<TARGET_OBJECTS:aw_translated>"
    DEPENDS aw_translated "$<TARGET_OBJECTS:aw_translated>" "${_pack}" "${_zstd}"
    COMMENT "Packing generated SH-4 partitions with Zstd level 9"
    VERBATIM COMMAND_EXPAND_LISTS)
  # Keep the compressed code in a read-only DLL resource. Build the RC object
  # separately so it inherits none of the game adapter's preprocessor flags.
  set(_rc "${_out}/embedded_core.rc")
  set(_resource_id 101)
  set(_resources "${_resource_id} RCDATA \"${_cache}\"\n")
  if(AW_EXTERNAL_AOT)
    file(GENERATE OUTPUT "${_out}/game.id" CONTENT "${AW_GAME_ID}")
    string(APPEND _resources "102 RCDATA \"${_out}/game.id\"\n")
    set_property(SOURCE "${_rc}" APPEND PROPERTY OBJECT_DEPENDS "${_out}/game.id")
  endif()
  file(GENERATE OUTPUT "${_rc}" CONTENT "${_resources}")
  aw_configure_resource("${_rc}")
  set_property(SOURCE "${_rc}" APPEND PROPERTY OBJECT_DEPENDS "${_cache}")
  add_library(aw_embedded_data OBJECT "${_rc}")
  target_sources(${driver} PRIVATE $<TARGET_OBJECTS:aw_embedded_data>)
  target_compile_definitions(${driver} PRIVATE AW_CORE_RESOURCE_ID=${_resource_id})

  set_source_files_properties(${_objects} PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)
  if(NOT AW_EXTERNAL_AOT)
    set_target_properties(${driver} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
  endif()
  target_sources(${driver} PRIVATE "${DREAM_ROOT}/framework/boot/core_loader.cpp"
                 "${_out}/aw_cache.inc" ${_objects})
  # GCC's depfile can name the physical path behind a junction. Tie the
  # loader directly to Ninja's generated header so a new payload and its
  # expected size, offsets and digest always land in the same link.
  set_property(SOURCE "${DREAM_ROOT}/framework/boot/core_loader.cpp" APPEND
               PROPERTY OBJECT_DEPENDS "${_out}/aw_cache.inc")
  target_include_directories(${driver} PRIVATE "${_out}")
  target_link_libraries(${driver} PRIVATE bcrypt)
  target_link_options(${driver} PRIVATE -s)
  if(DREAM_BUILD_TESTS)
    add_test(NAME aot_codec COMMAND "${Python3_EXECUTABLE}" -B
             "${DREAM_ROOT}/tools/tests/test_aot.py")
    set_tests_properties(aot_codec PROPERTIES ENVIRONMENT "AW_AOT_ZSTD_LIBRARY=${_zstd}")
    set(_launcher "${AW_GAME_ID}_boot")
    if(NOT TARGET ${_launcher})
      set(_launcher "${AW_GAME_ID}_lan")
    endif()
    add_test(NAME aot_probe COMMAND ${_launcher} --aot-probe)
    set_tests_properties(aot_probe PROPERTIES PASS_REGULAR_EXPRESSION "AOT read=.*total=")
    add_test(NAME framework_start COMMAND "${Python3_EXECUTABLE}" -B
             "${DREAM_ROOT}/tools/tests/check_framework_start.py" "$<TARGET_FILE:${_launcher}>")
  endif()
endfunction()
