# bobSemantic: name resolution, types and checking. Like bobSyntax it has no
# LLVM dependency, so tools (language servers, linters) can use the semantic
# model too.
add_library(bobSemantic STATIC
    types.cpp
    semanticModel.cpp
    builtinMessages.cpp
    analyzer.cpp
    analyzerCore.cpp
    analyzerTypes.cpp
    analyzerContainers.cpp
    analyzerReflection.cpp
    analyzerPointers.cpp
    analyzerHardware.cpp
    analyzerVectors.cpp
    analyzerIo.cpp
    analyzerTarget.cpp
    analyzerDecided.cpp
    analyzerTasks.cpp
    analyzerThreadLocals.cpp
    analyzerExecutors.cpp
    analyzerLocks.cpp
    analyzerExtensions.cpp
    analyzerGenericExtensions.cpp
    analyzerGenerics.cpp
    analyzerRequirements.cpp
    analyzerTypeConstants.cpp
    analyzerPlaces.cpp
    analyzerConstruction.cpp
    analyzerEscape.cpp
    analyzerEffects.cpp
    analyzerTuples.cpp
    analyzerFailures.cpp
    analyzerContracts.cpp
    analyzerCompileTime.cpp
    analyzerModules.cpp
    analyzerNarrowing.cpp
    analyzerClassCase.cpp
    analyzerConstantTraps.cpp
    analyzerUnused.cpp
    analyzerKeptBlocks.cpp
    moduleSearch.cpp
    interfaceChanges.cpp
    interfaceSelection.cpp
    versionCompare.cpp
    interfaceWriter.cpp
    cHeaderWriter.cpp
    layout.cpp
    ranges.cpp
    explainDispatch.cpp
    query.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/coreSource.cpp"
)

cmake_path(SET bobCore NORMALIZE "${CMAKE_CURRENT_SOURCE_DIR}/../core")
set(bobEmbedCore "${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/embedCore.cmake")
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/coreSource.cpp"
    COMMAND "${CMAKE_COMMAND}" "-DSCALAR=${bobCore}/scalar.bob" "-DCONTAINERS=${bobCore}/containers.bob"
            "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/coreSource.cpp" -P "${bobEmbedCore}"
    DEPENDS "${bobCore}/scalar.bob" "${bobCore}/containers.bob" "${bobEmbedCore}"
    COMMENT "Embedding bob's core"
    VERBATIM
)

target_include_directories(bobSemantic PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# abi.h: the IoError/FileMode member lists shared with the runtime; target.h, which analyzer.h includes (headers only).
target_include_directories(bobSemantic PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../shared")
target_link_libraries(bobSemantic PUBLIC bobSyntax)
add_library(bob::semantic ALIAS bobSemantic)
