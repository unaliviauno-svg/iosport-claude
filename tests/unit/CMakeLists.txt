add_executable(loader_tests loader_tests.cpp)
target_link_libraries(loader_tests PRIVATE inferno_loader)
add_test(NAME loader_tests COMMAND loader_tests ${CMAKE_SOURCE_DIR}/build/fixtures)
