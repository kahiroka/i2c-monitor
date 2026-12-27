# Host-side tests (native compiler, no Pico SDK).
#   cmake -S tests -B build-tests && cmake --build build-tests && ctest --test-dir build-tests
cmake_minimum_required(VERSION 3.13)
project(i2c_monitor_tests C)
set(CMAKE_C_STANDARD 11)

set(SRC ${CMAKE_CURRENT_LIST_DIR}/../firmware/src)
set(CORE_SOURCES
    ${SRC}/capbuf.c
    ${SRC}/regmap.c
    ${SRC}/json.c
    ${SRC}/monitor_engine.c
    ${SRC}/target_engine.c
    ${SRC}/device.c
    ${SRC}/command.c
    ${SRC}/hooks.c
    ${CMAKE_CURRENT_LIST_DIR}/native/hal_mock.c
)

set(WARN -Wall -Wextra -Werror -Wno-unused-parameter)

add_executable(unit_tests
    ${CORE_SOURCES}
    native/test_main.c
    native/test_basic.c
    native/test_engines.c
    native/test_device.c
)
target_include_directories(unit_tests PRIVATE ${SRC} native)
target_compile_options(unit_tests PRIVATE ${WARN} -fsanitize=address,undefined -g)
target_link_options(unit_tests PRIVATE -fsanitize=address,undefined)

# Shared library of the real core logic for the Python PIO co-simulation.
add_library(i2ccore SHARED ${CORE_SOURCES} pio_sim/sim_api.c)
target_include_directories(i2ccore PRIVATE ${SRC} native)
target_compile_options(i2ccore PRIVATE ${WARN} -g)

enable_testing()
add_test(NAME unit_tests COMMAND unit_tests)

find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    add_test(NAME pio_cosim
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/pio_sim/test_cosim.py
                     --lib $<TARGET_FILE:i2ccore>)
    add_test(NAME host_tool
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/host/test_host.py
                     --lib $<TARGET_FILE:i2ccore>)
endif()
