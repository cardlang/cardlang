#-------------------------------------------------------------------------------
# The CARDLANG_FLASH partition (a PSA RoT): the flash region of the CARDLANG partition's journal.
#-------------------------------------------------------------------------------

set(CARDLANG_FLASH_GENERATED ${CMAKE_BINARY_DIR}/generated/partitions/cardlang_flash)

add_library(tfm_psa_rot_partition_cardlang_flash STATIC)
add_dependencies(tfm_psa_rot_partition_cardlang_flash manifest_tool)

target_sources(tfm_psa_rot_partition_cardlang_flash
    PRIVATE
        cardlang_flash.c
        ${CARDLANG_FLASH_GENERATED}/auto_generated/intermedia_cardlang_flash.c
)

target_sources(tfm_partitions
    INTERFACE
        ${CARDLANG_FLASH_GENERATED}/auto_generated/load_info_cardlang_flash.c
)

target_include_directories(tfm_psa_rot_partition_cardlang_flash
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../../include
        ${CARDLANG_FLASH_GENERATED}
)

target_include_directories(tfm_partitions
    INTERFACE
        ${CARDLANG_FLASH_GENERATED}
)

# On Nordic's nRF54L15, in TF-M's tree and in NCS's, writes go to the RRAM whole lines at a time (rram_nrf.c).
if(TFM_PLATFORM MATCHES "nrf54l15_cpuapp")
    target_sources(tfm_psa_rot_partition_cardlang_flash PRIVATE rram_nrf.c)
    target_compile_definitions(tfm_psa_rot_partition_cardlang_flash PRIVATE CARDLANG_FLASH_NRF_RRAM)
endif()

target_compile_definitions(tfm_psa_rot_partition_cardlang_flash
    PRIVATE
        $<$<BOOL:${CARDLANG_TFM_OVERWRITE}>:CARDLANG_FLASH_OVERWRITE>
        $<$<BOOL:${CARDLANG_TFM_FLASH_OFFSET}>:CARDLANG_FLASH_OFFSET=${CARDLANG_TFM_FLASH_OFFSET}>
)

target_link_libraries(tfm_psa_rot_partition_cardlang_flash
    PRIVATE
        tfm_sprt
        platform_s
        tfm_config
)

target_link_libraries(tfm_spm
    PRIVATE
        tfm_psa_rot_partition_cardlang_flash
)

target_link_libraries(tfm_partitions
    INTERFACE
        tfm_psa_rot_partition_cardlang_flash
)
