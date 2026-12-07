#-------------------------------------------------------------------------------
# The CARDLANG partitions, built by TF-M as out-of-tree partitions (TFM_EXTRA_PARTITION_PATHS): CARDLANG itself, with
# the VM, its HAL and the storage journal, and CARDLANG_FLASH, which owns the journal's flash region (flash/).
#
# CARDLANG_TFM_IMAGES names the applets' images (.clvm, from `clc build`), separated by semicolons.
#-------------------------------------------------------------------------------

cmake_minimum_required(VERSION 3.21)

set(CARDLANG_VM ${CMAKE_CURRENT_SOURCE_DIR}/../../c)
set(CARDLANG_GENERATED ${CMAKE_BINARY_DIR}/generated/partitions/cardlang)
set(CARDLANG_TFM_IMAGES "" CACHE STRING "The applets' images built into the CARDLANG partition, separated by ;")
option(CARDLANG_TFM_TEST "A build for the test harness, with calls that a product must not have" OFF)
option(CARDLANG_TFM_OVERWRITE "The journal's region acts as overwrite memory, as RRAM and MRAM (flash/)" OFF)
set(CARDLANG_TFM_FLASH_OFFSET "" CACHE STRING "Where the journal's region starts in the flash, if not after the platform's areas")

# The nRF54L15-DK: more RAM for the secure side, from a region_defs.h that comes before the platform's. TF-M adds
# the platform's targets after these partitions, so the call waits for the end of TF-M's configuration.
if(TFM_PLATFORM MATCHES "nrf54l15dk_nrf54l15_cpuapp")
    # The path is expanded now: a deferred call expands its arguments only when it runs, in TF-M's own folder.
    get_filename_component(CARDLANG_REGION_DEFS ${CMAKE_CURRENT_SOURCE_DIR}/../platforms/nrf54l15dk/include ABSOLUTE)
    cmake_language(EVAL CODE "cmake_language(DEFER DIRECTORY [[${CMAKE_SOURCE_DIR}]] CALL target_include_directories
        platform_region_defs BEFORE INTERFACE [[${CARDLANG_REGION_DEFS}]])")
endif()

include(${CMAKE_CURRENT_SOURCE_DIR}/applets.cmake)
cardlang_applet_table(${CARDLANG_GENERATED}/cardlang_applets.c)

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
        ${CARDLANG_VM}/src/vm.c
        ${CARDLANG_VM}/src/image.c
        ${CARDLANG_VM}/src/interpreter.c
        ${CARDLANG_VM}/src/memory.c
        ${CARDLANG_VM}/src/natives.c
        ${CARDLANG_VM}/src/natives_keys.c
        ${CARDLANG_VM}/src/natives_one_shot.c
        ${CARDLANG_VM}/src/natives_multi_part.c
        ${CARDLANG_VM}/src/natives_codecs.c
        ${CARDLANG_VM}/src/native_views.c
        ${CARDLANG_VM}/src/identifiers.c
        ${CARDLANG_VM}/src/byte_source.c
        ${CARDLANG_VM}/src/cbor.c
        ${CARDLANG_VM}/src/tlv.c
        ${CARDLANG_VM}/src/utf8.c
        ${CARDLANG_VM}/src/header_check.c
        ${CARDLANG_VM}/journal/cl_journal.c
        ${CARDLANG_VM}/journal/journal_checkpoint.c
        ${CARDLANG_VM}/journal/journal_flash.c
        ${CARDLANG_VM}/journal/journal_index.c
        ${CARDLANG_VM}/journal/journal_layout.c
        ${CARDLANG_VM}/journal/journal_log.c
        ${CARDLANG_VM}/journal/journal_record.c
        ${CARDLANG_VM}/journal/journal_recovery.c
        ${CARDLANG_VM}/journal/journal_replay.c
        $<$<BOOL:${CARDLANG_TFM_TEST}>:${CARDLANG_VM}/test/hal_check.c>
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
        ${CARDLANG_VM}/journal
        ${CARDLANG_VM}/test
        ${CARDLANG_GENERATED}
)

# A test build has the test hooks of the HAL (cl_hal_test.h), the test calls of the service (cardlang_tfm.h) and the
# test-only catalog (V-33).
# The operation context (HAL-27) holds a PSA hash or MAC operation, which on TF-M is a handle.
target_compile_definitions(tfm_app_rot_partition_cardlang
    PRIVATE
        $<$<BOOL:${CARDLANG_TFM_TEST}>:CL_TFM_TEST_HOOKS>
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
