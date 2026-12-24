# cmake -B build -DPICO_SDK_PATH=<pico-sdk 2.3.1> && cmake --build build
cmake_minimum_required(VERSION 3.13)
set(PICO_BOARD pico_w CACHE STRING "pico_w")
set(PICO_USE_FASTEST_SUPPORTED_CLOCK 1)
include(${PICO_SDK_PATH}/external/pico_sdk_import.cmake)
project(ipod-bt-pico C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_BUILD_TYPE Release)
pico_sdk_init()
file(READ VERSION VERSION)
string(STRIP "${VERSION}" VERSION)

add_executable(ipod-bt src/main.c src/iap.c src/usb.c src/disk.c src/audio.c src/bt.c src/log.c)
target_include_directories(ipod-bt PRIVATE src)
target_compile_options(ipod-bt PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_compile_definitions(ipod-bt PRIVATE
	VERSION="${VERSION}"
	PICO_STACK_SIZE=0x1000
	PICO_PANIC_FUNCTION=app_panic
	PICO_FLASH_ASSERT_ON_UNSAFE=0
	CYW43_LWIP=0)
target_link_libraries(ipod-bt PRIVATE
	pico_stdlib pico_multicore pico_flash pico_unique_id hardware_flash hardware_watchdog hardware_exception
	pico_cyw43_arch_none pico_btstack_cyw43 pico_btstack_classic pico_btstack_sbc_decoder
	tinyusb_device)
pico_enable_stdio_uart(ipod-bt 0)
pico_enable_stdio_usb(ipod-bt 0)
pico_set_program_name(ipod-bt "ipod-bt")
pico_set_program_version(ipod-bt "${VERSION}")
pico_add_extra_outputs(ipod-bt)
