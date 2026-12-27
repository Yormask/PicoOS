cmake_minimum_required(VERSION 3.13)
if(NOT PICO_BOARD)
    set(PICO_BOARD pico2_w)
endif()
include(pico_sdk_import.cmake)
project(picoos C CXX ASM)
pico_sdk_init()

add_executable(picoos src/main_pico.c src/shell.c src/clock.c src/files.c src/editor.c src/pins.c
    littlefs/lfs.c littlefs/lfs_util.c)
target_include_directories(picoos PRIVATE src littlefs)
target_compile_definitions(picoos PRIVATE LFS_NO_DEBUG LFS_NO_WARN LFS_NO_ERROR)
target_compile_options(picoos PRIVATE -Wall -Wextra)
target_link_libraries(picoos pico_stdlib pico_unique_id hardware_flash
    hardware_adc hardware_i2c hardware_pwm hardware_watchdog)
if(PICO_CYW43_SUPPORTED)
    target_sources(picoos PRIVATE src/wifi.c src/web.c src/bt.c)
    target_include_directories(picoos PRIVATE src/config)
    target_compile_definitions(picoos PRIVATE WIRELESS=1 CYW43_HOST_NAME="picoos"
        # Bluetooth keys go just before the disk. The default place is inside it!
        PICO_FLASH_BANK_STORAGE_OFFSET=\(PICO_FLASH_SIZE_BYTES-4096-1024*1024-8192\)
        PICO_FLASH_ASSUME_CORE1_SAFE=1)
    target_link_libraries(picoos pico_cyw43_arch_lwip_poll pico_lwip_sntp pico_btstack_ble pico_btstack_cyw43)
    pico_btstack_make_gatt_header(picoos PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/bt.gatt)
endif()
pico_enable_stdio_usb(picoos 1)
pico_enable_stdio_uart(picoos 0)   # keeps GP0 and GP1 free
pico_add_extra_outputs(picoos)
