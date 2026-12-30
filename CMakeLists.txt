# SPDX-License-Identifier: GPL-2.0-only
#/*
# * Digital Voice Modem - CMake Build System
# * GPLv2 Open Source. Use is subject to license terms.
# * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
# *
# *  Copyright (C) 2022,2024,2025 Bryan Biedenkapp, N2PLL
# *  Copyright (C) 2022 Natalie Moore
# *
# */
cmake_minimum_required(VERSION 3.16.0)
set(CMAKE_EXPORT_COMPILE_COMMANDS on) 

option(ENABLE_TESTS "Enable compilation of test suite" off)
message(CHECK_START "Enable compilation of test suite")
if (ENABLE_TESTS)
    message(CHECK_PASS "yes")
else ()
    message(CHECK_PASS "no")
endif (ENABLE_TESTS)

option(SHARED_LIBS "Build dvmcommon and vocoder as shared libraries" off)
message(CHECK_START "Build dvmcommon and vocoder as shared libraries")
if (SHARED_LIBS)
    message(CHECK_PASS "yes")
else ()
    message(CHECK_PASS "no")
endif (SHARED_LIBS)

option(ENABLE_TUI_SUPPORT "Enable TUI support" on)
message(CHECK_START "Enable TUI support")
if (ENABLE_TUI_SUPPORT)
    message(CHECK_PASS "yes")
else ()
    message(CHECK_PASS "no")
endif (ENABLE_TUI_SUPPORT)

option(DISABLE_WEBSOCKETS "Disable WebSocket support" off)
if (DISABLE_WEBSOCKETS)
    message(CHECK_START "Disable WebSocket support - enabled")
    add_definitions(-DNO_WEBSOCKETS)
endif (DISABLE_WEBSOCKETS)

# Cross-compile options
option(CROSS_COMPILE_ARM "Cross-compile for 32-bit ARM" off)
option(CROSS_COMPILE_AARCH64 "Cross-compile for 64-bit ARM" off)

option(COMPILE_WIN32 "Compile for Win32" off)

set(ENABLE_LIBDW_SUPPORT ON)
option(ENABLE_BACKWARD "Enable support for backtraces" ON)

if (COMPILE_WIN32)
    set(ARCH amd64)
    set(CMAKE_SYSTEM_PROCESSOR amd64)
    message(CHECK_START "Detect Host Architecture - ${ARCH}")

    # No TUI for this
    set(ENABLE_TUI_SUPPORT OFF)
    message(CHECK_START "Enable TUI support - no; for simplicity WIN32 does not support TUI.")

    # Automatically use vcpkg if VCPKG_ROOT is set in the environment
    if(NOT DEFINED CMAKE_TOOLCHAIN_FILE AND NOT Z_VCPKG_TOOLCHAIN_LOADED)
        if(DEFINED ENV{VCPKG_ROOT})
            set(CMAKE_TOOLCHAIN_FILE "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake" CACHE STRING "vcpkg toolchain file")
        endif()
    endif()
else()
    set(CMAKE_C_COMPILER /usr/bin/gcc CACHE STRING "C compiler")
    set(CMAKE_CXX_COMPILER /usr/bin/g++ CACHE STRING "C++ compiler")

    # detect and set architecture
    set(ARCH amd64)

    if (CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64")
        set(ARCH amd64)
        set(CMAKE_SYSTEM_PROCESSOR amd64)
        set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE amd64)
    else()
        if (CMAKE_SYSTEM_PROCESSOR MATCHES "")
            execute_process(COMMAND uname -m OUTPUT_VARIABLE CMAKE_SYSTEM_PROCESSOR)
            string(REGEX REPLACE "\n$" "" CMAKE_SYSTEM_PROCESSOR "${CMAKE_SYSTEM_PROCESSOR}")
            set(ARCH ${CMAKE_SYSTEM_PROCESSOR})
        else()
            set(ARCH ${CMAKE_SYSTEM_PROCESSOR})
        endif (CMAKE_SYSTEM_PROCESSOR MATCHES "")
    endif (CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64")
    message(CHECK_START "Detect Host Architecture - ${ARCH}")

    set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE amd64)
endif (COMPILE_WIN32)

if (CROSS_COMPILE_ARM)
    set(CMAKE_CROSSCOMPILING TRUE)
    set(ARCH armhf CACHE STRING "Architecture" FORCE)
    set(CMAKE_SYSTEM_PROCESSOR armhf CACHE STRING "System Processor" FORCE)
    set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE armhf CACHE STRING "Package Architecture" FORCE)
    message(CHECK_START "Target Architecture - ${ARCH}")

    set(CMAKE_C_COMPILER /usr/bin/arm-linux-gnueabihf-gcc CACHE STRING "C compiler" FORCE)
    set(CMAKE_CXX_COMPILER /usr/bin/arm-linux-gnueabihf-g++ CACHE STRING "C++ compiler" FORCE)

    set(OPENSSL_ROOT_DIR /usr/lib/arm-linux-gnueabihf)
    set(CMAKE_INCLUDE_PATH /usr/arm-linux-gnueabihf/include)
    set(CMAKE_LIBRARY_PATH /usr/arm-linux-gnueabihf/lib)

    message(CHECK_START "Cross compiling for 32-bit ARM - ${CMAKE_C_COMPILER}")
endif (CROSS_COMPILE_ARM)
if (CROSS_COMPILE_AARCH64)
    set(CMAKE_CROSSCOMPILING TRUE)
    set(ARCH aarch64 CACHE STRING "Architecture" FORCE)
    set(CMAKE_SYSTEM_PROCESSOR aarch64 CACHE STRING "System Processor" FORCE)
    set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE aarch64 CACHE STRING "Package Architecture" FORCE)
    message(CHECK_START "Target Architecture - ${ARCH}")

    set(CMAKE_C_COMPILER /usr/bin/aarch64-linux-gnu-gcc CACHE STRING "C compiler" FORCE)
    set(CMAKE_CXX_COMPILER /usr/bin/aarch64-linux-gnu-g++ CACHE STRING "C++ compiler" FORCE)

    set(OPENSSL_ROOT_DIR /usr/lib/aarch64-linux-gnu)
    set(CMAKE_INCLUDE_PATH /usr/aarch64-linux-gnu/include)
    set(CMAKE_LIBRARY_PATH /usr/aarch64-linux-gnu/lib)
    message(CHECK_START "Cross compiling for 64-bit ARM - ${CMAKE_C_COMPILER}")
endif (CROSS_COMPILE_AARCH64)

# search for programs in the build host directories
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)

# for libraries and headers in the target directories
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)

# Standard CMake options
set(THREADS_PREFER_PTHREAD_FLAG ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY .)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "RelWithDebInfo" CACHE STRING "Choose the type of build, options are: Debug Release RelWithDebInfo MinSizeRel." FORCE)
endif(NOT CMAKE_BUILD_TYPE)
message(CHECK_START "Build Type is ${CMAKE_BUILD_TYPE}")
if (CMAKE_BUILD_TYPE MATCHES Debug)
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -g -O0 -Wall -Wno-unused-but-set-variable -Wno-unused-variable")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -g -O0 -Wall -Wno-overloaded-virtual -Wno-unused-but-set-variable -Wno-unused-variable -std=c++14")
    set(CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE} -g -O0 -Wall -Wno-unused-but-set-variable -Wno-unused-variable")
    set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -g -O0 -Wall -Wno-overloaded-virtual -Wno-unused-but-set-variable -Wno-unused-variable -std=c++14")
elseif(CMAKE_BUILD_TYPE MATCHES Release)
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -g -O3 -Wall -Wno-unused-but-set-variable -Wno-unused-variable -s")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -g -O3 -Wall -Wno-overloaded-virtual -Wno-unused-but-set-variable -Wno-unused-variable -std=c++14 -s")
    set(CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE} -g -O3 -Wall -Wno-unused-but-set-variable -Wno-unused-variable -s")
    set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -g -O3 -Wall -Wno-overloaded-virtual -Wno-unused-but-set-variable -Wno-unused-variable -std=c++14 -s")
else()
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -g -O3 -Wall -Wno-unused-but-set-variable -Wno-unused-variable")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -g -O3 -Wall -Wno-overloaded-virtual -Wno-unused-but-set-variable -Wno-unused-variable -std=c++14")
    set(CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE} -g -O3 -Wall -Wno-unused-but-set-variable -Wno-unused-variable")
    set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -g -O3 -Wall -Wno-overloaded-virtual -Wno-unused-but-set-variable -Wno-unused-variable -std=c++14")
endif()
if (CROSS_COMPILE_ARM)
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wno-psabi")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wno-psabi")
    set(CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE} -Wno-psabi")
    set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -Wno-psabi")
endif (CROSS_COMPILE_ARM)
if (COMPILE_WIN32)
    set(CMAKE_C_FLAGS "/EHsc /D_WIN32 /D_DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR")
    set(CMAKE_CXX_FLAGS "/EHsc /D_WIN32 /D_DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR")
    set(CMAKE_C_FLAGS_RELEASE "/EHsc /D_WIN32 /D_DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR")
    set(CMAKE_CXX_FLAGS_RELEASE "/EHsc /D_WIN32 /D_DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR")
else()
    message(STATUS "GCC version ${CMAKE_CXX_COMPILER_VERSION}")
endif (COMPILE_WIN32)

set(CMAKE_INSTALL_PREFIX "/usr/local")

project(dvm)

#
# Library Inclusions
#
# ASIO
if (NOT ASIO_INCLUDED)
    option(WITH_ASIO "Manually specify the location for the ASIO library" off)
    if (WITH_ASIO)
        set(ASIO_INCLUDE_DIR ${WITH_ASIO}/include)
        message(CHECK_START "With ASIO: ${ASIO_INCLUDE_DIR}")
    else()
        message("-- Cloning ASIO")
        include(FetchContent)
        FetchContent_Declare(
            ASIO
            GIT_REPOSITORY https://github.com/chriskohlhoff/asio.git
            GIT_TAG 7609450f71434bdc9fbd9491a9505b423c2a8496 # asio-1-28-2
        )
        FetchContent_MakeAvailable(ASIO)
        set(ASIO_INCLUDE_DIR ${CMAKE_CURRENT_BINARY_DIR}/_deps/asio-src/asio/include)
        set(ASIO_INCLUDED 1)
    endif (WITH_ASIO)
endif (NOT ASIO_INCLUDED)

# WebSocket++
if (NOT DISABLE_WEBSOCKETS)
    if (NOT WEBSOCKETPP_INCLUDED)
        message("-- Cloning WebSocket++")
        include(FetchContent)
        FetchContent_Declare(
            WEBSOCKETPP
            GIT_REPOSITORY https://github.com/zaphoyd/websocketpp.git
            GIT_TAG 4dfe1be74e684acca19ac1cf96cce0df9eac2a2d # 0.8.2 with modified CMake version
        )
        FetchContent_MakeAvailable(WEBSOCKETPP)
        set(WEBSOCKETPP_INCLUDED 1)
    endif (NOT WEBSOCKETPP_INCLUDED)
endif (NOT DISABLE_WEBSOCKETS)

# elfutils (libdw-dev)
if (ENABLE_BACKWARD)
    if (ENABLE_LIBDW_SUPPORT)
        find_path(LIBDW_INCLUDE_DIR NAMES elfutils/libdw.h elfutils/libdwfl.h HINTS /usr /usr/local PATH_SUFFIXES include)

        include(FindPackageHandleStandardArgs)
        find_package_handle_standard_args(Libdw DEFAULT_MSG LIBDW_INCLUDE_DIR)

        if (LIBDW_FOUND)
            message("-- libdw (libdw-dev) found, detailed backtrace support enabled")
            add_definitions(-DBACKWARD_HAS_DW=1)
            set(LIBDW_LIBRARY "dw")
        else()
            message("-- libdw (libdw-dev) not found, simple backtrace only")
            add_definitions(-DBACKWARD_HAS_DW=0 -DBACKWARD_HAS_BACKTRACE_SYMBOL=1)
            set(LIBDW_INCLUDE_DIR "")
            set(LIBDW_LIBRARY "")
        endif (LIBDW_FOUND)

        mark_as_advanced(LIBDW_INCLUDE_DIR LIBDW_LIBRARY)
    else()
        message("-- libdw (libdw-dev) disabled, simple backtrace only")
        add_definitions(-DBACKWARD_HAS_DW=0 -DBACKWARD_HAS_BACKTRACE_SYMBOL=1)
        set(LIBDW_INCLUDE_DIR "")
        set(LIBDW_LIBRARY "")
    endif (ENABLE_LIBDW_SUPPORT)
else()
    message("-- backtrace has been disabled per user request. Here be dragons!")
    add_definitions(-DBACKWARD_HAS_BACKTRACE_SYMBOL=0 -DBACKWARD_SYSTEM_UNKNOWN=1)
endif (ENABLE_BACKWARD)

# FinalCut
if (ENABLE_TUI_SUPPORT AND NOT FC_INCLUDED)
    message("-- Cloning finalcut")
    include(FetchContent)
    FetchContent_Declare(
        FINALCUT
        GIT_REPOSITORY https://github.com/gatekeep/finalcut-cmake.git
    )
    set(FC_INCLUDED 1)
    set(F_COMPILE_STATIC 1)
    FetchContent_MakeAvailable(FINALCUT)
    set(FINALCUT_INCLUDE_DIR ${CMAKE_CURRENT_BINARY_DIR}/_deps/finalcut-src/src)
endif (ENABLE_TUI_SUPPORT AND NOT FC_INCLUDED)

#
# Set GIT_VER compiler directive
#
set(GIT_VER "")
set(GIT_VER_HASH "")
execute_process(COMMAND git describe --abbrev=8 --dirty --always WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR} OUTPUT_VARIABLE GIT_VER OUTPUT_STRIP_TRAILING_WHITESPACE)
execute_process(COMMAND git describe --abbrev=8 --always WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR} OUTPUT_VARIABLE GIT_VER_HASH OUTPUT_STRIP_TRAILING_WHITESPACE)

add_definitions(-D__GIT_VER__="${GIT_VER}")
add_definitions(-D__GIT_VER_HASH__="${GIT_VER_HASH}")

include(src/CMakeLists.txt)
include(tools/CMakeLists.txt)

if (ENABLE_TESTS)
    include(CTest)
    enable_testing()

    include(tests/CMakeLists.txt)
    set(CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")
    Include(FetchContent)
    
    FetchContent_Declare(
      Catch2
      GIT_REPOSITORY https://github.com/catchorg/Catch2.git
      GIT_TAG        v3.0.1 # or a later release
    )
    
    FetchContent_MakeAvailable(Catch2)
    list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)
    include(Catch)

    find_package(Threads REQUIRED)
    
    # add ASIO
    target_include_directories(asio::asio INTERFACE ${ASIO_INCLUDE_DIR})
    target_compile_definitions(asio::asio INTERFACE "ASIO_STANDALONE")
    target_link_libraries(asio::asio INTERFACE Threads::Threads)
    
    set(dvmfnetest_SRC ${dvmfne_SRC})
    list(FILTER dvmfnetest_SRC EXCLUDE REGEX "/FNEMain\\.cpp$")
    list(FILTER dvmfnetest_SRC EXCLUDE REGEX "/ActivityLog\\.cpp$")
    list(FILTER dvmfnetest_SRC EXCLUDE REGEX "/HostFNE\\.cpp$")
    add_executable(dvmtests ${common_INCLUDE} ${dvmhost_SRC} ${dvmfnetest_SRC} ${dvmtests_SRC} src/remote/RESTClient.cpp src/patch/mmdvm/P25Network.cpp)
    target_compile_definitions(dvmtests PUBLIC -DCATCH2_TEST_COMPILATION)
    target_link_libraries(dvmtests PRIVATE Catch2::Catch2WithMain common vocoder ${OPENSSL_LIBRARIES} asio::asio Threads::Threads util)
    target_include_directories(dvmtests PRIVATE ${OPENSSL_INCLUDE_DIR} src src/host src/fne tests src/patch)
    if (SHARED_LIBS AND NOT COMPILE_WIN32)
        set_target_properties(dvmtests PROPERTIES
            BUILD_RPATH_USE_ORIGIN TRUE
            BUILD_RPATH "$ORIGIN;/opt/dvm/bin;/opt/dvm/lib;/usr/local/bin;/usr/local/lib;/usr/bin"
            INSTALL_RPATH "$ORIGIN;/opt/dvm/bin;/opt/dvm/lib;/usr/local/bin;/usr/local/lib;/usr/bin")
    endif ()
    catch_discover_tests(dvmtests)
endif (ENABLE_TESTS)

#
# Installation, packaging, and firmware helper targets.
# Keep these includes in order: legacy installation also uses packaging paths.
# Included modules share this directory's source/build paths and target scope.
#
include(cmake/InstallTargets.cmake)
include(cmake/StripTarget.cmake)
include(cmake/PackagingTargets.cmake)
include(cmake/LegacyInstallTargets.cmake)
include(cmake/FNEManagementTarget.cmake)
include(cmake/FirmwareTargets.cmake)
