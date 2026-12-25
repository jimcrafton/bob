# bob::tooling::frontEndId() (docs/tooling.md): a hash of the front end's sources, made at build time.
# Included, it gives bobFrontEndSources(). Run with -P, it writes OUTPUT for the sources under SOURCE_ROOT:
#   cmake -DSOURCE_ROOT=<bob>/src -DVERSION=0.1.0 -DOUTPUT=version.cpp -P frontEndId.cmake
cmake_minimum_required(VERSION 3.30)

# Relative to `root`, sorted. With CONFIGURE_DEPENDS, a file added or removed runs the build's command again.
function(bobFrontEndSources result root)
    set(patterns "${root}/shared/abi.h")   # compiled into bobSemantic
    foreach(library syntax semantic tooling)
        list(APPEND patterns "${root}/${library}/*.h" "${root}/${library}/*.cpp")
    endforeach()
    file(GLOB_RECURSE sources RELATIVE "${root}" ${ARGN} ${patterns})
    list(SORT sources)
    set(${result} "${sources}" PARENT_SCOPE)
endfunction()

if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
    bobFrontEndSources(sources "${SOURCE_ROOT}")
    set(all "")
    foreach(source IN LISTS sources)
        file(READ "${SOURCE_ROOT}/${source}" text)
        string(REPLACE "\r\n" "\n" text "${text}")   # git may check out either
        string(SHA256 hash "${text}")
        string(APPEND all "${source} ${hash}\n")
    endforeach()
    string(SHA256 id "${all}")
    string(SUBSTRING "${id}" 0 16 id)
    # Written only when it differs, so nothing is compiled or linked again without need.
    file(CONFIGURE OUTPUT "${OUTPUT}" CONTENT [[
#include "bob/tooling/version.h"

namespace bob::tooling {

const char* bobVersion()
{
    return "@VERSION@";
}

const char* frontEndId()
{
    return "@id@";
}

}
]] @ONLY)
endif()
