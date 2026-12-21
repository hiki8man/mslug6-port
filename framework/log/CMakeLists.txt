find_package(Threads REQUIRED)
add_library(dream_log STATIC log.cpp file_sink.cpp crash.cpp log_settings.cpp)
target_include_directories(dream_log PUBLIC include)
target_link_libraries(dream_log PRIVATE Threads::Threads dream::toml)
dream_target_defaults(dream_log)
add_library(dream::log ALIAS dream_log)

# Diagnostics only. Never put host build metadata into guest or network state.
set(_revision unknown)
if(EXISTS "${DREAM_ROOT}/.git")
  find_package(Git QUIET)
  if(GIT_FOUND)
    execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --short HEAD
      WORKING_DIRECTORY "${DREAM_ROOT}" OUTPUT_VARIABLE _sha
      OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(_sha MATCHES "^[a-f0-9]+$")
      set(_revision "${_sha}")
    endif()
  endif()
endif()
target_compile_definitions(dream_log PRIVATE DREAM_REVISION="${_revision}" DREAM_BUILD="$<CONFIG>")

if(DREAM_BUILD_TESTS)
  add_executable(dream_log_tests tests/test_log.cpp tests/test_settings.cpp
    "${DREAM_ROOT}/framework/runtime/tests/test_main.cpp")
  target_include_directories(dream_log_tests SYSTEM PRIVATE "${DREAM_ROOT}/third_party/doctest")
  target_link_libraries(dream_log_tests PRIVATE dream::log Threads::Threads)
  dream_target_defaults(dream_log_tests)
  add_test(NAME log.unit COMMAND dream_log_tests)
endif()
