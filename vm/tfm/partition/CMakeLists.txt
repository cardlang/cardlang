#-------------------------------------------------------------------------------
# The CARDLANG partition, built by TF-M as an out-of-tree partition (TFM_EXTRA_PARTITION_PATHS).
#-------------------------------------------------------------------------------

cmake_minimum_required(VERSION 3.21)

set(CARDLANG_GENERATED ${CMAKE_BINARY_DIR}/generated/partitions/cardlang)

add_library(tfm_app_rot_partition_cardlang STATIC)
add_dependencies(tfm_app_rot_partition_cardlang manifest_tool)

target_sources(tfm_app_rot_partition_cardlang
    PRIVATE
        cardlang_partition.c
        ${CARDLANG_GENERATED}/auto_generated/intermedia_cardlang_partition.c
)

target_sources(tfm_partitions
    INTERFACE
        ${CARDLANG_GENERATED}/auto_generated/load_info_cardlang_partition.c
)

target_include_directories(tfm_app_rot_partition_cardlang
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../include
        ${CARDLANG_GENERATED}
)

target_include_directories(tfm_partitions
    INTERFACE
        ${CARDLANG_GENERATED}
)

target_link_libraries(tfm_app_rot_partition_cardlang
    PRIVATE
        tfm_sprt
        platform_s
)

target_link_libraries(tfm_spm
    PRIVATE
        tfm_app_rot_partition_cardlang
)

target_link_libraries(tfm_partitions
    INTERFACE
        tfm_app_rot_partition_cardlang
)
