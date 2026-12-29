# The files of src/core as C++ arrays, compiled into bobSemantic, so neither bobc nor a tool has a file to find.
#   cmake -DSCALAR=<scalar.bob> -DCONTAINERS=<containers.bob> -DOUTPUT=coreSource.cpp -P embedCore.cmake
cmake_minimum_required(VERSION 3.30)
foreach(each scalar containers)
    string(TOUPPER "${each}" source)
    file(READ "${${source}}" text HEX)
    string(REPLACE "0d0a" "0a" text "${text}")   # git may check out either
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," ${each} "${text}")
endforeach()
file(CONFIGURE OUTPUT "${OUTPUT}" CONTENT [[
#include "core.h"

namespace bob::sema {

namespace {

const char scalar[] = {@scalar@};
const char containers[] = {@containers@};

}

std::string_view coreSource()
{
    return {scalar, sizeof(scalar)};
}

std::string_view containersSource()
{
    return {containers, sizeof(containers)};
}

}
]] @ONLY)
