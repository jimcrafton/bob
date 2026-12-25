include(FetchContent)

set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
FetchContent_Declare(googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.15.2
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(googletest)

add_executable(bobTests
    astTests.cpp
    completionTests.cpp
    driverOptionsTests.cpp
    endToEndTests.cpp
    freestandingTests.cpp
    importTests.cpp
    layoutTests.cpp
    lexerTests.cpp
    lintTests.cpp
    memoryTests.cpp
    parserTests.cpp
    queryTests.cpp
    reflectionTests.cpp
    runProgramTests.cpp
    semanticTests.cpp
    serveTests.cpp
    syntaxCorpusTests.cpp
    toolingTests.cpp
    unicodeTests.cpp
    "${PROJECT_SOURCE_DIR}/src/runtime/core/unicode.cpp"
)
target_include_directories(bobTests PRIVATE "${PROJECT_SOURCE_DIR}/src/runtime/core")
# A tool as codetools is one: C++17, and bob::tooling's public headers only.
add_library(bobToolingClient17 STATIC toolingClient17.cpp)
target_compile_features(bobToolingClient17 PRIVATE cxx_std_17)
set_target_properties(bobToolingClient17 PROPERTIES CXX_STANDARD 17)
target_compile_options(bobToolingClient17 PRIVATE /W4 /permissive-)
target_link_libraries(bobToolingClient17 PRIVATE bob::tooling)
# workspaceImpl.h, for the hook that sees each analysis start.
target_include_directories(bobTests PRIVATE "${PROJECT_SOURCE_DIR}/src/tooling")
target_link_libraries(bobTests PRIVATE bobCompiler bobImport bobServe bobToolingClient17 GTest::gtest_main)
# As for bobCompiler: C4702 fires inside inlined LLVM headers (llvm/ADT/bit.h).
target_compile_options(bobTests PRIVATE /wd4702)
# An assembled object for bobc to link (design §6.7: code that needs real assembly).
add_library(bobTestAsm OBJECT programs/asm/addTwo.asm)
# Enters @[interrupt] stubs from user mode with a fake CPU frame (design §6.8).
add_library(bobTestInterruptAsm OBJECT programs/asm/raiseInterrupt.asm)
# Checks that a DLL's generated C header compiles (optional: empty when there's no clang).
find_program(BOB_TEST_CLANG clang HINTS "${LLVM_TOOLS_BINARY_DIR}" "C:/Program Files/LLVM/bin")
if(NOT BOB_TEST_CLANG)
    set(BOB_TEST_CLANG "")
endif()
target_compile_definitions(bobTests PRIVATE
    BOB_TEST_RUNTIME_DIR="${BOB_OUTPUT_DIR}"
    BOB_TEST_PROGRAMS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/programs"
    BOB_TEST_SOURCE_DIR="${PROJECT_SOURCE_DIR}/src"
    BOB_TEST_ASM_OBJECT="$<TARGET_OBJECTS:bobTestAsm>"
    BOB_TEST_INTERRUPT_OBJECT="$<TARGET_OBJECTS:bobTestInterruptAsm>"
    BOB_TEST_CLANG="${BOB_TEST_CLANG}"
    BOB_TEST_WIN32_METADATA="${BOB_WIN32_METADATA}"
)
# Modules.MakeCompilesModulesInParallel starts bobc for each module.
add_dependencies(bobTests bobc bobrt bobrtShared bobrtImage bobrtFreestanding bobImportLibs bobTestAsm bobTestInterruptAsm)
# Python.ModuleScriptPasses runs tests/python/moduleTests.py against the built module.
if(BOB_BUILD_PYTHON)
    target_compile_definitions(bobTests PRIVATE
        BOB_TEST_PYTHON="${BOB_PYTHON_EXECUTABLE}"
        BOB_TEST_PYTHON_MODULE_DIR="$<TARGET_FILE_DIR:bobPython>"
    )
    add_dependencies(bobTests bobPython)
endif()
