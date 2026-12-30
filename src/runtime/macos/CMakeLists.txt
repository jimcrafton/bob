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

set(bobRuntime "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(bobShared "${bobRuntime}/../shared")

# The same files as BOB_RUNTIME_CORE_SOURCES in src/runtime/CMakeLists.txt, and trap.cpp.
set(bobCoreSources
    core/arrays.cpp
    core/cStrings.cpp
    core/executors.cpp
    core/io.cpp
    core/objects.cpp
    core/strings.cpp
    core/tables.cpp
    core/tasks.cpp
    core/threadLocals.cpp
    core/traces.cpp
    core/locks.cpp
    core/unicode.cpp
    core/trap.cpp
    core/waiting.cpp
)
set(bobSharedPlatformSources
    crt/crtSupport.cpp
    platform/common/pageHeap.cpp
)
set(bobMacosSources
    platform/macos/macosConsole.cpp
    platform/macos/macosEntry.cpp
    platform/macos/macosIo.cpp
    platform/macos/macosMemory.cpp
    platform/macos/macosThreads.cpp
    platform/macos/msgSend.S
)
list(TRANSFORM bobCoreSources PREPEND "${bobRuntime}/")
list(TRANSFORM bobSharedPlatformSources PREPEND "${bobRuntime}/")
list(TRANSFORM bobMacosSources PREPEND "${bobRuntime}/")

add_library(bobrt STATIC ${bobCoreSources} ${bobSharedPlatformSources} ${bobMacosSources})
target_include_directories(bobrt PRIVATE
    "${bobRuntime}/include" "${bobShared}" "${bobRuntime}/core" "${bobRuntime}/platform"
)
set_target_properties(bobrt PROPERTIES ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
# As the Windows and Linux runtimes are built: no stack cookies, RTTI, exceptions or guarded statics, which would
# all need the C++ runtime. Loops that count a string's bytes stay loops, as the stub has no strlen.
target_compile_options(bobrt PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti -fno-stack-protector -fno-threadsafe-statics
        -fno-builtin-strlen -fno-builtin-wcslen
        -Wall -Wextra -Wno-missing-field-initializers -Werror>
)

set(bobSystemStub "${CMAKE_BINARY_DIR}/lib/libSystem.tbd")
configure_file("${bobRuntime}/platform/macos/libSystem.tbd" "${bobSystemStub}" COPYONLY)

enable_testing()
add_subdirectory(tests)
