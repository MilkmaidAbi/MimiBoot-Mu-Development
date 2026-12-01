# A bootloader and an app for it, in one CMake build.
#
#   cmake -S examples/cmake-app -B build/cmake-app -G Ninja \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake
#   cmake --build build/cmake-app
#
# build/cmake-app/boot/   the bootloader (mimiboot.bin, layout.txt, sly_config.cmake, ...)
# build/cmake-app/hello.mimg   the app, linked for slot a and packed: `mbtool install` it,
#                              or put it at slot a's address
#
# The board is QEMU's netduinoplus2 (STM32F405), so tests/test_cmake.py can boot
# the result; any bare-metal board works the same way (BOARD, and the app's UART).
cmake_minimum_required(VERSION 3.20)
project(slyvixen_cmake_app C)

set(SLYVIXEN_BOARD "netduinoplus2" CACHE STRING "the board to build for")
include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/Slyvixen.cmake)

slyvixen_bootloader(boot BOARD ${SLYVIXEN_BOARD}
    PRESET hobby
    FRAGMENTS boot.config)

message(STATUS "boot: ${boot_SLYVIXEN_SOC}, slots ${boot_SLYVIXEN_SLOTS}, "
               "slot a links at ${boot_SLYVIXEN_SLOT_A_LINK}, console ${boot_CONFIG_CONSOLE}")

add_executable(hello main.c)
target_include_directories(hello PRIVATE ${SLYVIXEN_DIR}/include)
target_compile_options(hello PRIVATE -mcpu=cortex-m4 -mthumb -Os -ffunction-sections -Wall)
target_link_options(hello PRIVATE -mcpu=cortex-m4 -mthumb -nostartfiles --specs=nano.specs --specs=nosys.specs
                    -Wl,--gc-sections)
slyvixen_app(hello BOOTLOADER boot SLOT a VERSION 1.2.3)
