#-------------------------------------------------------------------------------
# The CARDLANG partitions on Nordic's nRF54L15 with the nRF Connect SDK (NCS): its TF-M, whose crypto service uses the
# chip's CRACEN accelerator, with a Zephyr application on the non-secure side. ports/tfm/ncs/build.sh builds it.
#
# CARDLANG_TFM_IMAGES, CARDLANG_TFM_TEST: as for ports/tfm/upstream/build.sh.
#-------------------------------------------------------------------------------

cmake_minimum_required(VERSION 3.21)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(cardlang_ncs LANGUAGES C)

set(CARDLANG_TFM_IMAGES "" CACHE STRING "The applets' images built into the CARDLANG partition, separated by ;")
option(CARDLANG_TFM_TEST "A build for the test harness, with calls that a product must not have" OFF)
get_filename_component(CARDLANG_PARTITION ${CMAKE_CURRENT_SOURCE_DIR}/../partition ABSOLUTE)

# The journal's region is a partition of the devicetree (boards/).
dt_nodelabel(journal NODELABEL cardlang_journal_partition REQUIRED)
dt_reg_addr(journal_address PATH ${journal})

# TF-M is configured by a command of Zephyr's, which splits lists at their semicolons, so the settings go in a file
# that sets TF-M's cache.
set(settings ${CMAKE_CURRENT_BINARY_DIR}/cardlang_tfm_settings.cmake)
file(CONFIGURE OUTPUT ${settings} @ONLY CONTENT [[
set(TFM_EXTRA_MANIFEST_LIST_FILES "@CARDLANG_PARTITION@/manifest_list.yaml" CACHE STRING "" FORCE)
set(TFM_EXTRA_PARTITION_PATHS "@CARDLANG_PARTITION@" CACHE STRING "" FORCE)
set(CARDLANG_TFM_IMAGES "@CARDLANG_TFM_IMAGES@" CACHE STRING "" FORCE)
set(CARDLANG_TFM_TEST "@CARDLANG_TFM_TEST@" CACHE BOOL "" FORCE)
set(CARDLANG_TFM_OVERWRITE ON CACHE BOOL "" FORCE)
set(CARDLANG_TFM_FLASH_OFFSET "@journal_address@" CACHE STRING "" FORCE)
]])
set_property(TARGET zephyr_property_target APPEND PROPERTY TFM_CMAKE_OPTIONS -C ${settings})

target_sources(app PRIVATE src/main.c ../bridge/bridge.c)
target_include_directories(app PRIVATE ../include ../bridge)
