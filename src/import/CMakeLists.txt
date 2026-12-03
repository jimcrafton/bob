# bobImport (design §6.9, docs/bobimport.md): C headers in, a bob module out, over
# libclang from the same LLVM build bob uses. No LLVM C++ libraries: only the C API.
find_library(BOB_LIBCLANG NAMES libclang HINTS "${LLVM_LIBRARY_DIRS}" "${BOB_LLVM_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
find_file(BOB_LIBCLANG_DLL libclang.dll HINTS "${LLVM_TOOLS_BINARY_DIR}" "${BOB_LLVM_ROOT}/bin" NO_DEFAULT_PATH REQUIRED)

add_library(bobImport STATIC
    import/importManifest.cpp
    import/importNames.cpp
    import/headerImporter.cpp
    import/metadataImporter.cpp
)
target_include_directories(bobImport PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# microsoft/winmd (MIT, header-only) reads Windows.Win32.winmd for the metadata front end.
target_include_directories(bobImport SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS} "${PROJECT_SOURCE_DIR}/3rdparty/winmd")
target_compile_options(bobImport PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus)
target_link_libraries(bobImport PUBLIC bobSyntax "${BOB_LIBCLANG}")

# libclang.dll next to bobimport.exe and bobTests.exe.
add_custom_target(bobLibclangDll ALL
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${BOB_LIBCLANG_DLL}" "${BOB_OUTPUT_DIR}/libclang.dll"
    COMMENT "Copying libclang.dll"
)
add_dependencies(bobImport bobLibclangDll)
