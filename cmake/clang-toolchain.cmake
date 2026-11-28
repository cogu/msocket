# Clang toolchain file with automatic version detection (C and C++).
# Searches for clang-22 / clang++-22, clang-21 / clang++-21, and unversioned clang / clang++ in order.
# Pass -DMSOCKET_CLANG_VERSION=<major> (for example: 21 or 22) to pin a specific version.

set(MSOCKET_CLANG_VERSION "" CACHE STRING "Pin a specific Clang major version (for example: 21 or 22); leave empty to auto-detect")

if(NOT DEFINED CMAKE_C_COMPILER OR CMAKE_C_COMPILER STREQUAL "")
    if(MSOCKET_CLANG_VERSION)
        set(_msocket_clang_c_candidates "clang-${MSOCKET_CLANG_VERSION}")
    else()
        set(_msocket_clang_c_candidates clang-22 clang-21 clang)
    endif()

    find_program(_msocket_clang_c_compiler NAMES ${_msocket_clang_c_candidates})
    if(NOT _msocket_clang_c_compiler)
        if(MSOCKET_CLANG_VERSION)
            message(FATAL_ERROR "Requested compiler 'clang-${MSOCKET_CLANG_VERSION}' was not found in PATH.")
        else()
            message(FATAL_ERROR "No suitable Clang C compiler found in PATH (searched: ${_msocket_clang_c_candidates}).")
        endif()
    endif()

    set(CMAKE_C_COMPILER "${_msocket_clang_c_compiler}" CACHE FILEPATH "C compiler" FORCE)
endif()

if(NOT DEFINED CMAKE_CXX_COMPILER OR CMAKE_CXX_COMPILER STREQUAL "")
    if(MSOCKET_CLANG_VERSION)
        set(_msocket_clang_cxx_candidates "clang++-${MSOCKET_CLANG_VERSION}")
    else()
        set(_msocket_clang_cxx_candidates clang++-22 clang++-21 clang++)
    endif()

    find_program(_msocket_clang_cxx_compiler NAMES ${_msocket_clang_cxx_candidates})
    if(NOT _msocket_clang_cxx_compiler)
        if(MSOCKET_CLANG_VERSION)
            message(FATAL_ERROR "Requested compiler 'clang++-${MSOCKET_CLANG_VERSION}' was not found in PATH.")
        else()
            message(FATAL_ERROR "No suitable Clang C++ compiler found in PATH (searched: ${_msocket_clang_cxx_candidates}).")
        endif()
    endif()

    set(CMAKE_CXX_COMPILER "${_msocket_clang_cxx_compiler}" CACHE FILEPATH "C++ compiler" FORCE)
endif()
