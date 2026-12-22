add_executable(bobc main.cpp)
target_link_libraries(bobc PRIVATE bobCompiler bobServe)
add_dependencies(bobc bobrt bobrtFreestanding bobImportLibs)
