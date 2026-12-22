cmake_minimum_required(VERSION 3.20)
project(detroit_macos_opt LANGUAGES CXX OBJCXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_OBJCXX_STANDARD 20)
set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
set(CMAKE_OSX_ARCHITECTURES "x86_64;arm64" CACHE STRING "Universal macOS architectures" FORCE)

# Build the Vulkan Telemetry, Track A Optimization & MetalFX Spatial Proxy named libMoltenVK.dylib
# so Wine's win32u/winemac loads it via DYLD_FALLBACK_LIBRARY_PATH cleanly.
add_library(MoltenVK SHARED
    src/vk_proxy/detroit_vk_proxy.cpp
    src/vk_proxy/detroit_metalfx.mm
)

target_include_directories(MoltenVK PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/Vulkan-Headers/include"
    /usr/local/include
)

target_compile_options(MoltenVK PRIVATE
    -O3
    -Wall
    -Wextra
    -Wno-unused-parameter
    -fvisibility=hidden
)

set_source_files_properties(src/vk_proxy/detroit_metalfx.mm PROPERTIES
    COMPILE_OPTIONS "-fobjc-arc"
)

target_link_libraries(MoltenVK PRIVATE
    "-framework AppKit"
    "-framework Foundation"
    "-framework Metal"
    "-framework MetalFX"
    "-framework QuartzCore"
)

set_target_properties(MoltenVK PROPERTIES
    OUTPUT_NAME "MoltenVK"
    PREFIX "lib"
    SUFFIX ".dylib"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/proxy"
    INSTALL_NAME_DIR "@rpath"
)
