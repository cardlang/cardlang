#-------------------------------------------------------------------------------
# The non-secure image: TF-M's bare test application (app_broker, from tf-m-tests) with the bridge as its thread.
#
#   cmake -S ports/tfm/upstream/ns -B <build>/ns -DCONFIG_SPE_PATH=<build>/spe/api_ns -DTFM_TESTS_PATH=<tf-m-tests>
#-------------------------------------------------------------------------------

cmake_minimum_required(VERSION 3.21)

if(NOT DEFINED CONFIG_SPE_PATH OR NOT EXISTS ${CONFIG_SPE_PATH})
    message(FATAL_ERROR "CONFIG_SPE_PATH must name the secure build's api_ns folder")
endif()
if(NOT DEFINED TFM_TESTS_PATH OR NOT EXISTS ${TFM_TESTS_PATH}/app_broker)
    message(FATAL_ERROR "TFM_TESTS_PATH must name a tf-m-tests checkout of the same TF-M version")
endif()

list(APPEND CMAKE_MODULE_PATH ${TFM_TESTS_PATH}/cmake)
list(APPEND CMAKE_MODULE_PATH ${CONFIG_SPE_PATH}/cmake)
include(toolchain_selection)

include(${CONFIG_SPE_PATH}/platform/cpuarch.cmake)
include(${CONFIG_SPE_PATH}/cmake/spe_config.cmake)
include(${CONFIG_SPE_PATH}/platform/config.cmake OPTIONAL)

include(${TFM_TOOLCHAIN_FILE})
project(cardlang_ns LANGUAGES C ASM)

include(${CONFIG_SPE_PATH}/config/cp_check.cmake)

add_executable(tfm_ns)

add_subdirectory(${TFM_TESTS_PATH}/lib/ext ${CMAKE_BINARY_DIR}/lib/ext)
add_subdirectory(${TFM_TESTS_PATH}/app_broker ${CMAKE_BINARY_DIR}/app_broker)

target_sources(tfm_ns
    PRIVATE
        ../../bridge/bridge.c
        uart_cmsis.c
        $<$<C_COMPILER_ID:GNU>:${TFM_TESTS_PATH}/app_broker/syscalls_stub.c>
)

target_include_directories(tfm_ns
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../../include
        ${CMAKE_CURRENT_SOURCE_DIR}/../../bridge
)

target_link_libraries(tfm_ns
    PRIVATE
        tfm_test_broker
)

# The NS interface calls the OS wrapper, which the broker implements: a cycle of static libraries, which CMake
# resolves by repeating them on the link line once it's declared.
target_link_libraries(tfm_api_ns
    PRIVATE
        tfm_test_broker
)

set_target_properties(tfm_ns PROPERTIES
    SUFFIX ".axf"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

target_add_scatter_file(tfm_ns ${CONFIG_SPE_PATH}/platform/linker_scripts)

target_link_options(tfm_ns
    PRIVATE
        $<$<C_COMPILER_ID:GNU>:-Wl,-Map=${CMAKE_BINARY_DIR}/bin/tfm_ns.map>
)

add_convert_to_bin_target(tfm_ns)
