cmake_minimum_required(VERSION 3.20)

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR arm)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_C_COMPILER arm-none-eabi-gcc)
set(CMAKE_SIZE arm-none-eabi-size)

project(telemetry_gateway C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(FREERTOS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/FreeRTOS")
set(CPU_FLAGS -mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard)
set(LINKER_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/linker.ld")

add_executable(firmware.elf
    core/startup.c
    src/main.c
    src/board.c
    src/protocol.c
    src/ring_buffer.c
    src/uart_dma.c
    "${FREERTOS_DIR}/list.c"
    "${FREERTOS_DIR}/queue.c"
    "${FREERTOS_DIR}/tasks.c"
    "${FREERTOS_DIR}/portable/GCC/ARM_CM4F/port.c"
)
target_compile_definitions(firmware.elf PRIVATE STM32F411xE)
target_include_directories(firmware.elf PRIVATE
    core
    src
    "${FREERTOS_DIR}/include"
    "${FREERTOS_DIR}/portable/GCC/ARM_CM4F"
)
target_compile_options(firmware.elf PRIVATE
    ${CPU_FLAGS} -O2 -g3 -Wall -Wextra -Werror
    -ffreestanding -fdata-sections -ffunction-sections
)
target_link_options(firmware.elf PRIVATE
    ${CPU_FLAGS} -nostdlib "LINKER:-T,${LINKER_SCRIPT}"
    LINKER:--gc-sections LINKER:-Map,firmware.map
)
set_property(TARGET firmware.elf APPEND PROPERTY LINK_DEPENDS "${LINKER_SCRIPT}")

add_custom_command(TARGET firmware.elf POST_BUILD
    COMMAND ${CMAKE_SIZE} $<TARGET_FILE:firmware.elf>
    VERBATIM
)

find_program(OPENOCD_EXECUTABLE NAMES openocd)
if(NOT OPENOCD_EXECUTABLE)
    set(OPENOCD_EXECUTABLE openocd)
endif()
add_custom_target(flash
    COMMAND "${OPENOCD_EXECUTABLE}" -f interface/stlink.cfg -f target/stm32f4x.cfg
        -c "program firmware.elf verify reset exit"
    DEPENDS firmware.elf
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:firmware.elf>"
    COMMENT "Flashing firmware.elf to NUCLEO-F411RE via OpenOCD"
    VERBATIM
)
