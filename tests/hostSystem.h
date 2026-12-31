#pragma once

#include "target.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

// The tests name files as bobc makes them on Windows. On another system `app.exe`, `app.obj` and `units/kit.lib` are
// `app`, `app.o` and `units/libkit.a`, and `api.dll` is `libapi.dylib`.
inline std::string hostFile(const std::string& name)
{
    if constexpr (bob::hostSystem == bob::TargetSystem::windows) {
        return name;
    }
    else {
        const std::string stem = name.size() > 4 ? name.substr(0, name.size() - 4) : std::string();
        if (name.ends_with(".exe")) {
            return stem;
        }
        if (name.ends_with(".obj")) {
            return stem + ".o";
        }
        if (name.ends_with(".lib")) {
            const size_t slash = stem.find_last_of("/\\");
            const size_t start = slash == std::string::npos ? 0 : slash + 1;
            return stem.substr(0, start) + "lib" + stem.substr(start) + ".a";
        }
        if (name.ends_with(".dll")) {
            const size_t slash = stem.find_last_of("/\\");
            const size_t start = slash == std::string::npos ? 0 : slash + 1;
            return stem.substr(0, start) + bob::sharedLibraryName(bob::hostSystem, stem.substr(start));
        }
        return name;
    }
}

// Whether bobc makes DLLs, and bob DLLs, for this system.
inline constexpr bool hostHasDlls = bob::hostSystem != bob::TargetSystem::linuxGnu;

// For tests that build a module both ways: as a static library (false) and as a bob DLL (true), where there are those.
inline std::vector<bool> moduleForms()
{
    return hostHasDlls ? std::vector<bool>{false, true} : std::vector<bool>{false};
}

// First in a test that only Windows can run, with why, or the task that brings it elsewhere.
#define BOB_ONLY_ON_WINDOWS(why)                                      \
    if (bob::hostSystem != bob::TargetSystem::windows) {              \
        GTEST_SKIP() << "only on Windows: " << why;                   \
    }                                                                 \
    static_assert(true, "")
