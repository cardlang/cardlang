#-------------------------------------------------------------------------------
# The CARDLANG partitions, built by TF-M as out-of-tree partitions (TFM_EXTRA_PARTITION_PATHS): CARDLANG itself, with
# its HAL and the storage journal, and CARDLANG_FLASH, which owns the journal's flash region (flash/).
#-------------------------------------------------------------------------------

cmake_minimum_required(VERSION 3.21)

set(CARDLANG_VM ${CMAKE_CURRENT_SOURCE_DIR}/../../c)
set(CARDLANG_GENERATED ${CMAKE_BINARY_DIR}/generated/partitions/cardlang)

add_library(tfm_app_rot_partition_cardlang STATIC)
add_dependencies(tfm_app_rot_partition_cardlang manifest_tool)

target_sources(tfm_app_rot_partition_cardlang
    PRIVATE
        cardlang_partition.c
        ../hal/hal_tfm.c
        ${CARDLANG_VM}/journal/cl_journal.c
        ${CARDLANG_VM}/test/hal_check.c
        ${CARDLANG_GENERATED}/auto_generated/intermedia_cardlang_partition.c
)

target_sources(tfm_partitions
    INTERFACE
        ${CARDLANG_GENERATED}/auto_generated/load_info_cardlang_partition.c
)

target_include_directories(tfm_app_rot_partition_cardlang
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../include
        ${CMAKE_CURRENT_SOURCE_DIR}/../hal
        ${CARDLANG_VM}/include
        ${CARDLANG_VM}/journal
        ${CARDLANG_VM}/test
        ${CARDLANG_GENERATED}
)

# The test hooks of the HAL (cl_hal_test.h): this build is for the test harness.
target_compile_definitions(tfm_app_rot_partition_cardlang
    PRIVATE
        CL_TFM_TEST_HOOKS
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
