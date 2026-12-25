# bobServe: `bobc --serve` (docs/serve.md), the front end for editors. No LLVM.
add_library(bobServe STATIC
    json.cpp
    workspace.cpp
    classes.cpp
    server.cpp
)

target_include_directories(bobServe PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(bobServe PUBLIC bobSemantic)
