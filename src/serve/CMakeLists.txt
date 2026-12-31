# bobServe: `bobc --serve` (docs/serve.md), the JSON protocol around bobTooling. No LLVM.
add_library(bobServe STATIC
    json.cpp
    server.cpp
)

target_include_directories(bobServe PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(bobServe PRIVATE ${BOB_WARNING_FLAGS})
target_link_libraries(bobServe PUBLIC bobTooling)
