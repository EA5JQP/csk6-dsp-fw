# Modified by EA5JQP (2026) for the CSK6 c62 board port;
# see the git history of this repository for the changes.
cmake_minimum_required(VERSION 3.10)
include(${SDK_PATH}/cmake/sdk.cmake)

project(venus_cp)
add_binary_target(${PROJECT_NAME})

target_sources(${PROJECT_NAME} PRIVATE
    main.c
)

target_link_libraries(${PROJECT_NAME} PRIVATE
    xos
    dbg
    bsp
    driver
    opicpy
    urpc
)

# DSP-side UART log (UART2 TX on PB8). Off by default: check PB8 is free on
# your board / not claimed by the ARM pinctrl before enabling.
option(DSP_UART_LOG "Enable CP UART logging (UART2 TX @ PB8)" OFF)
if(DSP_UART_LOG)
    target_compile_definitions(${PROJECT_NAME} PRIVATE DSP_UART_LOG=1)
endif()

set_link_script(${PROJECT_NAME} ${SDK_PATH}/boards/c62)
