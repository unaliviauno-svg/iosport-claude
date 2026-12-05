add_executable(inferno-hello hello.cpp)
add_executable(inferno-run inferno_run.cpp libsystem_shim.cpp)
target_link_libraries(inferno-run PRIVATE inferno_loader)
target_compile_options(inferno-run PRIVATE -Wall -Wextra)
