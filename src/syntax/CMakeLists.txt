# bobSyntax: source handling, diagnostics, lexer, AST and parser.
# Deliberately has no LLVM dependency so tools (formatters, linters, language
# servers, scripting bindings) can link it on its own.
add_library(bobSyntax STATIC
    source/pathText.cpp
    source/sourceFile.cpp
    diagnostics/diagnostics.cpp
    lexer/token.cpp
    lexer/literals.cpp
    lexer/lexer.cpp
    ast/ast.cpp
    ast/astClone.cpp
    ast/astDump.cpp
    parser/parser.cpp
    lint/lint.cpp
)

target_include_directories(bobSyntax PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# bob/tooling/internalError.h (header only): BOB_INVARIANT, for this library and bobSemantic too.
target_include_directories(bobSyntax PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../tooling/include")
if(MSVC)
    target_compile_options(bobSyntax PUBLIC /W4 /permissive- /utf-8 /Zc:__cplusplus)
else()
    # MSVC has no warning for a brace list that leaves later fields to their defaults.
    target_compile_options(bobSyntax PUBLIC -Wall -Wextra -Wno-missing-field-initializers)
endif()
add_library(bob::syntax ALIAS bobSyntax)
