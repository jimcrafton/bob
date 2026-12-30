# bob vs C++ benchmarks (docs/benchmarks.md). Not part of bobTests: timings
# are reported, not asserted. Run bin/bobBench.exe from the x64-release preset.

# Each bench/cpp/<name>[.<variant>].cpp is a C++ counterpart of bench/programs/<name>.bob.
# They're always optimized (/O2, release static CRT, no checked iterators), in
# every preset, so the comparison is against what C++ ships (/Ob2: the release
# preset is RelWithDebInfo, which would otherwise give /Ob1).
file(GLOB BOB_BENCH_CPP_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cpp/*.cpp")
set(BOB_BENCH_CPP_TARGETS)
foreach(source ${BOB_BENCH_CPP_SOURCES})
    get_filename_component(stem "${source}" NAME_WE)
    get_filename_component(name "${source}" NAME)
    string(REGEX REPLACE "\\.cpp$" "" stem "${name}")
    string(REPLACE "." "_" target "benchCpp_${stem}")
    add_executable(${target} "${source}")
    set_target_properties(${target} PROPERTIES
        OUTPUT_NAME "${stem}"
        RUNTIME_OUTPUT_DIRECTORY "${BOB_OUTPUT_DIR}/bench"
        MSVC_RUNTIME_LIBRARY "MultiThreaded"
        MSVC_RUNTIME_CHECKS ""
    )
    target_compile_options(${target} PRIVATE /O2 /Ob2 /EHsc /W4 /permissive-)
    target_compile_definitions(${target} PRIVATE NDEBUG _ITERATOR_DEBUG_LEVEL=0 _CRT_SECURE_NO_WARNINGS)
    list(APPEND BOB_BENCH_CPP_TARGETS ${target})
endforeach()
# std::expected
set_target_properties(benchCpp_errorsRare_expected benchCpp_errorsOften_expected PROPERTIES CXX_STANDARD 23)

add_executable(bobBench runner/bobBench.cpp)
target_compile_definitions(bobBench PRIVATE BOB_BENCH_PROGRAMS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/programs" WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(bobBench PRIVATE /W4 /permissive- /utf-8)
add_dependencies(bobBench bobc bobrt bobImportLibs ${BOB_BENCH_CPP_TARGETS})

# The editor half of tools/bench/compileBench.py: bob::tooling against libclang (found by src/import).
add_executable(diagnosticsBench "${PROJECT_SOURCE_DIR}/tools/bench/diagnosticsBench.cpp")
target_include_directories(diagnosticsBench SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
target_compile_definitions(diagnosticsBench PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(diagnosticsBench PRIVATE /W4 /permissive- /utf-8)
target_link_libraries(diagnosticsBench PRIVATE bob::tooling "${BOB_LIBCLANG}" psapi)
add_dependencies(diagnosticsBench bobLibclangDll)
