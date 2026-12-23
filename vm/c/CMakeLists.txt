# The CardLang VM as a library, for a port to add with add_subdirectory(), as ports/host/ does: the loader, the
# interpreter and the native library. No dynamic allocation, no global state (vm/c/README.md).
#
# The port sets CARDLANG_OP_CTX_SIZE, the size of its HAL's operation context in bytes (HAL-27), and, for tests,
# CARDLANG_TEST_CATALOG, which adds the test-only catalog (V-33).
include(sources.cmake)
include(warnings.cmake)

if(NOT CARDLANG_OP_CTX_SIZE)
    message(FATAL_ERROR "CARDLANG_OP_CTX_SIZE must give the size of the HAL's operation context")
endif()

add_library(cardlang_vm STATIC ${CARDLANG_VM_SOURCES})
target_include_directories(cardlang_vm PUBLIC include)
target_compile_definitions(cardlang_vm
    PUBLIC CL_HAL_OP_CTX_SIZE=${CARDLANG_OP_CTX_SIZE}u
    PRIVATE $<$<BOOL:${CARDLANG_TEST_CATALOG}>:CL_TEST_CATALOG=1>)
cardlang_warnings(cardlang_vm)
