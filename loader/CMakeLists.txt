add_library(inferno_loader STATIC src/macho.cpp src/fixups.cpp src/loader.cpp)
target_include_directories(inferno_loader PUBLIC include)
target_compile_options(inferno_loader PRIVATE -Wall -Wextra)
