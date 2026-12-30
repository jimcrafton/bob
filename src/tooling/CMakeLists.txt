# bobTooling: the open documents and what the front end says about them, for editors and tools. No LLVM.
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/frontEndId.cmake")
cmake_path(SET bobSourceRoot NORMALIZE "${CMAKE_CURRENT_SOURCE_DIR}/..")
bobFrontEndSources(bobFrontEndFiles "${bobSourceRoot}" CONFIGURE_DEPENDS)
string(SHA256 bobFrontEndList "${bobFrontEndFiles}")
list(TRANSFORM bobFrontEndFiles PREPEND "${bobSourceRoot}/")
set(bobVersionSource "${CMAKE_CURRENT_BINARY_DIR}/version.cpp")
set(bobVersionScript "${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/frontEndId.cmake")
# FILE_LIST only makes the command differ when a file is removed, which no dependency shows.
add_custom_command(OUTPUT "${bobVersionSource}"
    COMMAND "${CMAKE_COMMAND}" "-DSOURCE_ROOT=${bobSourceRoot}" "-DVERSION=${PROJECT_VERSION}" "-DOUTPUT=${bobVersionSource}"
            "-DFILE_LIST=${bobFrontEndList}" -P "${bobVersionScript}"
    DEPENDS ${bobFrontEndFiles} "${bobVersionScript}"
    COMMENT "Hashing bob's front end sources"
    VERBATIM
)

add_library(bobTooling STATIC
    workspace.cpp
    classes.cpp
    problems.cpp
    references.cpp
    rename.cpp
    repair.cpp
    semanticTokens.cpp
    uses.cpp
    "${bobVersionSource}"
)

# A tool sees only include/bob/tooling (C++17): the front end's own folders hold names like types.h and query.h.
target_include_directories(bobTooling PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(bobTooling PRIVATE bobSemantic)
add_library(bob::tooling ALIAS bobTooling)
