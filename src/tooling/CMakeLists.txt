# bobTooling: the open documents and what the front end says about them, for editors and tools. No LLVM.
add_library(bobTooling STATIC
    workspace.cpp
    classes.cpp
    problems.cpp
    repair.cpp
)

# A tool sees only include/bob/tooling (C++17): the front end's own folders hold names like types.h and query.h.
target_include_directories(bobTooling PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(bobTooling PRIVATE bobSemantic)
add_library(bob::tooling ALIAS bobTooling)
