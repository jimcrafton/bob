# A program linked as bobc links one (driver/linker.cpp, buildElfArguments): bob's _start, libbobrt.a and the
# libc stub, no C start-up files. Its bobMain is C++ here, as bobc isn't part of this project. An ordinary C++
# program runs it and checks what it prints and how it ends.
add_executable(bobRuntimeProgram program.cpp)
target_include_directories(bobRuntimeProgram PRIVATE
    "${bobRuntime}/include" "${bobShared}" "${bobRuntime}/core" "${bobRuntime}/platform"
)
target_compile_options(bobRuntimeProgram PRIVATE
    -fno-exceptions -fno-rtti -fno-stack-protector -fno-threadsafe-statics -fno-builtin-strlen
    -ffunction-sections -fdata-sections
    -Wall -Wextra -Wno-missing-field-initializers -Werror
)
target_link_options(bobRuntimeProgram PRIVATE
    -nostdlib -pie "LINKER:-z,relro,-z,now,-z,noexecstack,--gc-sections,--no-undefined"
)
target_link_libraries(bobRuntimeProgram PRIVATE bobrt bobLibcStub)
# Beside the real libc: found by its name in the system's folders, not in the build's.
set_target_properties(bobRuntimeProgram PROPERTIES SKIP_BUILD_RPATH ON)

# Libraries for it to load, beside it.
foreach(name Plugin PluginNeedsFunction PluginNeedsLibrary Elsewhere)
    add_library(bobTest${name} SHARED plugin.cpp)
    target_compile_options(bobTest${name} PRIVATE -fno-stack-protector -Wall -Wextra -Werror)
    target_link_options(bobTest${name} PRIVATE -nostdlib)
    set_target_properties(bobTest${name} PROPERTIES SKIP_BUILD_RPATH ON)
endforeach()
target_link_libraries(bobTestPlugin PRIVATE c)
target_compile_definitions(bobTestPluginNeedsFunction PRIVATE NEEDS_FUNCTION)
target_compile_definitions(bobTestPluginNeedsLibrary PRIVATE NEEDS_LIBRARY)
target_compile_definitions(bobTestElsewhere PRIVATE ELSEWHERE)
target_link_libraries(bobTestPluginNeedsLibrary PRIVATE bobTestElsewhere)
add_dependencies(bobRuntimeProgram bobTestPlugin bobTestPluginNeedsFunction bobTestPluginNeedsLibrary)

add_executable(bobRuntimeTests runtimeTests.cpp)
target_compile_options(bobRuntimeTests PRIVATE -Wall -Wextra -Werror)
# So that it also runs where glibc is older than the one here (the glibc 2.34 container of tools/check.py).
target_link_options(bobRuntimeTests PRIVATE -static)
add_test(NAME bobRuntimeTests COMMAND bobRuntimeTests $<TARGET_FILE:bobRuntimeProgram>)
