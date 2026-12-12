# Integration-level tests. Unit tests live next to their library (framework/runtime/tests, etc.).
add_test(NAME translator.version COMMAND dream-translate --version)
set_tests_properties(translator.version PROPERTIES PASS_REGULAR_EXPRESSION "^dream-translate [0-9]+\\.[0-9]+\\.[0-9]+")

add_subdirectory(sh4)
