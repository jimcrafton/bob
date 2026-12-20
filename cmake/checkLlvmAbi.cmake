# Builds and runs a small program against the LLVM libraries to catch an LLVM built by a
# different MSVC version than the one building bob (docs/building.md, "LLVM and the MSVC version").
# The result is cached per LLVM root, compiler version and build type.

option(BOB_CHECK_LLVM_ABI "Check at configure time that LLVM works with this compiler" ON)
if(NOT BOB_CHECK_LLVM_ABI)
    return()
endif()

set(bobLlvmAbiKey "${LLVM_DIR}|${CMAKE_CXX_COMPILER_VERSION}|${CMAKE_BUILD_TYPE}")
if(BOB_LLVM_ABI_CHECKED STREQUAL bobLlvmAbiKey)
    return()
endif()

message(STATUS "bob: checking LLVM against MSVC ${CMAKE_CXX_COMPILER_VERSION}")
llvm_map_components_to_libnames(bobLlvmAbiLibs core support)
separate_arguments(bobLlvmAbiDefinitions NATIVE_COMMAND "${LLVM_DEFINITIONS}")
set(bobSavedTryConfiguration "${CMAKE_TRY_COMPILE_CONFIGURATION}")
set(CMAKE_TRY_COMPILE_CONFIGURATION "${CMAKE_BUILD_TYPE}")
try_run(bobLlvmAbiRun bobLlvmAbiCompile
    SOURCES "${CMAKE_CURRENT_LIST_DIR}/llvmAbiCheck.cpp"
    CMAKE_FLAGS "-DINCLUDE_DIRECTORIES=${LLVM_INCLUDE_DIRS}"
    COMPILE_DEFINITIONS ${bobLlvmAbiDefinitions} /permissive- /Zc:__cplusplus
    LINK_LIBRARIES ${bobLlvmAbiLibs}
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    COMPILE_OUTPUT_VARIABLE bobLlvmAbiCompileOutput
    RUN_OUTPUT_VARIABLE bobLlvmAbiRunOutput
)
set(CMAKE_TRY_COMPILE_CONFIGURATION "${bobSavedTryConfiguration}")

if(NOT bobLlvmAbiCompile)
    message(FATAL_ERROR "bob: couldn't build a test program against the LLVM in ${LLVM_DIR}. "
        "Check BOB_LLVM_ROOT, and that it is a ${CMAKE_BUILD_TYPE}-compatible LLVM build "
        "(Debug bob needs a Debug LLVM).\n${bobLlvmAbiCompileOutput}")
endif()
if(NOT bobLlvmAbiRun EQUAL 0)
    message(FATAL_ERROR "bob: the LLVM in ${LLVM_DIR} doesn't work with this compiler "
        "(MSVC ${CMAKE_CXX_COMPILER_VERSION}): a small test program using it failed "
        "(result ${bobLlvmAbiRun}). The usual cause is an LLVM built with a different MSVC "
        "version: Visual Studio updates can change C++ class layout. Rebuild LLVM with the "
        "current Visual Studio (docs/building.md). To skip this check, configure with "
        "-DBOB_CHECK_LLVM_ABI=OFF.")
endif()
set(BOB_LLVM_ABI_CHECKED "${bobLlvmAbiKey}" CACHE INTERNAL "LLVM root, compiler and build type that passed the LLVM ABI check")
