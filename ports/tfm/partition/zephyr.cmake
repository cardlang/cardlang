#-------------------------------------------------------------------------------
# The CARDLANG partitions in the TF-M that a Zephyr application builds with itself, for the application's CMakeLists.txt:
#
#   cardlang_zephyr_partition([OVERWRITE] [FLASH_OFFSET <address>] [CONFIG_HEADER <file>])
#
# OVERWRITE and FLASH_OFFSET: CARDLANG_TFM_OVERWRITE and CARDLANG_TFM_FLASH_OFFSET of CMakeLists.txt. CONFIG_HEADER:
# TF-M's PROJECT_CONFIG_HEADER_FILE, where Zephyr doesn't set those options itself.
# CARDLANG_TFM_IMAGES, CARDLANG_TFM_BOOT_SESSIONS, CARDLANG_TFM_TEST, CARDLANG_TFM_DEMO: as for ports/tfm/upstream/build.sh.
#-------------------------------------------------------------------------------

set(CARDLANG_TFM_IMAGES "" CACHE STRING "The applets' images built into the CARDLANG partition, separated by ;")
set(CARDLANG_TFM_BOOT_SESSIONS "" CACHE STRING "The applets whose sessions start with the device, separated by ;")
option(CARDLANG_TFM_TEST "A build for the test harness, with calls that a product must not have" OFF)
option(CARDLANG_TFM_DEMO "Calls that show the journal and cut the power at a commit, which a product must not have" OFF)
set(CARDLANG_PARTITION ${CMAKE_CURRENT_LIST_DIR})

function(cardlang_zephyr_partition)
    cmake_parse_arguments(PARSE_ARGV 0 arg "OVERWRITE" "FLASH_OFFSET;CONFIG_HEADER" "")
    if(DEFINED arg_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "cardlang_zephyr_partition doesn't know ${arg_UNPARSED_ARGUMENTS}")
    endif()

    # TF-M is configured by a command of Zephyr's, which splits lists at their semicolons, so the settings go in a file
    # that sets TF-M's cache.
    set(settings ${CMAKE_CURRENT_BINARY_DIR}/cardlang_tfm_settings.cmake)
    set(before "")
    if(EXISTS ${settings})
        file(READ ${settings} before)
    endif()
    file(CONFIGURE OUTPUT ${settings} @ONLY CONTENT [[
set(TFM_EXTRA_MANIFEST_LIST_FILES "@CARDLANG_PARTITION@/manifest_list.yaml" CACHE STRING "" FORCE)
set(TFM_EXTRA_PARTITION_PATHS "@CARDLANG_PARTITION@" CACHE STRING "" FORCE)
set(CARDLANG_TFM_IMAGES "@CARDLANG_TFM_IMAGES@" CACHE STRING "" FORCE)
set(CARDLANG_TFM_BOOT_SESSIONS "@CARDLANG_TFM_BOOT_SESSIONS@" CACHE STRING "" FORCE)
set(CARDLANG_TFM_TEST "@CARDLANG_TFM_TEST@" CACHE BOOL "" FORCE)
set(CARDLANG_TFM_DEMO "@CARDLANG_TFM_DEMO@" CACHE BOOL "" FORCE)
set(CARDLANG_TFM_OVERWRITE "@arg_OVERWRITE@" CACHE BOOL "" FORCE)
set(CARDLANG_TFM_FLASH_OFFSET "@arg_FLASH_OFFSET@" CACHE STRING "" FORCE)
if(NOT "@arg_CONFIG_HEADER@" STREQUAL "")
    set(PROJECT_CONFIG_HEADER_FILE "@arg_CONFIG_HEADER@" CACHE FILEPATH "" FORCE)
endif()
]])
    # Zephyr configures TF-M only when it has no cache yet, and would ignore a changed setting.
    file(READ ${settings} after)
    if(NOT before STREQUAL after)
        file(REMOVE ${CMAKE_BINARY_DIR}/tfm/CMakeCache.txt)
    endif()
    set_property(TARGET zephyr_property_target APPEND PROPERTY TFM_CMAKE_OPTIONS -C ${settings})
endfunction()
