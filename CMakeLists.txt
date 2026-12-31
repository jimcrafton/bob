cmake_minimum_required(VERSION 3.30)

if(POLICY CMP0184)
    cmake_policy(SET CMP0184 NEW)
endif()

# For tools that link bob::tooling (docs/tooling.md): no LLVM, nothing downloaded, and usable with add_subdirectory.
option(BOB_TOOLING_ONLY "Build only bobSyntax, bobSemantic and bobTooling (no LLVM)" OFF)

if(BOB_TOOLING_ONLY)
    set(bobLanguages CXX)
elseif(CMAKE_HOST_APPLE)
    set(bobLanguages C CXX ASM)
else()
    set(bobLanguages C CXX ASM_MASM)
endif()
project(bob VERSION 0.1.0 LANGUAGES ${bobLanguages})

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(BOB_OUTPUT_DIR "${PROJECT_BINARY_DIR}/bin")
# A tool that builds only the libraries decides itself where its files go.
if(PROJECT_IS_TOP_LEVEL OR NOT BOB_TOOLING_ONLY)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${BOB_OUTPUT_DIR}")
    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${BOB_OUTPUT_DIR}")
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${BOB_OUTPUT_DIR}")
endif()

if(BOB_TOOLING_ONLY)
    add_subdirectory(src/syntax)
    add_subdirectory(src/semantic)
    add_subdirectory(src/tooling)
    option(BOB_BUILD_TESTS "Build the bobToolingTests GoogleTest executable" ${PROJECT_IS_TOP_LEVEL})
    if(BOB_BUILD_TESTS)
        add_subdirectory(tests)
    endif()
    return()
endif()

# The compiler builds with MSVC on Windows x64, and with clang on macOS arm64 (docs/bob-proposal-macos-port.md); the
# tooling libraries above also build with GCC or Clang elsewhere (docs/building.md).
if(APPLE AND CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "arm64")
    set(BOB_WARNING_FLAGS -Wall -Wextra -Wno-missing-field-initializers)
elseif(MSVC)
    set(BOB_WARNING_FLAGS /W4 /permissive- /utf-8 /Zc:__cplusplus)
else()
    message(FATAL_ERROR "bob currently builds with MSVC (cl) on Windows x64 and clang on macOS arm64; BOB_TOOLING_ONLY=ON builds the tooling libraries elsewhere")
endif()

set(BOB_LLVM_ROOT "" CACHE PATH "Root of an LLVM install that contains lib/cmake/llvm (debug LLVM for Debug builds)")
# A machine's own LLVM location comes from the environment and wins over the presets (docs/building.md).
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(bobLlvmRootVariable BOB_LLVM_DEBUG_ROOT)
else()
    set(bobLlvmRootVariable BOB_LLVM_ROOT)
endif()
if(DEFINED ENV{${bobLlvmRootVariable}} AND NOT "$ENV{${bobLlvmRootVariable}}" STREQUAL "")
    file(TO_CMAKE_PATH "$ENV{${bobLlvmRootVariable}}" bobLlvmRootFromEnvironment)
    set(BOB_LLVM_ROOT "${bobLlvmRootFromEnvironment}" CACHE PATH "Root of an LLVM install that contains lib/cmake/llvm (debug LLVM for Debug builds)" FORCE)
    message(STATUS "bob: LLVM root from environment variable ${bobLlvmRootVariable}")
endif()
if(NOT EXISTS "${BOB_LLVM_ROOT}/lib/cmake/llvm/LLVMConfig.cmake")
    message(FATAL_ERROR "bob: no LLVM at BOB_LLVM_ROOT='${BOB_LLVM_ROOT}'. Set the environment "
        "variable ${bobLlvmRootVariable} to this machine's ${CMAKE_BUILD_TYPE} LLVM root (the folder "
        "holding lib/cmake/llvm), then configure again (docs/building.md).")
endif()
if(DEFINED LLVM_DIR AND NOT LLVM_DIR STREQUAL "${BOB_LLVM_ROOT}/lib/cmake/llvm")
    unset(LLVM_DIR CACHE)
endif()
find_package(LLVM CONFIG REQUIRED HINTS "${BOB_LLVM_ROOT}/lib/cmake/llvm" NO_DEFAULT_PATH)
message(STATUS "bob: using LLVM ${LLVM_PACKAGE_VERSION} from ${LLVM_DIR}")
if(MSVC)
    include(cmake/checkLlvmAbi.cmake)
endif()

find_program(BOB_LLVM_DLLTOOL llvm-dlltool HINTS "${LLVM_TOOLS_BINARY_DIR}" "C:/Program Files/LLVM/bin")
find_program(BOB_LLD_LINK lld-link HINTS "${LLVM_TOOLS_BINARY_DIR}" "C:/Program Files/LLVM/bin")
# The same program under another name, for --target=linux.
find_program(BOB_LD_LLD ld.lld HINTS "${LLVM_TOOLS_BINARY_DIR}" "C:/Program Files/LLVM/bin")
# And for --target=macos, which only a Mac builds the runtime for.
if(APPLE)
    find_program(BOB_LD64_LLD ld64.lld HINTS "${LLVM_TOOLS_BINARY_DIR}")
    if(NOT BOB_LD64_LLD)
        message(WARNING "bob: ld64.lld not found (brew install lld); bobc will need --linker=<path>")
    endif()
elseif(NOT BOB_LLD_LINK)
    message(WARNING "bob: lld-link not found; bobc will need --linker=<path>")
endif()

# Microsoft's Win32 metadata for bobimport's `metadata` front end (docs/bobimport.md),
# fetched from NuGet once: Windows.Win32.winmd, not tracked.
set(BOB_WIN32_METADATA_VERSION "71.0.45-preview")
set(BOB_WIN32_METADATA_SHA256 "c26f8ac7190dcd5599d074b534c5e2c1860cca84e107a63090ac22aceb7ad556")   # of the .nupkg: changes with the version
set(BOB_WIN32_METADATA "${PROJECT_SOURCE_DIR}/3rdparty/win32metadata/Windows.Win32.winmd" CACHE FILEPATH "Windows.Win32.winmd (NuGet Microsoft.Windows.SDK.Win32Metadata)")
if(WIN32)
    set(bobFetchDefault ON)
else()
    set(bobFetchDefault OFF)
endif()
option(BOB_FETCH_WIN32_METADATA "Download Windows.Win32.winmd when it isn't there" ${bobFetchDefault})
if(NOT EXISTS "${BOB_WIN32_METADATA}" AND BOB_FETCH_WIN32_METADATA)
    set(bobMetadataPackage "${PROJECT_BINARY_DIR}/win32metadata.nupkg")
    message(STATUS "bob: downloading Microsoft.Windows.SDK.Win32Metadata ${BOB_WIN32_METADATA_VERSION}")
    file(DOWNLOAD "https://www.nuget.org/api/v2/package/Microsoft.Windows.SDK.Win32Metadata/${BOB_WIN32_METADATA_VERSION}"
         "${bobMetadataPackage}" STATUS bobMetadataStatus)
    list(GET bobMetadataStatus 0 bobMetadataCode)
    # Not DOWNLOAD's EXPECTED_HASH, which also stops configuring when there's no network.
    if(bobMetadataCode EQUAL 0)
        file(SHA256 "${bobMetadataPackage}" bobMetadataHash)
        if(NOT bobMetadataHash STREQUAL BOB_WIN32_METADATA_SHA256)
            file(REMOVE "${bobMetadataPackage}")
            message(FATAL_ERROR "bob: the downloaded Win32 metadata isn't the expected package (SHA-256 ${bobMetadataHash}, not ${BOB_WIN32_METADATA_SHA256}). "
                "Configure again, or with -DBOB_FETCH_WIN32_METADATA=OFF to go without it.")
        endif()
        set(bobMetadataDir "${PROJECT_BINARY_DIR}/win32metadata")
        file(ARCHIVE_EXTRACT INPUT "${bobMetadataPackage}" DESTINATION "${bobMetadataDir}" PATTERNS "Windows.Win32.winmd" "sdk_license.txt")
        get_filename_component(bobMetadataTarget "${BOB_WIN32_METADATA}" DIRECTORY)
        file(COPY "${bobMetadataDir}/Windows.Win32.winmd" "${bobMetadataDir}/sdk_license.txt" DESTINATION "${bobMetadataTarget}")
    else()
        message(WARNING "bob: couldn't download the Win32 metadata (${bobMetadataStatus}); the metadata import tests will skip")
    endif()
endif()

add_subdirectory(src/runtime)
add_subdirectory(src/syntax)
add_subdirectory(src/semantic)
add_subdirectory(src/tooling)
add_subdirectory(src/serve)
add_subdirectory(src/compiler)
add_subdirectory(src/import)
add_subdirectory(src/tools/bobc)
add_subdirectory(src/tools/bobimport)

# The Python bindings (docs/python.md): built against the bundled Python in
# 3rdparty/python (python-build-standalone 3.13 x64, not tracked; as in curvy), and
# skipped when it isn't there.
set(BOB_PYTHON_DIR "${PROJECT_SOURCE_DIR}/3rdparty/python" CACHE PATH "Python 3.13 x64 with include/ and libs/ (python-build-standalone)")
if(EXISTS "${BOB_PYTHON_DIR}/include/Python.h")
    set(bobPythonDefault ON)
else()
    set(bobPythonDefault OFF)
endif()
option(BOB_BUILD_PYTHON "Build the 'bob' Python module (bob.pyd)" ${bobPythonDefault})
if(BOB_BUILD_PYTHON)
    add_subdirectory(src/python)
endif()

# They use Windows' own functions; bobTests on macOS is MX-06.
if(WIN32)
    set(bobTestsDefault ON)
else()
    set(bobTestsDefault OFF)
endif()
option(BOB_BUILD_BENCHMARKS "Build bobBench and the C++ counterparts in bench/" ${bobTestsDefault})
if(BOB_BUILD_BENCHMARKS)
    add_subdirectory(bench)
endif()

option(BOB_BUILD_TESTS "Build the bobTests and bobToolingTests GoogleTest executables" ${bobTestsDefault})
if(BOB_BUILD_TESTS)
    add_subdirectory(tests)
endif()
