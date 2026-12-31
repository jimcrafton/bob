# As ../../linux/tests, whose sources these are: a program linked from libbobrt.a and the stub alone, without the
# SDK's libraries, and an ordinary C++ program that runs it.
set(bobTestSources "${bobRuntime}/linux/tests")

add_executable(bobRuntimeProgram "${bobTestSources}/program.cpp")
target_include_directories(bobRuntimeProgram PRIVATE
    "${bobRuntime}/include" "${bobShared}" "${bobRuntime}/core" "${bobRuntime}/platform"
)
target_compile_options(bobRuntimeProgram PRIVATE
    -fno-exceptions -fno-rtti -fno-stack-protector -fno-threadsafe-statics -fno-builtin-strlen
    -Wall -Wextra -Wno-missing-field-initializers -Werror
)
target_link_options(bobRuntimeProgram PRIVATE -nostdlib "LINKER:-dead_strip")
# testSystem.tbd: what the test itself asks the system.
target_link_libraries(bobRuntimeProgram PRIVATE bobrt "${bobSystemStub}" "${CMAKE_CURRENT_SOURCE_DIR}/testSystem.tbd")
set_property(TARGET bobRuntimeProgram APPEND PROPERTY LINK_DEPENDS "${bobSystemStub}" "${CMAKE_CURRENT_SOURCE_DIR}/testSystem.tbd")

# Libraries for it to load, beside it.
foreach(name Plugin PluginNeedsFunction PluginNeedsLibrary Elsewhere)
    add_library(bobTest${name} SHARED "${bobTestSources}/plugin.cpp")
    target_compile_options(bobTest${name} PRIVATE -fno-stack-protector -Wall -Wextra -Werror)
endforeach()
target_compile_definitions(bobTestPluginNeedsFunction PRIVATE NEEDS_FUNCTION)
target_link_options(bobTestPluginNeedsFunction PRIVATE "LINKER:-undefined,dynamic_lookup")
target_compile_definitions(bobTestPluginNeedsLibrary PRIVATE NEEDS_LIBRARY)
target_compile_definitions(bobTestElsewhere PRIVATE ELSEWHERE)
# Where a program that needs it looks, and it isn't.
set_target_properties(bobTestElsewhere PROPERTIES BUILD_WITH_INSTALL_NAME_DIR ON INSTALL_NAME_DIR "/nowhere")
target_link_libraries(bobTestPluginNeedsLibrary PRIVATE bobTestElsewhere)
add_dependencies(bobRuntimeProgram bobTestPlugin bobTestPluginNeedsFunction bobTestPluginNeedsLibrary)

add_executable(bobRuntimeTests "${bobTestSources}/runtimeTests.cpp")
target_compile_options(bobRuntimeTests PRIVATE -Wall -Wextra -Werror)
add_test(NAME bobRuntimeTests COMMAND bobRuntimeTests $<TARGET_FILE:bobRuntimeProgram>)
