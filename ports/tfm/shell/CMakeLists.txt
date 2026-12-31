#-------------------------------------------------------------------------------
# A Zephyr shell in the normal world, whose commands use the device vault in the CARDLANG partition.
# ports/tfm/shell/build.sh builds it for QEMU's MPS2 AN521, and ports/tfm/ncs/build.sh for the nRF54L15.
#-------------------------------------------------------------------------------

cmake_minimum_required(VERSION 3.21)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(cardlang_shell LANGUAGES C)

include(${CMAKE_CURRENT_SOURCE_DIR}/../partition/zephyr.cmake)
dt_nodelabel(journal NODELABEL cardlang_journal_partition)
if(DEFINED journal)
    # The nRF54L15: the journal's region is a partition of the devicetree (../ncs/boards/), in RRAM.
    dt_reg_addr(journal_address PATH ${journal})
    cardlang_zephyr_partition(OVERWRITE FLASH_OFFSET ${journal_address})
else()
    get_filename_component(tfm_config ${CMAKE_CURRENT_SOURCE_DIR}/../include/cardlang_tfm_config.h ABSOLUTE)
    option(CARDLANG_TFM_OVERWRITE "The journal's region acts as overwrite memory, as RRAM and MRAM" OFF)
    if(CARDLANG_TFM_OVERWRITE)
        set(memory OVERWRITE)
    endif()
    cardlang_zephyr_partition(${memory} CONFIG_HEADER ${tfm_config})
endif()

# The version of the TF-M that Zephyr brings, for the shell to show.
file(STRINGS ${ZEPHYR_TRUSTED_FIRMWARE_M_MODULE_DIR}/cmake/version.cmake tfm_version REGEX "TFM_VERSION_MANUAL")
string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" tfm_version "${tfm_version}")

target_sources(app PRIVATE
    src/attack_commands.c
    src/backend.c
    src/backend_commands.c
    src/journal_client.c
    src/journal_commands.c
    src/main.c
    src/shell_vault.c
    src/tfm_commands.c
    src/vault_cbor.c
    src/vault_client.c
    src/vault_commands.c
)
target_sources_ifdef(CONFIG_CARDLANG_SHELL_FUZZ app PRIVATE src/fuzz_commands.c)
if(CONFIG_CARDLANG_SHELL_CALL_PAUSE_MS GREATER 0)
    target_sources(app PRIVATE src/call_pause.c)
    zephyr_ld_options(-Wl,--wrap=psa_call)
endif()
target_include_directories(app PRIVATE ../include src)
target_compile_definitions(app PRIVATE CL_SHELL_TFM_VERSION="${tfm_version}")
