cmake_minimum_required(VERSION 3.20)
if(POLICY CMP0026)
  cmake_policy(SET CMP0026 NEW)
endif()
# URL downloads (curl, nlohmann_json) give their extracted files the time of
# extraction, so a changed URL rebuilds them. Without this, CMake 3.24 and newer
# warn that CMP0135 is unset for every URL-based FetchContent_Declare.
if(POLICY CMP0135)
  cmake_policy(SET CMP0135 NEW)
endif()
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
project(ZeroBounce VERSION 4.2.1 LANGUAGES CXX)

# True when this is the top-level project, false when another project pulls the
# SDK in with FetchContent or add_subdirectory. PROJECT_IS_TOP_LEVEL needs CMake
# 3.21. The declared minimum is 3.20; CI tests 3.20.2, the oldest 3.20 on PyPI,
# so compare the directories there.
if(DEFINED PROJECT_IS_TOP_LEVEL)
  set(ZEROBOUNCE_IS_TOP_LEVEL ${PROJECT_IS_TOP_LEVEL})
elseif(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  set(ZEROBOUNCE_IS_TOP_LEVEL ON)
else()
  set(ZEROBOUNCE_IS_TOP_LEVEL OFF)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

include(FetchContent)

# libcurl. cpr 1.11.2 fetches curl 8.10.1 itself; a FetchContent name keeps its
# first declaration, so declaring curl here, before cpr, makes cpr build this
# release instead, with cpr's TLS backend and CA bundle settings. It is not used
# with -DCPR_USE_SYSTEM_CURL=ON.
FetchContent_Declare(
    curl
    URL https://github.com/curl/curl/releases/download/curl-8_24_0/curl-8.24.0.tar.xz
    URL_HASH SHA256=fc2186817a3966cc99567da5d7284bcd5ed0538d654a634f666ebeeeebe4b174
)
# Since curl 8.13, CURL_USE_LIBPSL=ON (its default) fails the configure when
# libpsl is not installed. libpsl only checks cookie domains, and curl 8.10.1
# used it only when it happened to be found. -DCURL_USE_LIBPSL=ON requires it.
set(CURL_USE_LIBPSL OFF CACHE BOOL "Build the bundled libcurl with libpsl")
# HTTP and HTTPS only. curl 8.23 dropped the HTTP_ONLY option that cpr 1.11.2
# sets, so the other protocols are turned off here.
foreach(_zb_curl_protocol DICT FILE FTP GOPHER IMAP IPFS LDAP LDAPS MQTT POP3 RTSP SMTP
        TELNET TFTP WEBSOCKETS)
    set(CURL_DISABLE_${_zb_curl_protocol} ON CACHE BOOL "Disable ${_zb_curl_protocol} in the bundled libcurl")
endforeach()
# No optional libraries picked up from the build machine, so the bundled libcurl
# is the same everywhere: these are only used if found, and the SDK needs none.
foreach(_zb_curl_dependency CURL_USE_LIBSSH2 CURL_USE_LIBSSH CURL_USE_GSSAPI USE_NGHTTP2 USE_LIBIDN2)
    set(${_zb_curl_dependency} OFF CACHE BOOL "Set OFF for the bundled libcurl by ZeroBounce")
endforeach()
# zlib too: the SDK never asks for compressed responses. Left at curl's AUTO,
# the macOS build linked the system /usr/lib/libz while Linux, without zlib
# headers, built without it (and cpr fetched zlib-ng for it).
set(CURL_ZLIB OFF CACHE STRING "Build the bundled libcurl with zlib (AUTO, ON or OFF)")
set(CURL_BROTLI OFF CACHE STRING "Build the bundled libcurl with brotli (AUTO, ON or OFF)")
set(CURL_ZSTD OFF CACHE STRING "Build the bundled libcurl with zstd (AUTO, ON or OFF)")
# curl 8.15 removed Secure Transport, the TLS backend cpr 1.11.2 picks on macOS.
# The bundled curl uses OpenSSL there instead (Linux already does; Windows keeps
# Schannel).
if(APPLE AND NOT CPR_USE_SYSTEM_CURL AND NOT CPR_FORCE_OPENSSL_BACKEND
        AND NOT CPR_FORCE_MBEDTLS_BACKEND)
    set(CPR_FORCE_OPENSSL_BACKEND ON)
endif()
# Certificates are still checked against the macOS trust store (keychain),
# through Apple SecTrust, rather than only an OpenSSL CA bundle. A default rather
# than FORCE, so -DUSE_APPLE_SECTRUST=OFF still works.
if(APPLE AND NOT CPR_USE_SYSTEM_CURL)
    set(USE_APPLE_SECTRUST ON CACHE BOOL "Use Apple OS-native certificate verification")
endif()

# Download and build libcpr. GIT_TAG is the commit tag 1.11.2 points to
# (git ls-remote https://github.com/libcpr/cpr.git refs/tags/1.11.2), so a moved
# tag cannot change what is built.
# cpr stays at 1.11.2: 1.15.1 needs CMake 3.24 and the project supports 3.20, and it
# builds libpsl with meson unless CPR_CURL_USE_LIBPSL is turned off. 1.14.2 works with
# CMake 3.20 and that option off, but adds fields to cpr::Response, which the public
# request handler API returns, so it waits for a minor version.
FetchContent_Declare(
    cpr
    GIT_REPOSITORY https://github.com/libcpr/cpr.git
    GIT_TAG dd967cb48ea6bcbad9f1da5ada0db8ac0d532c06 # 1.11.2
)
# Download and build nlohmann_json. The hash is the SHA-256 the v3.12.0
# release notes publish for json.tar.xz.
FetchContent_Declare(
    nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
    URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
)

# libcurl must not use signals: with the default timeout handling it can call
# alarm()/SIGALRM from a thread, which is unsafe in a multi-threaded program.
set(CPR_CURL_NOSIGNAL ON CACHE BOOL "Disable use of signals in libcurl" FORCE)

FetchContent_MakeAvailable(cpr nlohmann_json)

# src/*.cpp includes ZBCaseFold.cpp, which includes the generated
# ZBCaseFoldTable.inc (tools/gen_casefold.py).
file(GLOB_RECURSE SOURCES "src/*.cpp")
add_library(${PROJECT_NAME} SHARED ${SOURCES})
# The shared library's file name carries the project version, and SOVERSION is the
# major version, so a release that changes the major version changes the ABI name.
set_target_properties(${PROJECT_NAME} PROPERTIES
    VERSION ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR})
target_include_directories(${PROJECT_NAME} PUBLIC include)
# The library builds as C++20 (CMAKE_CXX_STANDARD above); code that includes
# its headers needs C++17, which this passes on to every target linking it.
target_compile_features(${PROJECT_NAME} PUBLIC cxx_std_17)

target_link_libraries(${PROJECT_NAME} PUBLIC cpr::cpr nlohmann_json::nlohmann_json)

# -DZB_SANITIZE=ON builds the SDK and its tests (not curl or the other fetched
# dependencies, whose configure steps break with sanitizer flags) with
# AddressSanitizer and UndefinedBehaviorSanitizer.
option(ZB_SANITIZE "Build the SDK and tests with ASan and UBSan" OFF)
if(ZB_SANITIZE AND NOT MSVC)
    target_compile_options(${PROJECT_NAME} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(${PROJECT_NAME} PUBLIC -fsanitize=address,undefined)
endif()

# googletest and the unit tests are only for building this repository. A project
# that pulls the SDK in gets the library, not googletest or the ZeroBounceTests
# target. GIT_TAG is the commit tag v1.18.0 points to
# (git ls-remote https://github.com/google/googletest.git refs/tags/v1.18.0).
if(ZEROBOUNCE_IS_TOP_LEVEL)
    set(INSTALL_GTEST OFF CACHE BOOL "Install googletest with the SDK")
    FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG 063de7e9578f82b369302001269680b4b1553359 # v1.18.0
    )
    FetchContent_MakeAvailable(googletest)

    enable_testing()
    add_executable(ZeroBounceTests test/ZeroBounceTest.cpp test/OfflineApiTest.cpp test/OfflineWarmupTest.cpp
        test/TransportTest.cpp)
    target_compile_definitions(ZeroBounceTests PRIVATE ZB_OFFLINE_CURRENT=1
        ZB_PUBLIC_HEADER="${CMAKE_CURRENT_SOURCE_DIR}/include/ZeroBounce/ZeroBounce.h"
        ZB_STRICT_JSON_CORPUS="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures/strict-json-corpus.tsv"
        ZB_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src")
    # What cpr itself was compiled with: add_definitions in its directory.
    get_directory_property(ZB_CPR_DEFINITIONS DIRECTORY ${cpr_SOURCE_DIR} COMPILE_DEFINITIONS)
    if("CPR_CURL_NOSIGNAL" IN_LIST ZB_CPR_DEFINITIONS)
        target_compile_definitions(ZeroBounceTests PRIVATE ZB_CPR_BUILT_WITH_NOSIGNAL=1)
    endif()
    target_link_libraries(ZeroBounceTests PRIVATE ${PROJECT_NAME} gtest gtest_main)
    if(ZB_SANITIZE AND NOT MSVC)
        target_compile_options(ZeroBounceTests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    endif()
    include(GoogleTest)
    gtest_add_tests(TARGET ZeroBounceTests)
endif()

# The live API suite is its own executable and is off by default, so a normal
# build and CI never compile it and ctest never runs it. Build it with
# -DZEROBOUNCE_BUILD_LIVE_TESTS=ON and run it by hand with keys in the
# environment.
option(ZEROBOUNCE_BUILD_LIVE_TESTS "Build the opt-in live API suite" OFF)
if(ZEROBOUNCE_BUILD_LIVE_TESTS)
    add_executable(ZeroBounceLiveApi live/live_api.cpp)
    target_link_libraries(ZeroBounceLiveApi PRIVATE ${PROJECT_NAME})
endif()
