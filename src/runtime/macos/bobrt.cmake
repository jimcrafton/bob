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
)
list(TRANSFORM bobCoreSources PREPEND "${bobRuntime}/")
list(TRANSFORM bobMacosHostSources PREPEND "${bobRuntime}/")
list(TRANSFORM bobMacosProgramSources PREPEND "${bobRuntime}/")

# libbobrt.a and libSystem.tbd, in `directory`.
function(bobAddMacosRuntime directory)
    add_library(bobrt STATIC ${bobCoreSources} ${bobMacosHostSources} ${bobMacosProgramSources})
    target_include_directories(bobrt PRIVATE
        "${bobRuntime}/include" "${bobShared}" "${bobRuntime}/core" "${bobRuntime}/platform"
    )
    set_target_properties(bobrt PROPERTIES ARCHIVE_OUTPUT_DIRECTORY "${directory}")
    # As the Windows and Linux runtimes are built: no stack cookies, RTTI, exceptions or guarded statics, which would
    # all need the C++ runtime. Loops that count a string's bytes stay loops, as the stub has no strlen.
    target_compile_options(bobrt PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti -fno-stack-protector -fno-threadsafe-statics
            -fno-builtin-strlen -fno-builtin-wcslen
            -Wall -Wextra -Wno-missing-field-initializers -Werror>
    )
    configure_file("${bobRuntime}/platform/macos/libSystem.tbd" "${directory}/libSystem.tbd" COPYONLY)
endfunction()
