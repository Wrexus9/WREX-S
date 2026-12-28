cmake_minimum_required(VERSION 3.16)
project(WrexProtocolSmoke LANGUAGES CXX)

# This is deliberately independent of OrcaSlicer's full dependency/build tree.
# Use the same test source and bundled Catch2 as the full slic3rutils suite.
get_filename_component(WREX_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
if(NOT EXISTS "${NLOHMANN_INCLUDE}/nlohmann/json.hpp")
    message(FATAL_ERROR "NLOHMANN_INCLUDE must point to the pinned JSON include directory")
endif()
set(CATCH_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(CATCH_INSTALL_DOCS OFF CACHE BOOL "" FORCE)
set(CATCH_INSTALL_EXTRAS OFF CACHE BOOL "" FORCE)
add_subdirectory("${WREX_ROOT}/tests/catch2" catch2)
add_executable(wrex_protocol_smoke "${WREX_ROOT}/tests/slic3rutils/test_wrex_local_protocol.cpp")
target_compile_features(wrex_protocol_smoke PRIVATE cxx_std_17)
target_include_directories(wrex_protocol_smoke PRIVATE "${WREX_ROOT}/src" "${NLOHMANN_INCLUDE}")
target_link_libraries(wrex_protocol_smoke PRIVATE Catch2::Catch2WithMain)
enable_testing()
add_test(NAME wrex_protocol_smoke COMMAND wrex_protocol_smoke)

# Companion-generated fixture contains synthetic response metadata only, not
# printer files or credentials. Replay the shared wire protocol in isolation.
add_executable(wrex_active_wire_replay active_wire_replay.cpp)
target_compile_features(wrex_active_wire_replay PRIVATE cxx_std_17)
target_include_directories(wrex_active_wire_replay PRIVATE "${WREX_ROOT}/src" "${NLOHMANN_INCLUDE}")
add_test(NAME wrex_active_wire_replay COMMAND wrex_active_wire_replay
    "${CMAKE_CURRENT_LIST_DIR}/active_wire_fixture.json")

# The v5 offline outcome replay checks exact completion/usage evidence, while
# asserting that inventory was never applied by the bridge.
add_executable(wrex_outcome_wire_replay outcome_wire_replay.cpp)
target_compile_features(wrex_outcome_wire_replay PRIVATE cxx_std_17)
target_include_directories(wrex_outcome_wire_replay PRIVATE "${WREX_ROOT}/src" "${NLOHMANN_INCLUDE}")
add_test(NAME wrex_outcome_wire_replay COMMAND wrex_outcome_wire_replay
    "${CMAKE_CURRENT_LIST_DIR}/outcome_wire_fixture.json")

# Recovery-only replay validates typed evidence without a printer or journal.
add_executable(wrex_recovery_wire_replay recovery_wire_replay.cpp)
target_compile_features(wrex_recovery_wire_replay PRIVATE cxx_std_17)
target_include_directories(wrex_recovery_wire_replay PRIVATE "${WREX_ROOT}/src" "${NLOHMANN_INCLUDE}")
add_test(NAME wrex_recovery_wire_replay COMMAND wrex_recovery_wire_replay
    "${CMAKE_CURRENT_LIST_DIR}/recovery_wire_fixture.json")
