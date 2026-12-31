#pragma once

#include <string>
#include <string_view>

namespace bob {

// The system a unit is compiled for: `bobc --target=` (docs/bob-proposal-linux-port.md §3.4). What
// depends on it, the triple, the object format, the linker and the names of files, asks here.
// Freestanding and UEFI images have no system; they use the Windows object format and calling
// convention, so their target is `windows` wherever bobc runs.
enum class TargetSystem {
    windows,   // x86_64-pc-windows-msvc: COFF, lld-link
    linuxGnu,  // x86_64-unknown-linux-gnu: ELF, ld.lld, glibc 2.34 or later
    macos,     // arm64-apple-macosx14.4.0: Mach-O, ld64.lld, macOS 14.4 or later (docs/bob-proposal-macos-port.md)
};

// The system bobc itself runs on, where compile-time code runs too.
#ifdef _WIN32
inline constexpr TargetSystem hostSystem = TargetSystem::windows;
#elif defined(__APPLE__)
inline constexpr TargetSystem hostSystem = TargetSystem::macos;
#else
inline constexpr TargetSystem hostSystem = TargetSystem::linuxGnu;
#endif

// The members of `TargetOs` and `TargetArchitecture`, which platform folders are named after. Only what this bobc can
// build for: a port adds its names (TD2, docs/design.md §13).
inline constexpr const char* targetOsNames[] = {"windows", "linux", "macos", "none"};
inline constexpr const char* targetArchitectureNames[] = {"x64", "arm64"};

// As `--target=` takes it.
inline constexpr const char* targetName(TargetSystem target)
{
    return target == TargetSystem::windows ? "windows" : target == TargetSystem::macos ? "macos" : "linux";
}

inline constexpr const char* targetTriple(TargetSystem target)
{
    return target == TargetSystem::windows ? "x86_64-pc-windows-msvc" : target == TargetSystem::macos ? "arm64-apple-macosx14.4.0" : "x86_64-unknown-linux-gnu";
}

// Whether its processor is x86-64. macOS's is arm64, which has no I/O ports, and other instructions behind `Cpu`.
inline constexpr bool isX64(TargetSystem target)
{
    return target != TargetSystem::macos;
}

// Whether a function with a large frame touches each page of it itself, so that it can't step over the guard page
// below the stack. For Windows, LLVM calls __chkstk instead, unasked. A new target needs one or the other.
inline constexpr bool probesStackInCode(TargetSystem target)
{
    return target != TargetSystem::windows;
}

inline constexpr const char* objectExtension(TargetSystem target)
{
    return target == TargetSystem::windows ? ".obj" : ".o";
}

inline constexpr const char* libraryExtension(TargetSystem target)
{
    return target == TargetSystem::windows ? ".lib" : ".a";
}

// A module's static library: `geometry.lib`, `libgeometry.a`.
inline std::string staticLibraryName(TargetSystem target, const std::string& module)
{
    return (target == TargetSystem::windows ? "" : "lib") + module + libraryExtension(target);
}

// A module or lib as a DLL: `geometry.dll`, `libgeometry.dylib`.
inline std::string sharedLibraryName(TargetSystem target, const std::string& module)
{
    return target == TargetSystem::windows ? module + ".dll" : "lib" + module + (target == TargetSystem::macos ? ".dylib" : ".so");
}

// What an importer of `module` links: on macOS a bob DLL (`dll`, its file's name) itself, elsewhere its import library.
inline std::string linkedLibraryName(TargetSystem target, const std::string& module, const std::string& dll)
{
    return target == TargetSystem::macos && !dll.empty() ? dll : staticLibraryName(target, module);
}

// The system in a `built:` stamp (driver::buildStamp). Only another one than Windows is written.
inline TargetSystem targetOfStamp(std::string_view stamp)
{
    return stamp.find(" target=linux") != std::string_view::npos   ? TargetSystem::linuxGnu
           : stamp.find(" target=macos") != std::string_view::npos ? TargetSystem::macos
                                                                   : TargetSystem::windows;
}

}
