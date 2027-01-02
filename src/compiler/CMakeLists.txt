llvm_map_components_to_libnames(bobLlvmLibs
    core irreader support target mc passes orcjit object
    x86codegen x86asmparser x86desc x86info
)
# Homebrew's LLVM: one shared library with every target in it.
if(LLVM_LINK_LLVM_DYLIB)
    set(bobLlvmLibs LLVM)
endif()

# compilerId(), as src/tooling/CMakeLists.txt does for frontEndId().
include("${PROJECT_SOURCE_DIR}/cmake/compilerId.cmake")
bobCompilerSources(bobCompilerFiles "${PROJECT_SOURCE_DIR}/src" CONFIGURE_DEPENDS)
string(SHA256 bobCompilerList "${bobCompilerFiles}")
list(TRANSFORM bobCompilerFiles PREPEND "${PROJECT_SOURCE_DIR}/src/")
set(bobCompilerIdSource "${CMAKE_CURRENT_BINARY_DIR}/compilerId.cpp")
add_custom_command(OUTPUT "${bobCompilerIdSource}"
    COMMAND "${CMAKE_COMMAND}" "-DSOURCE_ROOT=${PROJECT_SOURCE_DIR}/src" "-DLLVM_VERSION=${LLVM_PACKAGE_VERSION}"
            "-DOUTPUT=${bobCompilerIdSource}" "-DFILE_LIST=${bobCompilerList}" -P "${PROJECT_SOURCE_DIR}/cmake/compilerId.cmake"
    DEPENDS ${bobCompilerFiles} "${PROJECT_SOURCE_DIR}/cmake/compilerId.cmake" "${PROJECT_SOURCE_DIR}/cmake/frontEndId.cmake"
    COMMENT "Hashing bobc's sources"
    VERBATIM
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
    codegen/arm64Workarounds.cpp
    codegen/stackProbes.cpp
    codegen/uniqueArrays.cpp
    compiletime/evaluator.cpp
    driver/driver.cpp
    driver/driverOptions.cpp
    driver/explainGenerics.cpp
    driver/importLibrary.cpp
    driver/linker.cpp
    driver/natvisFile.cpp
    driver/symbolBundle.cpp
    driver/objectEmitter.cpp
    driver/phaseTimes.cpp
    driver/programRecord.cpp
    driver/targetCheck.cpp
    driver/temporaryFile.cpp
    driver/toolchain.cpp
    "${bobCompilerIdSource}"
)

# symbolBundle.cpp writes this script; as string literals here, since MSVC takes 16 KB in one.
set(bobDebugScript "${PROJECT_SOURCE_DIR}/src/shared/bobDebug.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${bobDebugScript}")
file(READ "${bobDebugScript}" bobDebugRest)
set(bobDebugLiterals "")
while(NOT bobDebugRest STREQUAL "")
    string(SUBSTRING "${bobDebugRest}" 0 8000 bobDebugPart)
    string(APPEND bobDebugLiterals "R\"PY(${bobDebugPart})PY\"\n")
    string(LENGTH "${bobDebugPart}" bobDebugPartLength)
    string(SUBSTRING "${bobDebugRest}" ${bobDebugPartLength} -1 bobDebugRest)
endwhile()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/bobDebugScript.inc" CONTENT "@bobDebugLiterals@" @ONLY)
target_include_directories(bobCompiler PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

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

if(BOB_LD_LLD)
    target_compile_definitions(bobCompiler PRIVATE BOB_DEFAULT_ELF_LINKER="${BOB_LD_LLD}")
endif()

if(BOB_LD64_LLD)
    target_compile_definitions(bobCompiler PRIVATE BOB_DEFAULT_MACHO_LINKER="${BOB_LD64_LLD}")
endif()
if(APPLE)
    # The native target is arm64; Windows, Linux and freestanding programs need this one too.
    target_compile_definitions(bobCompiler PRIVATE BOB_LLVM_HAS_X86)
endif()

target_compile_options(bobCompiler PUBLIC ${BOB_WARNING_FLAGS})
if(MSVC)
    # C4702 fires inside inlined LLVM headers (llvm/ADT/bit.h); /external:W0 doesn't cover backend warnings.
    target_compile_options(bobCompiler PRIVATE /wd4702)
endif()
target_link_libraries(bobCompiler PUBLIC bobSemantic bobTooling bobServe bobrtHosted ${bobLlvmLibs})
