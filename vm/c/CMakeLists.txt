# The CardLang VM in portable C11, built with any C11 compiler CMake finds, warning-free. From the repository root:
#   cmake -S vm/c -B vm/c/build
#   cmake --build vm/c/build
# The harness loads build/lib/cvm.dll, cvm.so or cvm.dylib; CARDLANG_CVM_BUILD names another build tree.
cmake_minimum_required(VERSION 3.25)
project(cardlang_vm VERSION 1.0 LANGUAGES C)

# An optimised build by default, where the generator builds one configuration (a multi-config generator, such as
# Visual Studio's, takes --config at build time).
if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "The build type" FORCE)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Warnings are errors on both compilers (coding rules).
function(cardlang_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
endfunction()

# Mbed TLS, the host HAL's crypto backend: the 3.6 LTS release archive, downloaded once into CARDLANG_DOWNLOADS (the
# build tree's downloads/ folder by default; build trees and CI caches can share one) and checked against the SHA-256
# the release publishes.
set(CARDLANG_DOWNLOADS "${CMAKE_BINARY_DIR}/downloads" CACHE PATH "Where the Mbed TLS archive is downloaded")
include(FetchContent)
set(MBEDTLS_VERSION 3.6.8)
set(MBEDTLS_SHA256 bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b)
set(MBEDTLS_ARCHIVE ${CARDLANG_DOWNLOADS}/mbedtls-${MBEDTLS_VERSION}.tar.bz2)
file(DOWNLOAD
    https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-${MBEDTLS_VERSION}/mbedtls-${MBEDTLS_VERSION}.tar.bz2
    ${MBEDTLS_ARCHIVE} EXPECTED_HASH SHA256=${MBEDTLS_SHA256} TLS_VERIFY ON)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(GEN_FILES OFF CACHE BOOL "" FORCE)
set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "" FORCE)
set(DISABLE_PACKAGE_CONFIG_AND_INSTALL ON CACHE BOOL "" FORCE)
FetchContent_Declare(mbedtls URL ${MBEDTLS_ARCHIVE} URL_HASH SHA256=${MBEDTLS_SHA256} EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(mbedtls)

# The host's operation context (HAL-27): a PSA hash or MAC operation with Mbed TLS's default configuration, 416
# bytes on 64-bit hosts. host_operations.c checks that it fits.
set(CARDLANG_HOST_OP_CTX_SIZE 416)

# The VM: loader, interpreter and native library. No dynamic allocation, no global state (vm/c/README.md).
# This build includes the test-only catalog (V-33).
add_library(cardlang_vm STATIC
    src/vm.c src/image.c src/interpreter.c src/memory.c
    src/natives.c src/natives_keys.c src/natives_one_shot.c src/natives_multi_part.c src/natives_codecs.c
    src/native_views.c src/identifiers.c src/byte_source.c src/cbor.c src/tlv.c src/utf8.c src/header_check.c)
target_include_directories(cardlang_vm PUBLIC include)
target_compile_definitions(cardlang_vm PUBLIC CL_HAL_OP_CTX_SIZE=${CARDLANG_HOST_OP_CTX_SIZE}u PRIVATE CL_TEST_CATALOG=1)
cardlang_warnings(cardlang_vm)

# The storage journal (vm/journal.md): atomic updates, transactions and recovery on raw flash. No heap, no global state.
add_library(cardlang_journal STATIC
    journal/cl_journal.c
    journal/journal_checkpoint.c
    journal/journal_flash.c
    journal/journal_index.c
    journal/journal_layout.c
    journal/journal_log.c
    journal/journal_record.c
    journal/journal_recovery.c
    journal/journal_replay.c)
target_include_directories(cardlang_journal PUBLIC journal)
cardlang_warnings(cardlang_journal)

# The host HAL for tests: storage in RAM or in the journal, keys, crypto through Mbed TLS, and the test hooks.
add_library(cardlang_hal_host STATIC
    hal-host/host_storage.c hal-host/host_keys.c hal-host/host_crypto.c hal-host/host_operations.c hal-host/host_random.c)
target_include_directories(cardlang_hal_host PUBLIC include hal-host)
target_compile_definitions(cardlang_hal_host PUBLIC CL_HAL_OP_CTX_SIZE=${CARDLANG_HOST_OP_CTX_SIZE}u)
target_link_libraries(cardlang_hal_host PUBLIC mbedcrypto cardlang_journal)
cardlang_warnings(cardlang_hal_host)

# The shared library the harness drives through cffi: cvm.dll, cvm.so or cvm.dylib, always in the build tree's lib/
# folder. The generator expression keeps multi-config generators from adding a Debug/ or Release/ folder.
add_library(cvm SHARED test/cvm.c)
target_link_libraries(cvm PRIVATE cardlang_vm cardlang_hal_host cardlang_journal)
set_target_properties(cvm PROPERTIES PREFIX ""
    RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/lib>"
    LIBRARY_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/lib>")
cardlang_warnings(cvm)

# The HAL check on the host HAL (test/hal_check.h): its report, to compare with another HAL's.
add_executable(hal_check test/hal_check_host.c test/hal_check.c)
target_include_directories(hal_check PRIVATE test)
target_link_libraries(hal_check PRIVATE cardlang_hal_host)
set_target_properties(hal_check PROPERTIES RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/bin>")
cardlang_warnings(hal_check)
