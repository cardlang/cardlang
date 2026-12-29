#-------------------------------------------------------------------------------
# A Zephyr shell in the normal world, whose commands use the device vault in the CARDLANG partition.
# ports/tfm/shell/build.sh builds it, for QEMU's MPS2 AN521.
#-------------------------------------------------------------------------------

cmake_minimum_required(VERSION 3.21)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(cardlang_shell LANGUAGES C)

include(${CMAKE_CURRENT_SOURCE_DIR}/../partition/zephyr.cmake)
get_filename_component(tfm_config ${CMAKE_CURRENT_SOURCE_DIR}/../include/cardlang_tfm_config.h ABSOLUTE)
cardlang_zephyr_partition(CONFIG_HEADER ${tfm_config})

target_sources(app PRIVATE src/main.c src/vault_client.c src/vault_commands.c)
target_include_directories(app PRIVATE ../include src)
