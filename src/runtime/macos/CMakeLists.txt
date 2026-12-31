# bob's runtime for macOS on Apple silicon (docs/bob-proposal-macos-port.md, docs/porting.md): a project of its own,
# like the one for Linux beside it.
#
# It makes two files in <build>/lib, which is what `bobc --runtime-dir=` wants: libbobrt.a, and libSystem.tbd,
# which stands in for the system's library in a link. ctest runs programs linked with them.
cmake_minimum_required(VERSION 3.30)
set(CMAKE_OSX_DEPLOYMENT_TARGET "14.4" CACHE STRING "The oldest macOS (MD2)")
set(CMAKE_OSX_ARCHITECTURES "arm64" CACHE STRING "Apple silicon only (MD1)")
project(bobRuntimeMacos LANGUAGES CXX ASM)

if(NOT APPLE OR NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "bob's macOS runtime builds with clang on macOS (src/runtime/macos/CMakePresets.json)")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

include(bobrt.cmake)
bobAddMacosRuntime("${CMAKE_BINARY_DIR}/lib")
set(bobSystemStub "${CMAKE_BINARY_DIR}/lib/libSystem.tbd")

enable_testing()
add_subdirectory(tests)
