if(APPLE)
    # Programs run on macOS 14.4 (MD2), whatever bobc itself needs.
    set(CMAKE_OSX_DEPLOYMENT_TARGET "14.4")
    include(macos/bobrt.cmake)
    bobAddMacosRuntime("${BOB_OUTPUT_DIR}")
    # As bobrtHosted below.
    add_library(bobrtHosted STATIC
        ${bobCoreSources} ${bobMacosHostSources}
        hosted/hostedRuntime.cpp
        hosted/compileThreadPosix.cpp
        platform/macos/macosHeapBlocks.cpp
    )
    target_include_directories(bobrtHosted
        PUBLIC include hosted
        PRIVATE "${PROJECT_SOURCE_DIR}/src/shared" core platform
    )
    target_compile_options(bobrtHosted PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${BOB_WARNING_FLAGS}>)
    return()
endif()

string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")

# The OS-independent core (docs/porting.md). Everything it needs from an OS is
# declared in platform/platform.h and implemented once per platform below.
set(BOB_RUNTIME_CORE_SOURCES
    core/arrays.cpp
    core/cStrings.cpp
    core/executors.cpp
    core/io.cpp
    core/objects.cpp
    core/strings.cpp
    core/tables.cpp
    core/tasks.cpp
    core/waiting.cpp
    core/threadLocals.cpp
    core/traces.cpp
    core/locks.cpp
    core/unicode.cpp
)
# The class registry's brackets for COFF images: Windows, freestanding and UEFI.
set(BOB_RUNTIME_COFF_SOURCES platform/common/coffClassRegistry.cpp)
# The image's own CRT pieces: what MSVC/LLVM code calls implicitly (mem*, _fltused).
set(BOB_RUNTIME_CRT_SOURCES crt/crtSupport.cpp)
# Windows x64 ABI assembly: the msgSend trampoline and the stack probe.
set(BOB_RUNTIME_WIN64_ABI_SOURCES
    platform/win64/chkstk.asm
    platform/win64/msgSend.asm
)

# Platforms: one list each, with platform.h's functions, bobRuntimeWrite and the entry.
set(BOB_RUNTIME_WIN64_SOURCES
    ${BOB_RUNTIME_COFF_SOURCES}
    platform/common/pageHeap.cpp
    platform/win64/win64Console.cpp
    platform/win64/win64Dll.cpp
    platform/win64/win64Entry.cpp
    platform/win64/win64HashSeed.cpp
    platform/win64/win64Io.cpp
    platform/win64/win64Memory.cpp
    platform/win64/win64Threads.cpp
)
# --profile=freestanding|uefi (design §6.4): no OS. Memory, output and halting
# go through the program's `extends Platform` hooks.
set(BOB_RUNTIME_FREESTANDING_SOURCES
    ${BOB_RUNTIME_COFF_SOURCES}
    platform/common/pageHeap.cpp
    platform/freestanding/freestandingPlatform.cpp
    platform/freestanding/freestandingLibrary.cpp
)

add_library(bobrt STATIC
    ${BOB_RUNTIME_CORE_SOURCES} core/trap.cpp ${BOB_RUNTIME_CRT_SOURCES} ${BOB_RUNTIME_WIN64_ABI_SOURCES} ${BOB_RUNTIME_WIN64_SOURCES}
    platform/win64/win64Start.cpp
)

# bobrt.dll (design §6.9): one runtime shared by a program and its bob DLLs, so they share
# the heap, the class registry, the threads and the leak report. Its import library is
# bobrtShared.lib. Each image also links bobrtImage.lib, what it needs of its own.
add_library(bobrtShared SHARED
    ${BOB_RUNTIME_CORE_SOURCES} core/trap.cpp ${BOB_RUNTIME_CRT_SOURCES} ${BOB_RUNTIME_WIN64_ABI_SOURCES} ${BOB_RUNTIME_WIN64_SOURCES}
    platform/win64/win64RuntimeDll.cpp
)
target_include_directories(bobrtShared
    PUBLIC include
    PRIVATE "${PROJECT_SOURCE_DIR}/src/shared" core platform platform/win64
)
set_target_properties(bobrtShared PROPERTIES
    OUTPUT_NAME bobrt
    ARCHIVE_OUTPUT_NAME bobrtShared
    PDB_NAME bobrtShared
    WINDOWS_EXPORT_ALL_SYMBOLS ON
)
target_link_options(bobrtShared PRIVATE /NODEFAULTLIB /ENTRY:bobRuntimeDllMain /INCREMENTAL:NO)
target_link_libraries(bobrtShared PRIVATE "${BOB_KERNEL32_LIB}")

add_library(bobrtImage STATIC ${BOB_RUNTIME_CRT_SOURCES} platform/win64/chkstk.asm)
target_include_directories(bobrtImage PRIVATE "${PROJECT_SOURCE_DIR}/src/shared" core platform)
target_include_directories(bobrt
    PUBLIC include
    PRIVATE "${PROJECT_SOURCE_DIR}/src/shared" core platform platform/win64
)

add_library(bobrtFreestanding STATIC
    ${BOB_RUNTIME_CORE_SOURCES} core/trap.cpp ${BOB_RUNTIME_CRT_SOURCES} ${BOB_RUNTIME_WIN64_ABI_SOURCES} ${BOB_RUNTIME_FREESTANDING_SOURCES}
)
target_include_directories(bobrtFreestanding
    PUBLIC include
    PRIVATE "${PROJECT_SOURCE_DIR}/src/shared" core platform
)

# No CRT, no security cookies, no RTTI/EH, no runtime checks,
# no thread-safe statics (those call CRT helpers).
foreach(runtime bobrt bobrtFreestanding bobrtShared bobrtImage)
    set_target_properties(${runtime} PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded"
        MSVC_RUNTIME_CHECKS ""
        # In the objects, not in a PDB of the build folder: `bobc -g` links it into a program's
        # PDB wherever the library has been copied.
        MSVC_DEBUG_INFORMATION_FORMAT "Embedded"
    )
    # The release preset is RelWithDebInfo, whose /Ob1 inlines only `inline`
    # functions; generated code calls into the runtime on hot paths, so it gets /Ob2.
    target_compile_options(${runtime} PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:/GS- /Zl /GR- /EHs-c- /Oi /Zc:threadSafeInit- /W4 /permissive- /utf-8>
        $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<NOT:$<CONFIG:Debug>>>:/Ob2>
    )
    target_compile_definitions(${runtime} PRIVATE
        _HAS_EXCEPTIONS=0 WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE
    )
endforeach()

set(BOB_KERNEL32_DEF "${CMAKE_CURRENT_SOURCE_DIR}/platform/win64/kernel32.def")
set(BOB_KERNEL32_LIB "${BOB_OUTPUT_DIR}/kernel32.lib")
if(BOB_LLVM_DLLTOOL)
    add_custom_command(
        OUTPUT "${BOB_KERNEL32_LIB}"
        COMMAND "${BOB_LLVM_DLLTOOL}" -m i386:x86-64 -d "${BOB_KERNEL32_DEF}" -l "${BOB_KERNEL32_LIB}"
        DEPENDS "${BOB_KERNEL32_DEF}"
        COMMENT "Generating kernel32.lib from kernel32.def"
        VERBATIM
    )
    add_custom_target(bobImportLibs ALL DEPENDS "${BOB_KERNEL32_LIB}")
else()
    message(WARNING "bob: llvm-dlltool not found; bobc will fall back to the Windows SDK kernel32.lib")
    add_custom_target(bobImportLibs)
endif()
add_dependencies(bobrt bobImportLibs)
add_dependencies(bobrtShared bobImportLibs)

# The runtime built for the compiler's own process: compile-time code is JIT
# compiled and runs against it (design §8.2). Same core and the host's memory;
# the hosted layer replaces the entry, console and trap, and the CRT supplies mem*.
add_library(bobrtHosted STATIC
    ${BOB_RUNTIME_CORE_SOURCES}
    ${BOB_RUNTIME_COFF_SOURCES}
    hosted/hostedRuntime.cpp
    hosted/compileThreadWindows.cpp
    platform/win64/win64HeapBlocks.cpp
    platform/win64/win64Io.cpp
    platform/win64/win64Threads.cpp
    platform/win64/msgSend.asm
)
target_include_directories(bobrtHosted
    PUBLIC include hosted
    PRIVATE "${PROJECT_SOURCE_DIR}/src/shared" core platform platform/win64
)
target_compile_options(bobrtHosted PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/EHsc /W4 /permissive- /utf-8>)
target_compile_definitions(bobrtHosted PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
