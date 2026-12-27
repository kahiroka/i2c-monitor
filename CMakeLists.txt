cmake_minimum_required(VERSION 3.13)

# == Pico VS Code extension integration (optional) ==
if(WIN32)
    set(USERHOME $ENV{USERPROFILE})
else()
    set(USERHOME $ENV{HOME})
endif()
set(sdkVersion 2.3.1)
set(toolchainVersion 15_2_Rel1)
set(picotoolVersion 2.3.1)
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)
if(NOT DEFINED ENV{PICO_SDK_PATH} AND EXISTS ${picoVscode})
    include(${picoVscode})
endif()
# ====================================================

# Default target: Raspberry Pi Pico 2 (RP2350, Arm cores).
# For the original Pico (RP2040) configure with -DPICO_BOARD=pico.
set(PICO_BOARD pico2 CACHE STRING "Board type")

include(pico_sdk_import.cmake)

project(i2c_monitor C CXX ASM)
set(CMAKE_C_STANDARD 11)

pico_sdk_init()

set(FW ${CMAKE_CURRENT_LIST_DIR}/firmware)

add_executable(i2c_monitor
    ${FW}/src/main.c
    ${FW}/src/hal_pico.c
    ${FW}/src/usb_descriptors.c
    ${FW}/src/device.c
    ${FW}/src/monitor_engine.c
    ${FW}/src/target_engine.c
    ${FW}/src/regmap.c
    ${FW}/src/capbuf.c
    ${FW}/src/command.c
    ${FW}/src/json.c
    ${FW}/src/hooks.c
)

pico_generate_pio_header(i2c_monitor ${FW}/pio/i2c_monitor.pio)
pico_generate_pio_header(i2c_monitor ${FW}/pio/i2c_target.pio)

target_include_directories(i2c_monitor PRIVATE ${FW}/src)
target_compile_options(i2c_monitor PRIVATE -Wall -Wextra -Wno-unused-parameter)

target_link_libraries(i2c_monitor
    pico_stdlib
    pico_multicore
    pico_unique_id
    pico_util
    hardware_pio
    hardware_clocks
    hardware_timer
    hardware_watchdog
    tinyusb_device
)

# Run everything from SRAM: no XIP cache misses in the I2C timing path.
pico_set_binary_type(i2c_monitor copy_to_ram)
string(REGEX MATCH "^rp2[0-9]+" I2CMON_CHIP "${PICO_PLATFORM}")
message(STATUS "i2c_monitor: board ${PICO_BOARD}, platform ${PICO_PLATFORM}")
pico_set_program_name(i2c_monitor "${I2CMON_CHIP}-i2c-monitor")
pico_set_program_version(i2c_monitor "1.0.0")
pico_enable_stdio_usb(i2c_monitor 0)
pico_enable_stdio_uart(i2c_monitor 0)
pico_add_extra_outputs(i2c_monitor)
