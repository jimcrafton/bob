# bob's runtime for hosted Linux x86-64 (docs/bob-proposal-linux-port.md, docs/porting.md): a project of its own,
# built with clang on Linux (WSL for everyday work), not part of bob's Windows build. bobc on Windows links
# programs for --target=linux against what this builds.
#
# It makes two files in <build>/lib, which is what `bobc --runtime-dir=` wants: libbobrt.a, and libc.so.6, a
# stub that stands in for the system's libc in a link. ctest runs programs linked with them as bobc links one.
cmake_minimum_required(VERSION 3.30)
project(bobRuntimeLinux LANGUAGES CXX ASM)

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
    core/waiting.cpp
)
set(bobSharedPlatformSources
    crt/crtSupport.cpp
    platform/common/pageHeap.cpp
    platform/common/stackOverflow.cpp
)
set(bobLinuxSources
    platform/linux/linuxConsole.cpp
    platform/linux/linuxEntry.cpp
    platform/linux/linuxIo.cpp
    platform/linux/linuxMemory.cpp
    platform/linux/linuxStart.S
    platform/linux/linuxThreads.cpp
    platform/linux/msgSend.S
)
list(TRANSFORM bobCoreSources PREPEND "${bobRuntime}/")
list(TRANSFORM bobSharedPlatformSources PREPEND "${bobRuntime}/")
list(TRANSFORM bobLinuxSources PREPEND "${bobRuntime}/")

add_library(bobrt STATIC ${bobCoreSources} ${bobSharedPlatformSources} ${bobLinuxSources})
target_include_directories(bobrt PRIVATE
    "${bobRuntime}/include" "${bobShared}" "${bobRuntime}/core" "${bobRuntime}/platform"
)
set_target_properties(bobrt PROPERTIES ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
# The debuggers' script: linuxStart.S has it for gdb, and lldb takes the file (docs/debugging.md).
set(bobDebugScript "${bobShared}/bobDebug.py")
set_source_files_properties("${bobRuntime}/platform/linux/linuxStart.S" PROPERTIES OBJECT_DEPENDS "${bobDebugScript}")
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/lib/bobDebug.py"
    COMMAND "${CMAKE_COMMAND}" -E copy "${bobDebugScript}" "${CMAKE_BINARY_DIR}/lib/bobDebug.py"
    DEPENDS "${bobDebugScript}"
)
add_custom_target(bobDebugScriptCopy ALL DEPENDS "${CMAKE_BINARY_DIR}/lib/bobDebug.py")
# As the Windows runtime is built (/GS- /GR- /EHs-c- /Zc:threadSafeInit-): no stack cookies, RTTI,
# exceptions or guarded statics, which would all need the C++ runtime. Loops that count a string's bytes
# stay loops, as the stub libc has no strlen. A section each, so a link drops what the program doesn't use.
# Large frames are touched a page at a time, as in bobc's own code (codegen/stackProbes.cpp).
target_compile_options(bobrt PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti -fno-stack-protector -fno-threadsafe-statics
        -fno-builtin-strlen -fno-builtin-wcslen -ffunction-sections -fdata-sections -fstack-clash-protection
        -Wall -Wextra -Wno-missing-field-initializers -Werror>
)

# The stub (docs/bob-proposal-linux-port.md §3.1).
set(bobLibcMap "${bobRuntime}/platform/linux/libc.map")
add_library(bobLibcStub SHARED "${bobRuntime}/platform/linux/libcStub.cpp")
set_target_properties(bobLibcStub PROPERTIES
    PREFIX "" OUTPUT_NAME "libc" SUFFIX ".so.6" NO_SONAME ON
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
    LINK_DEPENDS "${bobLibcMap}"
)
target_compile_options(bobLibcStub PRIVATE -fno-builtin -fno-exceptions -g0)
target_link_options(bobLibcStub PRIVATE
    -nostdlib "LINKER:-soname,libc.so.6" "LINKER:--version-script,${bobLibcMap}" "LINKER:--no-undefined-version"
)

enable_testing()
add_subdirectory(tests)
