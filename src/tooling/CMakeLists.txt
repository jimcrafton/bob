# bobTooling: the open documents and what the front end says about them, for editors and tools. No LLVM.
add_library(bobTooling STATIC
    workspace.cpp
    classes.cpp
    problems.cpp
)

target_include_directories(bobTooling PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(bobTooling PUBLIC bobSemantic)
