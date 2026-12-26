llvm_map_components_to_libnames(bobLlvmLibs
    core irreader support target mc passes orcjit object
    x86codegen x86asmparser x86desc x86info
)

add_library(bobCompiler STATIC
    codegen/codeGenerator.cpp
    codegen/codegenContainers.cpp
    codegen/codegenValues.cpp
    codegen/codegenTuples.cpp
    codegen/codegenCompileTime.cpp
    codegen/codegenClosures.cpp
    codegen/codegenReflection.cpp
    codegen/codegenPointers.cpp
    codegen/codegenHardware.cpp
    codegen/codegenVectors.cpp
    codegen/codegenIo.cpp
    codegen/codegenFailures.cpp
    codegen/codegenTasks.cpp
    codegen/codegenLocks.cpp
    codegen/codegenExtern.cpp
    codegen/codegenAggregates.cpp
    codegen/codegenContracts.cpp
    codegen/codegenDebug.cpp
    codegen/codegenDebugTypes.cpp
    codegen/debugInfo.cpp
    codegen/natvis.cpp
    compiletime/evaluator.cpp
    driver/driver.cpp
    driver/driverOptions.cpp
    driver/importLibrary.cpp
    driver/linker.cpp
    driver/natvisFile.cpp
    driver/objectEmitter.cpp
    driver/toolchain.cpp
)

target_include_directories(bobCompiler PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${PROJECT_SOURCE_DIR}/src/shared"
)
# problems.h, for --diagnostics=json.
target_include_directories(bobCompiler PRIVATE "${PROJECT_SOURCE_DIR}/src/tooling")
target_include_directories(bobCompiler SYSTEM PUBLIC ${LLVM_INCLUDE_DIRS})

separate_arguments(bobLlvmDefinitions NATIVE_COMMAND "${LLVM_DEFINITIONS}")
target_compile_definitions(bobCompiler PUBLIC ${bobLlvmDefinitions})
if(BOB_LLD_LINK)
    target_compile_definitions(bobCompiler PRIVATE BOB_DEFAULT_LINKER="${BOB_LLD_LINK}")
endif()

target_compile_options(bobCompiler PUBLIC /W4 /permissive- /utf-8 /Zc:__cplusplus)
# C4702 fires inside inlined LLVM headers (llvm/ADT/bit.h); /external:W0 doesn't cover backend warnings.
target_compile_options(bobCompiler PRIVATE /wd4702)
target_link_libraries(bobCompiler PUBLIC bobSemantic bobTooling bobServe bobrtHosted ${bobLlvmLibs})
