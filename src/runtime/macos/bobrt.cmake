# The macOS runtime, bobrt: for the project in this folder, and for bobc's own build (src/runtime/CMakeLists.txt).
# The includer sets the oldest macOS (CMAKE_OSX_DEPLOYMENT_TARGET 14.4, MD2) and calls bobAddMacosRuntime.
set(bobRuntime "${CMAKE_CURRENT_LIST_DIR}/..")
set(bobShared "${bobRuntime}/../shared")

# The same files as BOB_RUNTIME_CORE_SOURCES in src/runtime/CMakeLists.txt.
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
    core/waiting.cpp
)
# What the runtime inside bobc shares with a program's.
set(bobMacosHostSources
    platform/common/stackOverflow.cpp
    platform/macos/macosIo.cpp
    platform/macos/macosMemory.cpp
    platform/macos/macosThreads.cpp
    platform/macos/msgSend.S
)
set(bobMacosProgramSources
    core/trap.cpp
    crt/crtSupport.cpp
    platform/common/pageHeap.cpp
    platform/macos/macosConsole.cpp
    platform/macos/macosEntry.cpp
    platform/macos/macosHashSeed.cpp
    platform/macos/macosLibrary.cpp
)
list(TRANSFORM bobCoreSources PREPEND "${bobRuntime}/")
list(TRANSFORM bobMacosHostSources PREPEND "${bobRuntime}/")
list(TRANSFORM bobMacosProgramSources PREPEND "${bobRuntime}/")

# libbobrt.a, libbobrt.dylib, libbobrtImage.a and libSystem.tbd, in `directory`.
function(bobAddMacosRuntime directory)
    add_library(bobrt STATIC ${bobCoreSources} ${bobMacosHostSources} ${bobMacosProgramSources} "${bobRuntime}/platform/macos/macosStart.cpp")
    # The runtime that a program and its bob libraries share (design §6.9), as bobrt.dll on Windows, and what each of
    # them links of its own.
    add_library(bobrtShared SHARED ${bobCoreSources} ${bobMacosHostSources} ${bobMacosProgramSources} "${bobRuntime}/platform/macos/macosImages.cpp")
    add_library(bobrtImage STATIC "${bobRuntime}/crt/crtSupport.cpp")
    set_target_properties(bobrt bobrtShared bobrtImage PROPERTIES
        ARCHIVE_OUTPUT_DIRECTORY "${directory}"
        LIBRARY_OUTPUT_DIRECTORY "${directory}"
    )
    set_target_properties(bobrtShared PROPERTIES OUTPUT_NAME bobrt MACOSX_RPATH ON BUILD_WITH_INSTALL_NAME_DIR ON INSTALL_NAME_DIR "@rpath")
    # As the Windows and Linux runtimes are built: no stack cookies, RTTI, exceptions or guarded statics, which would
    # all need the C++ runtime. Loops that count a string's bytes stay loops, as the stub has no strlen.
    foreach(runtime bobrt bobrtShared bobrtImage)
        target_include_directories(${runtime} PRIVATE
            "${bobRuntime}/include" "${bobShared}" "${bobRuntime}/core" "${bobRuntime}/platform"
        )
        target_compile_options(${runtime} PRIVATE
            $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti -fno-stack-protector -fno-threadsafe-statics
                -fno-builtin-strlen -fno-builtin-wcslen
                -Wall -Wextra -Wno-missing-field-initializers -Werror>
        )
    endforeach()
    configure_file("${bobRuntime}/platform/macos/libSystem.tbd" "${directory}/libSystem.tbd" COPYONLY)

    # It exports what generated code calls, and the start of an image. A program with a static runtime gets
    # bobCompilerDiagnostic from bobc's own `-alias` (driver/linker.cpp).
    set(exportList "${bobRuntime}/core/runtimeExports.inc")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${exportList}")
    file(STRINGS "${exportList}" exports REGEX "^BOB_RUNTIME_(FUNCTION|DATA)")
    list(TRANSFORM exports REPLACE "^BOB_RUNTIME_[A-Z]+\\(([A-Za-z0-9_]+)\\).*$" "_\\1")
    list(APPEND exports _bobRunProgram _bobStartImage _bobCompilerDiagnostic)
    list(JOIN exports "\n" exports)
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/bobrtShared.exports" CONTENT "${exports}\n" @ONLY)
    target_link_options(bobrtShared PRIVATE -nostdlib
        "LINKER:-exported_symbols_list,${CMAKE_CURRENT_BINARY_DIR}/bobrtShared.exports"
        "LINKER:-alias,_bobRuntimeTrap,_bobCompilerDiagnostic"
    )
    target_link_libraries(bobrtShared PRIVATE "${directory}/libSystem.tbd")
    set_property(TARGET bobrtShared APPEND PROPERTY LINK_DEPENDS "${directory}/libSystem.tbd" "${CMAKE_CURRENT_BINARY_DIR}/bobrtShared.exports")
endfunction()
