#-------------------------------------------------------------------------------
# The CARDLANG partitions on Nordic's nRF54L15 with the nRF Connect SDK (NCS): its TF-M, whose crypto service uses the
# chip's CRACEN accelerator, with a Zephyr application on the non-secure side. ports/tfm/ncs/build.sh builds it.
#
# CARDLANG_TFM_IMAGES, CARDLANG_TFM_TEST: as for ports/tfm/upstream/build.sh.
#-------------------------------------------------------------------------------

cmake_minimum_required(VERSION 3.21)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(cardlang_ncs LANGUAGES C)

include(${CMAKE_CURRENT_SOURCE_DIR}/../partition/zephyr.cmake)

# The journal's region is a partition of the devicetree (boards/).
dt_nodelabel(journal NODELABEL cardlang_journal_partition REQUIRED)
dt_reg_addr(journal_address PATH ${journal})

cardlang_zephyr_partition(OVERWRITE FLASH_OFFSET ${journal_address})

target_sources(app PRIVATE src/main.c ../bridge/bridge.c)
target_include_directories(app PRIVATE ../include ../bridge)
