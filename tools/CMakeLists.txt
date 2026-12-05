add_executable(macho-dump macho-dump/main.cpp)
target_link_libraries(macho-dump PRIVATE inferno_loader)
