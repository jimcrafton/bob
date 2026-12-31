# bobFuzz: a libFuzzer target over bob::tooling with AddressSanitizer (docs/building.md, "Fuzzing"). A project of its own,
# not part of bob's build: it compiles its own copies of the libraries, with the sanitizers and the checked STL that the
# libraries tools link must not have (a failed check is a __fastfail, which nothing can catch).
cmake_minimum_required(VERSION 3.30)
project(bobFuzz LANGUAGES CXX)

if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    message(FATAL_ERROR "bobFuzz builds with clang-cl on Windows, clang on Linux and LLVM's own clang on macOS (tests/fuzz/CMakePresets.json)")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
# AddressSanitizer has no debug CRT.
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)

if(NOT MSVC)
    # UndefinedBehaviorSanitizer too, and leaks are findings.
    add_compile_options(-fsanitize=address,undefined,fuzzer-no-link -fno-sanitize-recover=all)
    add_link_options(-fsanitize=address,undefined)
    add_compile_definitions(_GLIBCXX_ASSERTIONS=1 _LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE)
else()
    # Not inlined: with AddressSanitizer, clang 19 unwinds wrongly out of an inlined function that only throws (Parser::fail).
    add_compile_options(-fsanitize=address -fsanitize=fuzzer-no-link /Ob0)
    # libFuzzer's own library is built without the STL's container annotations, so nothing here can have them.
    add_compile_definitions(_MSVC_STL_HARDENING=1 _DISABLE_STRING_ANNOTATION _DISABLE_VECTOR_ANNOTATION
                            _ALLOW_COMPILER_AND_STL_VERSION_MISMATCH)
endif()

set(bobSource "${CMAKE_CURRENT_SOURCE_DIR}/../../src")
foreach(library syntax semantic tooling)
    add_subdirectory("${bobSource}/${library}" "${CMAKE_BINARY_DIR}/${library}")
endforeach()
target_compile_options(bobSyntax PUBLIC -Wno-missing-field-initializers)

add_executable(bobFuzz fuzzWorkspace.cpp)
target_link_libraries(bobFuzz PRIVATE bob::tooling)

if(NOT MSVC)
    target_link_options(bobFuzz PRIVATE -fsanitize=fuzzer)   # and its stack is the shell's: `ulimit -s 65536`
    return()
endif()

# CMake calls the linker itself, so what clang-cl would add for -fsanitize=fuzzer,address is spelled out.
execute_process(COMMAND "${CMAKE_CXX_COMPILER}" /clang:--print-resource-dir OUTPUT_VARIABLE bobClangResources OUTPUT_STRIP_TRAILING_WHITESPACE)
file(TO_CMAKE_PATH "${bobClangResources}/lib/windows" bobSanitizers)
foreach(library fuzzer asan asan_cxx)
    target_link_libraries(bobFuzz PRIVATE "${bobSanitizers}/clang_rt.${library}-x86_64.lib")
    target_link_options(bobFuzz PRIVATE "/WHOLEARCHIVE:${bobSanitizers}/clang_rt.${library}-x86_64.lib")
endforeach()
# The front end is made for a tool's 8 MB stack; the sanitizer's frames are several times larger.
target_link_options(bobFuzz PRIVATE /DEBUG /INCREMENTAL:NO /STACK:67108864)
