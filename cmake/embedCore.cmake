# src/core/scalar.bob as a C++ array, compiled into bobSemantic, so neither bobc nor a tool has a file to find.
#   cmake -DSOURCE=<scalar.bob> -DOUTPUT=coreSource.cpp -P embedCore.cmake
cmake_minimum_required(VERSION 3.30)
file(READ "${SOURCE}" text HEX)
string(REPLACE "0d0a" "0a" text "${text}")   # git may check out either
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," text "${text}")
file(CONFIGURE OUTPUT "${OUTPUT}" CONTENT [[
#include "core.h"

namespace bob::sema {

namespace {

const char text[] = {@text@};

}

std::string_view coreSource()
{
    return {text, sizeof(text)};
}

}
]] @ONLY)
