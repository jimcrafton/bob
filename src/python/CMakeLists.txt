# The `bob` Python module (bob.pyd, docs/python.md): pybind11 bindings over the query
# API (src/semantic/query.h). Only bobSyntax and bobSemantic, no LLVM.

# Without these pybind11 picks whatever Python it finds first (the system one)
# instead of the bundled one.
set(PYBIND11_FINDPYTHON ON)
set(Python_ROOT_DIR ${BOB_PYTHON_DIR})
set(Python_FIND_STRATEGY LOCATION)
set(Python_FIND_REGISTRY NEVER)
set(Python_FIND_VIRTUALENV ONLY)
add_subdirectory(${PROJECT_SOURCE_DIR}/3rdparty/pybind11 ${CMAKE_BINARY_DIR}/pybind11)

pybind11_add_module(bobPython MODULE NO_EXTRAS bobModule.cpp)
target_link_libraries(bobPython PRIVATE bobSemantic)
target_compile_options(bobPython PRIVATE /W4 /permissive- /utf-8)
target_compile_definitions(bobPython PRIVATE BOB_PYTHON_VERSION="${PROJECT_VERSION}")
set_target_properties(bobPython PROPERTIES OUTPUT_NAME bob)

# For the tests: the interpreter that matches the module.
set(BOB_PYTHON_EXECUTABLE ${Python_EXECUTABLE} PARENT_SCOPE)
