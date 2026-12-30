#-------------------------------------------------------------------------------
# The CARDLANG partitions, built by TF-M as out-of-tree partitions (TFM_EXTRA_PARTITION_PATHS): CARDLANG itself, with
# the VM, its HAL and the storage journal, and CARDLANG_FLASH, which owns the journal's flash region (flash/).
#
# CARDLANG_TFM_IMAGES names the applets' images (.clvm, from `clc build`), separated by semicolons.
# CARDLANG_TFM_BOOT_SESSIONS names those of them, by file name without the extension, whose sessions the secure side runs.
#-------------------------------------------------------------------------------

cmake_minimum_required(VERSION 3.21)

get_filename_component(CARDLANG_VM ${CMAKE_CURRENT_SOURCE_DIR}/../../../vm/c ABSOLUTE)
get_filename_component(CARDLANG_JOURNAL ${CMAKE_CURRENT_SOURCE_DIR}/../../journal ABSOLUTE)
include(${CARDLANG_VM}/sources.cmake)
include(${CARDLANG_JOURNAL}/sources.cmake)
set(CARDLANG_GENERATED ${CMAKE_BINARY_DIR}/generated/partitions/cardlang)
set(CARDLANG_TFM_IMAGES "" CACHE STRING "The applets' images built into the CARDLANG partition, separated by ;")
set(CARDLANG_TFM_BOOT_SESSIONS "" CACHE STRING "The applets whose sessions start with the device, separated by ;")
option(CARDLANG_TFM_TEST "A build for the test harness, with calls that a product must not have" OFF)
option(CARDLANG_TFM_DEMO "Calls that show the journal and cut the power at a commit, which a product must not have" OFF)
option(CARDLANG_TFM_OVERWRITE "The journal's region acts as overwrite memory, as RRAM and MRAM (flash/)" OFF)
set(CARDLANG_TFM_FLASH_OFFSET "" CACHE STRING "Where the journal's region starts in the flash, if not after the platform's areas")
if(CARDLANG_TFM_DEMO AND CARDLANG_TFM_TEST)
    message(FATAL_ERROR "CARDLANG_TFM_DEMO and CARDLANG_TFM_TEST can't be on together: each has its own power cut")
endif()

# The nRF54L15-DK: less RAM for the secure side, but for a test build, from a region_defs.h that comes before the
# platform's. TF-M adds the platform's targets after these partitions, so the calls wait for the end of TF-M's
# configuration. The linker script gets the platform's header from platform_region_defs, and the C code from platform_s:
# both must have ours, or the code that protects the RAM and the linker disagree about whose it is. build.sh checks it.
if(TFM_PLATFORM MATCHES "nrf54l15dk_nrf54l15_cpuapp")
    # The path is expanded now: a deferred call expands its arguments only when it runs, in TF-M's own folder.
    get_filename_component(CARDLANG_REGION_DEFS ${CMAKE_CURRENT_SOURCE_DIR}/../upstream/nrf54l15dk/include ABSOLUTE)
    cmake_language(EVAL CODE "cmake_language(DEFER DIRECTORY [[${CMAKE_SOURCE_DIR}]] CALL target_include_directories
        platform_region_defs BEFORE INTERFACE [[${CARDLANG_REGION_DEFS}]])")
    cmake_language(EVAL CODE "cmake_language(DEFER DIRECTORY [[${CMAKE_SOURCE_DIR}]] CALL target_include_directories
        platform_s BEFORE PUBLIC [[${CARDLANG_REGION_DEFS}]])")
    if(CARDLANG_TFM_TEST)
        cmake_language(EVAL CODE "cmake_language(DEFER DIRECTORY [[${CMAKE_SOURCE_DIR}]] CALL target_compile_definitions
            platform_region_defs INTERFACE CARDLANG_TFM_TEST_BUILD)")
        cmake_language(EVAL CODE "cmake_language(DEFER DIRECTORY [[${CMAKE_SOURCE_DIR}]] CALL target_compile_definitions
            platform_s PUBLIC CARDLANG_TFM_TEST_BUILD)")
    endif()
endif()

include(${CMAKE_CURRENT_SOURCE_DIR}/applets.cmake)
cardlang_applet_table(${CARDLANG_GENERATED})

add_library(tfm_app_rot_partition_cardlang STATIC)
add_dependencies(tfm_app_rot_partition_cardlang manifest_tool)

target_sources(tfm_app_rot_partition_cardlang
    PRIVATE
        cardlang_partition.c
        ${CARDLANG_GENERATED}/cardlang_applets.c
        ../hal/tfm_store.c
        ../hal/tfm_storage.c
        ../hal/tfm_keys.c
        ../hal/tfm_crypto.c
        ../hal/tfm_operations.c
        ../hal/tfm_random.c
        ${CARDLANG_VM_SOURCES}
        ${CARDLANG_JOURNAL_SOURCES}
        $<$<BOOL:${CARDLANG_TFM_TEST}>:${CARDLANG_VM}/test/hal_check.c>
        $<$<BOOL:${CARDLANG_TFM_DEMO}>:journal_calls.c>
        $<$<BOOL:${CARDLANG_TFM_DEMO}>:${CARDLANG_JOURNAL}/journal_view.c>
        ${CARDLANG_GENERATED}/auto_generated/intermedia_cardlang_partition.c
)

target_sources(tfm_partitions
    INTERFACE
        ${CARDLANG_GENERATED}/auto_generated/load_info_cardlang_partition.c
)

target_include_directories(tfm_app_rot_partition_cardlang
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/../include
        ${CMAKE_CURRENT_SOURCE_DIR}/../hal
        ${CARDLANG_VM}/include
        ${CARDLANG_JOURNAL}
        ${CARDLANG_VM}/test
        ${CARDLANG_GENERATED}
)

# A test build has the test hooks of the HAL (cl_hal_test.h), the test calls of the service (cardlang_tfm.h) and the
# test-only catalog (V-33).
# The operation context (HAL-27) holds a PSA hash or MAC operation, which on TF-M is a handle.
target_compile_definitions(tfm_app_rot_partition_cardlang
    PRIVATE
        $<$<BOOL:${CARDLANG_TFM_TEST}>:CL_TFM_TEST_HOOKS>
        $<$<BOOL:${CARDLANG_TFM_DEMO}>:CL_TFM_DEMO>
        $<$<BOOL:${CARDLANG_TFM_TEST}>:CL_TEST_CATALOG=1>
        CL_HAL_OP_CTX_SIZE=32u
)

target_include_directories(tfm_partitions
    INTERFACE
        ${CARDLANG_GENERATED}
)

target_link_libraries(tfm_app_rot_partition_cardlang
    PRIVATE
        tfm_sprt
        platform_s
        psa_crypto_config
)

target_link_libraries(tfm_spm
    PRIVATE
        tfm_app_rot_partition_cardlang
)

target_link_libraries(tfm_partitions
    INTERFACE
        tfm_app_rot_partition_cardlang
)

add_subdirectory(flash)
