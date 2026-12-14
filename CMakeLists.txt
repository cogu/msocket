cmake_minimum_required(VERSION 3.28)

project(msocket LANGUAGES C CXX VERSION 2.1.2)

set(CMAKE_DISABLE_IN_SOURCE_BUILD ON)
set(CMAKE_DISABLE_SOURCE_CHANGES ON)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_OPTIMIZE_DEPENDENCIES ON)

if(MSVC)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
    add_compile_options(/W4)
    option(ENABLE_MSVC_ANALYZE "Enable MSVC static code analysis (/analyze)" OFF)
    if(ENABLE_MSVC_ANALYZE)
        add_compile_options(/analyze)
    endif()
else()
    add_compile_options(-Wall -Wextra)
endif()

if(CMAKE_PROJECT_NAME STREQUAL PROJECT_NAME)
    if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
        set(CMAKE_BUILD_TYPE "Debug" CACHE STRING "Choose the type of build." FORCE)
        set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS "Debug" "Release" "RelWithDebInfo" "MinSizeRel")
    endif()

    option(UNIT_TEST "Unit Test Build" OFF)
    option(MSOCKET_ENABLE_CLANG_TIDY "Enable clang-tidy static analysis" OFF)
endif()

if(CMAKE_PROJECT_NAME STREQUAL PROJECT_NAME AND MSOCKET_ENABLE_CLANG_TIDY AND NOT CMAKE_C_CLANG_TIDY)
    set(_msocket_tidy_candidates)
    if(MSOCKET_CLANG_VERSION)
        list(APPEND _msocket_tidy_candidates "clang-tidy-${MSOCKET_CLANG_VERSION}")
    else()
        if(CMAKE_C_COMPILER_ID MATCHES "Clang" AND CMAKE_C_COMPILER_VERSION MATCHES "^([0-9]+)")
            list(APPEND _msocket_tidy_candidates "clang-tidy-${CMAKE_MATCH_1}")
        endif()
        list(APPEND _msocket_tidy_candidates clang-tidy-22 clang-tidy-21 clang-tidy)
        list(REMOVE_DUPLICATES _msocket_tidy_candidates)
    endif()

    find_program(MSOCKET_CLANG_TIDY_EXECUTABLE NAMES ${_msocket_tidy_candidates})
    if(NOT MSOCKET_CLANG_TIDY_EXECUTABLE)
        message(FATAL_ERROR "MSOCKET_ENABLE_CLANG_TIDY is ON, but no matching clang-tidy executable was found (searched: ${_msocket_tidy_candidates}).")
    endif()

    message(STATUS "Using clang-tidy: ${MSOCKET_CLANG_TIDY_EXECUTABLE}")
    set(CMAKE_C_CLANG_TIDY "${MSOCKET_CLANG_TIDY_EXECUTABLE}")
    if(NOT CMAKE_CXX_CLANG_TIDY)
        set(CMAKE_CXX_CLANG_TIDY "${MSOCKET_CLANG_TIDY_EXECUTABLE}")
    endif()
endif()

set(MSOCKET_SANITIZERS "" CACHE STRING "Comma-separated sanitizers to enable (for example: address,undefined or thread)")
set_property(CACHE MSOCKET_SANITIZERS PROPERTY STRINGS "" "address" "address,undefined" "thread")

if(MSOCKET_SANITIZERS)
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        add_compile_options(-fsanitize=${MSOCKET_SANITIZERS} -fno-omit-frame-pointer)
        add_link_options(-fsanitize=${MSOCKET_SANITIZERS})
    else()
        message(FATAL_ERROR "MSOCKET_SANITIZERS is only supported with GCC or Clang")
    endif()
endif()

### Dependency: adt
if(NOT TARGET adt)
    set(ADT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../adt" CACHE PATH "Path to adt repository")
    if(EXISTS "${ADT_DIR}/CMakeLists.txt")
        add_subdirectory("${ADT_DIR}" "${CMAKE_BINARY_DIR}/adt" EXCLUDE_FROM_ALL)
    else()
        find_package(adt REQUIRED)
    endif()
endif()

### Library: msocket
set(MSOCKET_HEADERS
    ${CMAKE_CURRENT_SOURCE_DIR}/include/msocket.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/msocket_error.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/msocket_server.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/msocket_tls.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/testsocket.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/testsocket_spy.h
)

set(MSOCKET_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/source/msocket_common.c
    ${CMAKE_CURRENT_SOURCE_DIR}/source/msocket_error.c
    ${CMAKE_CURRENT_SOURCE_DIR}/source/msocket_server.c
    ${CMAKE_CURRENT_SOURCE_DIR}/source/testsocket.c
    ${CMAKE_CURRENT_SOURCE_DIR}/source/testsocket_spy.c
)

if(WIN32)
    list(APPEND MSOCKET_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/source/msocket_windows.c)
    set(PLATFORM_LIBS ws2_32)
else()
    list(APPEND MSOCKET_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/source/msocket_posix.c)
    find_package(Threads REQUIRED)
    set(PLATFORM_LIBS Threads::Threads)
endif()

add_library(msocket ${MSOCKET_SOURCES} ${MSOCKET_HEADERS})
target_link_libraries(msocket PUBLIC adt ${PLATFORM_LIBS})
target_include_directories(msocket
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/source
)

### TLS Support (Mbed TLS, optional)
option(MSOCKET_ENABLE_TLS "Enable TLS support using Mbed TLS" ON)

if(MSOCKET_ENABLE_TLS)
    if(NOT TARGET mbedtls)
        set(MBEDTLS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../mbedtls" CACHE PATH "Path to mbedtls repository")
        if(EXISTS "${MBEDTLS_DIR}/CMakeLists.txt")
            set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
            set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
            set(_msocket_saved_c_clang_tidy "${CMAKE_C_CLANG_TIDY}")
            set(_msocket_saved_cxx_clang_tidy "${CMAKE_CXX_CLANG_TIDY}")
            set(CMAKE_C_CLANG_TIDY "")
            set(CMAKE_CXX_CLANG_TIDY "")
            add_subdirectory("${MBEDTLS_DIR}" "${CMAKE_BINARY_DIR}/mbedtls" EXCLUDE_FROM_ALL SYSTEM)
            set(CMAKE_C_CLANG_TIDY "${_msocket_saved_c_clang_tidy}")
            set(CMAKE_CXX_CLANG_TIDY "${_msocket_saved_cxx_clang_tidy}")
        else()
            find_package(MbedTLS QUIET)
        endif()
    endif()

    if(TARGET mbedtls OR MbedTLS_FOUND)
        set(MSOCKET_HAVE_TLS TRUE)
    endif()

    if(MSOCKET_HAVE_TLS)
        target_compile_definitions(msocket PUBLIC MSOCKET_ENABLE_TLS)
        target_sources(msocket PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/source/msocket_tls.c
            ${CMAKE_CURRENT_SOURCE_DIR}/source/msocket_tls_internal.h
        )
        list(APPEND MSOCKET_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/source/msocket_tls.c)
        list(APPEND MSOCKET_HEADERS ${CMAKE_CURRENT_SOURCE_DIR}/source/msocket_tls_internal.h)
        if(TARGET mbedtls)
            target_link_libraries(msocket PUBLIC mbedtls mbedx509 mbedcrypto)
        else()
            target_link_libraries(msocket PUBLIC ${MBEDTLS_LIBRARIES})
            target_include_directories(msocket SYSTEM PUBLIC ${MBEDTLS_INCLUDE_DIRS})
        endif()
    else()
        message(STATUS "Mbed TLS not found; building msocket without TLS support")
    endif()
endif()

get_directory_property(has_parent PARENT_DIRECTORY)
if(has_parent)
    set(MSOCKET_HEADERS ${MSOCKET_HEADERS} PARENT_SCOPE)
    set(MSOCKET_SOURCES ${MSOCKET_SOURCES} PARENT_SCOPE)
endif()

### Library: msocket_adapter (C++)
set(MSOCKET_ADAPTER_HEADERS
    include/msocket_adapter.h
)
set(MSOCKET_ADAPTER_SOURCES
    source/msocket_adapter.cpp
)

add_library(msocket_adapter ${MSOCKET_ADAPTER_SOURCES} ${MSOCKET_ADAPTER_HEADERS})
target_link_libraries(msocket_adapter PUBLIC msocket)
target_include_directories(msocket_adapter
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/source
)

### Tests
if(CMAKE_PROJECT_NAME STREQUAL PROJECT_NAME)
    find_program(PYTEST_EXECUTABLE
        NAMES pytest pytest.exe
        HINTS
            "${CMAKE_CURRENT_SOURCE_DIR}/.venv/bin"
            "${CMAKE_CURRENT_SOURCE_DIR}/.venv/Scripts"
            "$ENV{VIRTUAL_ENV}/bin"
            "$ENV{VIRTUAL_ENV}/Scripts"
    )
    if(PYTEST_EXECUTABLE)
        message(STATUS "Found pytest: ${PYTEST_EXECUTABLE}")
    endif()

    if(UNIT_TEST)
        target_compile_definitions(msocket PUBLIC MSOCKET_UNIT_TEST)
        enable_testing()
        add_subdirectory(tests)
    endif()

    ### Examples
    option(BUILD_EXAMPLES "Build example programs" OFF)
    if(BUILD_EXAMPLES)
        add_subdirectory(examples)
    endif()
endif()

