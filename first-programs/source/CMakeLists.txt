cmake_minimum_required(VERSION 3.13)
set(PICO_BOARD pico2_w)
include(pico_sdk_import.cmake)
project(pico2w_led C CXX ASM)
pico_sdk_init()

foreach(app led_on blink)
    add_executable(${app} ${app}.c)
    target_link_libraries(${app} pico_stdlib pico_cyw43_arch_none)
    pico_add_extra_outputs(${app})
endforeach()

add_executable(picoshell picoshell.c)
target_compile_options(picoshell PRIVATE -Wall -Wextra)
target_link_libraries(picoshell pico_stdlib pico_unique_id pico_cyw43_arch_none
    hardware_adc hardware_i2c hardware_pwm hardware_watchdog)
pico_enable_stdio_usb(picoshell 1)
pico_enable_stdio_uart(picoshell 0)   # keeps GP0 and GP1 free
pico_add_extra_outputs(picoshell)
