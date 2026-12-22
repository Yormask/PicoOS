cmake_minimum_required(VERSION 3.13)
if(NOT PICO_BOARD)
    set(PICO_BOARD pico2_w)
endif()
include(pico_sdk_import.cmake)
project(picoos C CXX ASM)
pico_sdk_init()

add_executable(picoos src/main_pico.c src/shell.c src/files.c src/editor.c src/pins.c
    littlefs/lfs.c littlefs/lfs_util.c)
target_include_directories(picoos PRIVATE src littlefs)
target_compile_definitions(picoos PRIVATE LFS_NO_DEBUG LFS_NO_WARN LFS_NO_ERROR)
target_compile_options(picoos PRIVATE -Wall -Wextra)
target_link_libraries(picoos pico_stdlib pico_unique_id hardware_flash
    hardware_adc hardware_i2c hardware_pwm hardware_watchdog)
if(PICO_CYW43_SUPPORTED)
    target_link_libraries(picoos pico_cyw43_arch_none)
endif()
pico_enable_stdio_usb(picoos 1)
pico_enable_stdio_uart(picoos 0)   # keeps GP0 and GP1 free
pico_add_extra_outputs(picoos)
