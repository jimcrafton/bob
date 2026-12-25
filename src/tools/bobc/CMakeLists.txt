add_executable(bobc main.cpp)
target_link_libraries(bobc PRIVATE bobCompiler bobServe)
# The stack docs/tooling.md asks of the front end's callers.
target_link_options(bobc PRIVATE /STACK:8388608)
add_dependencies(bobc bobrt bobrtFreestanding bobImportLibs)
