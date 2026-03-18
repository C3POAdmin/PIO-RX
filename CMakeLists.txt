cmake_minimum_required(VERSION 3.13)

include(pico_sdk_import.cmake)

project(edge_uart_rx C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

add_executable(edge_uart_rx
    main.c
)

pico_generate_pio_header(edge_uart_rx ${CMAKE_CURRENT_LIST_DIR}/edge_delta_uart.pio)

target_link_libraries(edge_uart_rx
    pico_stdlib
    hardware_pio
    hardware_clocks
    hardware_gpio
)

pico_enable_stdio_usb(edge_uart_rx 1)
pico_enable_stdio_uart(edge_uart_rx 0)

pico_add_extra_outputs(edge_uart_rx)