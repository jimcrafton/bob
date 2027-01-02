include(FetchContent)

set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
FetchContent_Declare(googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.15.2
    GIT_SHALLOW TRUE
    EXCLUDE_FROM_ALL
)
FetchContent_MakeAvailable(googletest)

# A tool as codetools is one: C++17, and bob::tooling's public headers only.
function(bobAddToolingClient name tooling)
    add_library(${name} STATIC toolingClient17.cpp)
    set_target_properties(${name} PROPERTIES CXX_STANDARD 17)
    if(MSVC)
        target_compile_options(${name} PRIVATE /W4 /permissive-)
    endif()
    target_link_libraries(${name} PRIVATE ${tooling})
endfunction()

# Tests of bob::tooling that need neither LLVM nor the driver: in bobTests and in bobToolingTests.
set(bobToolingTestSources
    completionTests.cpp
    genericToolTests.cpp
    referenceTests.cpp
    renameTests.cpp
    semanticTokenTests.cpp
    toolingTests.cpp
    workspaceTests.cpp
)
set(bobToolingTestDefinitions
    BOB_TEST_PROGRAMS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/programs"
    BOB_TEST_SOURCE_DIR="${PROJECT_SOURCE_DIR}/src"
)

# bobToolingTests runs on copies of the libraries built with the checked STL, which the libraries tools link must not
# have: a failed check is a __fastfail, which nothing can catch. Everything in it is built that way, GoogleTest included,
# so the linker can't pick an unchecked copy of an inline function.
foreach(library Syntax Semantic Tooling)
    get_target_property(bobSources bob${library} SOURCES)
    get_target_property(bobSourceDir bob${library} SOURCE_DIR)
    set(bobAbsoluteSources "")
    foreach(source IN LISTS bobSources)
        cmake_path(ABSOLUTE_PATH source BASE_DIRECTORY "${bobSourceDir}")
        list(APPEND bobAbsoluteSources "${source}")
    endforeach()
    add_library(bob${library}Checked STATIC ${bobAbsoluteSources})
    target_include_directories(bob${library}Checked PRIVATE $<TARGET_PROPERTY:bob${library},INCLUDE_DIRECTORIES>)
    target_include_directories(bob${library}Checked INTERFACE $<TARGET_PROPERTY:bob${library},INTERFACE_INCLUDE_DIRECTORIES>)
    target_compile_options(bob${library}Checked PRIVATE $<TARGET_PROPERTY:bob${library},COMPILE_OPTIONS>)
endforeach()
target_compile_options(bobSyntaxChecked INTERFACE $<TARGET_PROPERTY:bobSyntax,INTERFACE_COMPILE_OPTIONS>)
add_dependencies(bobSemanticChecked bobSemantic)   # which generates coreSource.cpp
add_dependencies(bobToolingChecked bobTooling)   # and version.cpp
target_link_libraries(bobSemanticChecked PUBLIC bobSyntaxChecked)
target_link_libraries(bobToolingChecked PRIVATE bobSemanticChecked)
bobAddToolingClient(bobToolingClient17Checked bobToolingChecked)

add_library(bobGtestChecked STATIC
    "${googletest_SOURCE_DIR}/googletest/src/gtest-all.cc"
    "${googletest_SOURCE_DIR}/googletest/src/gtest_main.cc"
)
target_include_directories(bobGtestChecked
    PUBLIC "${googletest_SOURCE_DIR}/googletest/include"
    PRIVATE "${googletest_SOURCE_DIR}/googletest"
)

add_executable(bobToolingTests ${bobToolingTestSources})
target_include_directories(bobToolingTests PRIVATE "${PROJECT_SOURCE_DIR}/src/tooling")
target_compile_definitions(bobToolingTests PRIVATE ${bobToolingTestDefinitions})
target_link_libraries(bobToolingTests PRIVATE bobToolingClient17Checked bobToolingChecked bobSemanticChecked bobGtestChecked)

# libstdc++'s and libc++'s checks abort the same way.
if(MSVC)
    set(bobCheckedStl _MSVC_STL_HARDENING=1)
else()
    set(bobCheckedStl _GLIBCXX_ASSERTIONS=1 _LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE)
endif()
foreach(target bobSyntaxChecked bobSemanticChecked bobToolingChecked bobToolingClient17Checked bobGtestChecked bobToolingTests)
    target_compile_definitions(${target} PRIVATE ${bobCheckedStl})
endforeach()

if(BOB_TOOLING_ONLY)
    return()
endif()

bobAddToolingClient(bobToolingClient17 bob::tooling)

# What `bobc -g` makes: these read PDBs and drive Windows' debugger, and gdb and lldb in WSL; on macOS lldb.
if(WIN32)
    set(bobDebuggerTestSources debugInfoTests.cpp debuggerTests.cpp linuxDebugTests.cpp)
elseif(APPLE)
    set(bobDebuggerTestSources lldbTests.cpp)
endif()
add_executable(bobTests
    ${bobDebuggerTestSources}
    astTests.cpp
    cSignatureTests.cpp
    docTests.cpp
    driverOptionsTests.cpp
    endToEndTests.cpp
    freestandingTests.cpp
    hashSeedTests.cpp
    importTests.cpp
    interfaceSelectionTests.cpp
    layoutTests.cpp
    lexerTests.cpp
    lintTests.cpp
    linuxLinkTests.cpp
    memoryTests.cpp
    parserTests.cpp
    queryTests.cpp
    referenceCountTests.cpp
    reflectionTests.cpp
    runProgramTests.cpp
    semanticTests.cpp
    serveTests.cpp
    syntaxCorpusTests.cpp
    unicodeTests.cpp
    ${bobToolingTestSources}
    "${PROJECT_SOURCE_DIR}/src/runtime/core/unicode.cpp"
)
target_include_directories(bobTests PRIVATE "${PROJECT_SOURCE_DIR}/src/runtime/core")
# workspaceImpl.h, for the hook that sees each analysis start.
target_include_directories(bobTests PRIVATE "${PROJECT_SOURCE_DIR}/src/tooling")
target_link_libraries(bobTests PRIVATE bobCompiler bobImport bobServe bobToolingClient17 GTest::gtest_main)
# bobTestAsm: an assembled object for bobc to link (design §6.7: code that needs real assembly).
if(WIN32)
    target_link_libraries(bobTests PRIVATE xmllite shlwapi)
    # As for bobCompiler: C4702 fires inside inlined LLVM headers (llvm/ADT/bit.h).
    target_compile_options(bobTests PRIVATE /wd4702)
    add_library(bobTestAsm OBJECT programs/asm/addTwo.asm)
    # Enters @[interrupt] stubs from user mode with a fake CPU frame (design §6.8).
    add_library(bobTestInterruptAsm OBJECT programs/asm/raiseInterrupt.asm)
    set(bobInterruptObject "$<TARGET_OBJECTS:bobTestInterruptAsm>")
    set(bobTestRuntimes bobrtShared bobrtImage bobrtFreestanding bobImportLibs bobTestInterruptAsm)
else()
    add_library(bobTestAsm OBJECT programs/asm/addTwo.S)
    target_compile_options(bobTestAsm PRIVATE -mmacosx-version-min=14.4)   # as bob programs
    set(bobInterruptObject "")   # x86-64 only
    set(bobTestRuntimes "")
endif()
# Checks that a DLL's generated C header compiles (optional: empty when there's no clang).
find_program(BOB_TEST_CLANG clang HINTS "${LLVM_TOOLS_BINARY_DIR}" "C:/Program Files/LLVM/bin")
if(NOT BOB_TEST_CLANG)
    set(BOB_TEST_CLANG "")
endif()
# Reads the PDBs `bobc -g` writes (optional: those tests are skipped without it).
find_program(BOB_TEST_PDBUTIL llvm-pdbutil HINTS "${LLVM_TOOLS_BINARY_DIR}" "C:/Program Files/LLVM/bin")
if(NOT BOB_TEST_PDBUTIL)
    set(BOB_TEST_PDBUTIL "")
endif()
# Checks the DWARF `bobc -g --target=linux` writes (optional too).
find_program(BOB_TEST_DWARFDUMP llvm-dwarfdump HINTS "${LLVM_TOOLS_BINARY_DIR}" "C:/Program Files/LLVM/bin")
if(NOT BOB_TEST_DWARFDUMP)
    set(BOB_TEST_DWARFDUMP "")
endif()
# The debuggers for Linux programs, as commands in WSL. A test is skipped without its debugger.
set(BOB_TEST_GDB "gdb" CACHE STRING "gdb in WSL, for bobTests")
set(BOB_TEST_LLDB "lldb" CACHE STRING "lldb in WSL, for bobTests")
# Runs `bobc -g` programs under dbgeng, from the Windows SDK's Debugging Tools (optional too).
find_path(BOB_TEST_DEBUGGERS_DIR dbgeng.dll PATHS "C:/Program Files (x86)/Windows Kits/10/Debuggers/x64" NO_DEFAULT_PATH)
if(NOT BOB_TEST_DEBUGGERS_DIR)
    set(BOB_TEST_DEBUGGERS_DIR "")
endif()
# The runtime for Linux programs, which src/runtime/linux builds in WSL (docs/building.md, "Linux"). The `run` programs
# for Linux are skipped without it.
set(BOB_TEST_LINUX_RUNTIME_DIR "${PROJECT_SOURCE_DIR}/out/build/linux-release/lib" CACHE PATH "Folder of libbobrt.a and libc.so.6 for bobTests")
target_compile_definitions(bobTests PRIVATE
    BOB_TEST_RUNTIME_DIR="${BOB_OUTPUT_DIR}"
    BOB_TEST_LINUX_RUNTIME_DIR="${BOB_TEST_LINUX_RUNTIME_DIR}"
    ${bobToolingTestDefinitions}
    BOB_TEST_ASM_OBJECT="$<TARGET_OBJECTS:bobTestAsm>"
    BOB_TEST_INTERRUPT_OBJECT="${bobInterruptObject}"
    BOB_TEST_CLANG="${BOB_TEST_CLANG}"
    BOB_TEST_REPOSITORY_DIR="${PROJECT_SOURCE_DIR}"
    BOB_TEST_PDBUTIL="${BOB_TEST_PDBUTIL}"
    BOB_TEST_DEBUGGERS_DIR="${BOB_TEST_DEBUGGERS_DIR}"
    BOB_TEST_DWARFDUMP="${BOB_TEST_DWARFDUMP}"
    BOB_TEST_GDB="${BOB_TEST_GDB}"
    BOB_TEST_LLDB="${BOB_TEST_LLDB}"
    BOB_TEST_WIN32_METADATA="${BOB_WIN32_METADATA}"
)
# Modules.MakeCompilesModulesInParallel starts bobc for each module.
add_dependencies(bobTests bobc bobrt bobTestAsm ${bobTestRuntimes})
# Python.ModuleScriptPasses runs tests/python/moduleTests.py against the built module.
if(BOB_BUILD_PYTHON)
    target_compile_definitions(bobTests PRIVATE
        BOB_TEST_PYTHON="${BOB_PYTHON_EXECUTABLE}"
        BOB_TEST_PYTHON_MODULE_DIR="$<TARGET_FILE_DIR:bobPython>"
    )
    add_dependencies(bobTests bobPython)
endif()
