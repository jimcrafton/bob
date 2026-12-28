# bob::driver::compilerId() (docs/building.md "Make mode"): a hash of everything that decides the code bobc
# makes of a module, made at build time. Included, it gives bobCompilerSources(). Run with -P, it writes OUTPUT:
#   cmake -DSOURCE_ROOT=<bob>/src -DLLVM_VERSION=23.1.2 -DOUTPUT=compilerId.cpp -P compilerId.cmake
cmake_minimum_required(VERSION 3.30)
include("${CMAKE_CURRENT_LIST_DIR}/frontEndId.cmake")

# The runtime too: compile-time code runs on it, and its results end up in the module.
function(bobCompilerSources result root)
    set(patterns "${root}/core/*.bob")
    foreach(folder shared syntax semantic compiler runtime)
        list(APPEND patterns "${root}/${folder}/*.h" "${root}/${folder}/*.cpp" "${root}/${folder}/*.inc" "${root}/${folder}/*.asm")
    endforeach()
    file(GLOB_RECURSE sources RELATIVE "${root}" ${ARGN} ${patterns})
    list(SORT sources)
    set(${result} "${sources}" PARENT_SCOPE)
endfunction()

if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
    bobCompilerSources(sources "${SOURCE_ROOT}")
    bobHashSources(id "${SOURCE_ROOT}" "${sources}" "LLVM ${LLVM_VERSION}\n")
    file(CONFIGURE OUTPUT "${OUTPUT}" CONTENT [[
#include "driver/driverOptions.h"

namespace bob::driver {

const char* compilerId()
{
    return "@id@";
}

}
]] @ONLY)
endif()
