add_executable(unit_tests unit/unit_tests.cpp)
target_link_libraries(unit_tests flaxcore)
add_test(NAME unit COMMAND unit_tests)

# End-to-end: compile, interpret, simulate and compare every example.
add_test(NAME examples COMMAND ${CMAKE_SOURCE_DIR}/scripts/run_examples.sh)
set_tests_properties(examples PROPERTIES ENVIRONMENT "SEEDS=1 2;DELAYS=10,10 1,200")

# T-MAP: cell mapping + decomposition path (spec 18.4).
add_test(NAME cellmap COMMAND ${CMAKE_SOURCE_DIR}/scripts/run_cellmap_test.sh)
