#-------------------------------------------------------------------------------
# The non-secure platform of the nRF54L15-DK, for TF-M's own non-secure build (ports/tfm/upstream/ns). TF-M 2.3.1 installs this
# file for the nRF5340-DK but not for the nRF54L targets, whose non-secure side is usually Zephyr. ports/tfm/upstream/build.sh puts
# it into <build folder>/spe/api_ns/platform. It's the nRF5340-DK's, for the nRF54L15, with the secure side's RAM of
# ../include/region_defs.h, which build.sh puts into cardlang/.
#-------------------------------------------------------------------------------

cmake_policy(SET CMP0076 NEW)
set(CMAKE_CURRENT_SOURCE_DIR ${CMAKE_CURRENT_LIST_DIR})
set(NRF_BOARD_SELECTED True)

add_library(platform_ns STATIC)

include(${CMAKE_CURRENT_LIST_DIR}/common/core/config_nordic_nrf_spe.cmake)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/common/nrf54l15 nrf54l15)

target_include_directories(platform_ns
    PUBLIC
        ${CMAKE_CURRENT_LIST_DIR}
)

target_link_libraries(platform_ns
    PUBLIC
        platform_region_defs
)

# The linker script names the vector table, which is in this library. Nothing else refers to it, so it must be asked
# for, as the platform does only for TF-M's own test images.
target_link_libraries(platform_ns
    PUBLIC
        -Wl,--undefined=__Vectors
)

target_include_directories(platform_region_defs
    INTERFACE
        ${CMAKE_CURRENT_LIST_DIR}/common/nrf54l15/partition
)
target_include_directories(platform_region_defs BEFORE
    INTERFACE
        ${CMAKE_CURRENT_LIST_DIR}/cardlang
)
option(CARDLANG_TFM_TEST "The secure side is a test build, which has more of the RAM" OFF)
if(CARDLANG_TFM_TEST)
    target_compile_definitions(platform_region_defs INTERFACE CARDLANG_TFM_TEST_BUILD)
endif()

# The UART of the non-secure side: UARTE20 as on the DK, or UARTE30 (CARDLANG_NRF_NS_UART=30) on a board that bridges only
# that one, as the Connect Kit. The platform takes UARTE30 for the non-secure side when the secure side has UARTE20, so
# that's what it's told. The secure side then has no UART at all (ports/tfm/upstream/build.sh).
set(CARDLANG_NRF_NS_UART 20 CACHE STRING "The UARTE instance of the non-secure side: 20 or 30")
if(CARDLANG_NRF_NS_UART EQUAL 30)
    target_compile_definitions(platform_ns
        PUBLIC
            NRF_SECURE_UART_INSTANCE=20
    )
elseif(NOT CARDLANG_NRF_NS_UART EQUAL 20)
    message(FATAL_ERROR "CARDLANG_NRF_NS_UART is 20 or 30, not ${CARDLANG_NRF_NS_UART}")
endif()
