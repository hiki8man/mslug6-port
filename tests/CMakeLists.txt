# Integration-level tests. Unit tests live next to their library (framework/runtime/tests, etc.).
add_test(NAME translator.version COMMAND dream-translate --version)
set_tests_properties(translator.version PROPERTIES PASS_REGULAR_EXPRESSION "^dream-translate [0-9]+\\.[0-9]+\\.[0-9]+")

add_subdirectory(sh4)

find_package(Python3 3.11 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  add_test(NAME tools.unit COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover -s tools/tests)
  set_tests_properties(tools.unit PROPERTIES WORKING_DIRECTORY "${DREAM_ROOT}")
endif()
