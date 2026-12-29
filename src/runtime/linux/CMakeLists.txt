# bob's runtime for hosted Linux x86-64 (docs/bob-proposal-linux-port.md, docs/porting.md): a project of its own,
# built with clang on Linux (WSL for everyday work), not part of bob's Windows build. bobc on Windows links
# programs for --target=linux against what this builds.
#
# Step 0 (LX-01, LX-02): the shared code only, the core, the CRT pieces and the page heap, so a CI job proves
# they compile for Linux. The Linux platform layer (platform/linux) and libbobrt.a come with step 1.
cmake_minimum_required(VERSION 3.30)
project(bobRuntimeLinux LANGUAGES CXX)

if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR MSVC OR NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "bob's Linux runtime builds with clang on Linux (src/runtime/linux/CMakePresets.json)")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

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
)
set(bobSharedPlatformSources
    crt/crtSupport.cpp
    platform/common/pageHeap.cpp
)
list(TRANSFORM bobCoreSources PREPEND "${bobRuntime}/")
list(TRANSFORM bobSharedPlatformSources PREPEND "${bobRuntime}/")

add_library(bobrtCommon OBJECT ${bobCoreSources} ${bobSharedPlatformSources})
target_include_directories(bobrtCommon PRIVATE
    "${bobRuntime}/include" "${bobShared}" "${bobRuntime}/core" "${bobRuntime}/platform"
)
# As the Windows runtime is built (/GS- /GR- /EHs-c- /Zc:threadSafeInit-): no stack cookies, RTTI,
# exceptions or guarded statics, which would all need the C++ runtime.
target_compile_options(bobrtCommon PRIVATE
    -fno-exceptions -fno-rtti -fno-stack-protector -fno-threadsafe-statics
    -Wall -Wextra -Wno-missing-field-initializers -Werror
)
