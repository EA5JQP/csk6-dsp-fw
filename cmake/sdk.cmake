# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 EA5JQP
# Minimal stand-in for ListenAI's `cmake` submodule (sdk.py / sdk.cmake), which is
# not available. Provides the same API the apps use:
#
#   include(${SDK_PATH}/cmake/sdk.cmake)   # before project()
#   project(<name>)
#   add_binary_target(<name>)               # builds SDK modules + <name>.elf/.bin
#   set_link_script(<name> <dir>)           # <dir>/board.cmake, or an LSP dir (-mlsp)
#
# Toolchain location: $XT_DEVTOOLS (default /opt/hifi4, the hifi4-dev container),
# expecting $XT_DEVTOOLS/RI-2021.7-linux/{XtensaTools,venus_hifi4}.
# A license must be reachable via $XTENSAD_LICENSE_FILE.

if(NOT DEFINED SDK_PATH)
    get_filename_component(SDK_PATH "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
endif()

if(NOT DEFINED ENV{XT_DEVTOOLS})
    set(ENV{XT_DEVTOOLS} /opt/hifi4)
endif()

set(_xt_tools $ENV{XT_DEVTOOLS}/RI-2021.7-linux/XtensaTools)

# Compiler: the GNU toolchain built for the venus_hifi4 core from its
# configuration overlay (xtensa-gcc-venus, default), or Cadence's xt-clang,
# which needs a Cadence license. GCC cannot use the HiFi4 intrinsics
# (<xtensa/tie/xt_hifi*.h>); the rest of the SDK builds with either.
set(XTENSA_TOOLCHAIN gcc CACHE STRING "gcc (xtensa-venus-elf) or xcc (Cadence xt-clang)")
set_property(CACHE XTENSA_TOOLCHAIN PROPERTY STRINGS gcc xcc)
# GCC only: the toolchain, and the support directory holding the Cadence
# runtime headers (MIT), the HAL sources (MIT), the overlay's core config and
# the GCC replacements for the TIE intrinsic headers.
# Both default to an unpacked release or a checkout of
# github.com/OpenRTX/xtensa-gcc-venus given by the XTENSA_GCC_VENUS
# environment variable, or else next to this repository.
if(DEFINED ENV{XTENSA_GCC_VENUS})
    set(_xtensa_gcc_venus $ENV{XTENSA_GCC_VENUS})
else()
    get_filename_component(_xtensa_gcc_venus ${CMAKE_CURRENT_LIST_DIR}/../../xtensa-gcc-venus ABSOLUTE)
endif()
set(XTENSA_GCC_ROOT ${_xtensa_gcc_venus}/x-tools/xtensa-venus-elf
    CACHE PATH "GNU toolchain root (bin/xtensa-venus-elf-gcc)")
set(XTENSA_GCC_SUPPORT ${_xtensa_gcc_venus}
    CACHE PATH "compat/, cadence/ (headers, hal-src) for the GNU toolchain")

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR xtensa)
if(XTENSA_TOOLCHAIN STREQUAL "gcc")
    set(CMAKE_C_COMPILER   ${XTENSA_GCC_ROOT}/bin/xtensa-venus-elf-gcc)
    # The toolchain is C only; project() still wants a C++ compiler, which
    # nothing here uses, so skip its checks.
    set(CMAKE_CXX_COMPILER ${XTENSA_GCC_ROOT}/bin/xtensa-venus-elf-gcc)
    set(CMAKE_CXX_COMPILER_FORCED TRUE)
    set(CMAKE_ASM_COMPILER ${XTENSA_GCC_ROOT}/bin/xtensa-venus-elf-gcc)
    set(CMAKE_OBJCOPY      ${XTENSA_GCC_ROOT}/bin/xtensa-venus-elf-objcopy CACHE FILEPATH "")
else()
    set(CMAKE_C_COMPILER   ${_xt_tools}/bin/xt-clang)
    set(CMAKE_CXX_COMPILER ${_xt_tools}/bin/xt-clang++)
    set(CMAKE_ASM_COMPILER ${_xt_tools}/bin/xt-clang)
    set(CMAKE_OBJCOPY      ${_xt_tools}/bin/xt-objcopy CACHE FILEPATH "")
endif()
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# CSK6001 = production silicon (vendor default). CSK6001_MPW = engineering samples;
# it compiles out the AP2CP combined/sub-IRQ support and changes DMA/clock config.
set(CSK6_CHIP CSK6001 CACHE STRING "CSK6 chip define: CSK6001 or CSK6001_MPW")
set_property(CACHE CSK6_CHIP PROPERTY STRINGS CSK6001 CSK6001_MPW)

macro(add_binary_target name)
    enable_language(C ASM)
    include(${SDK_PATH}/sdk_vars.cmake)
    if(CSK6_CHIP STREQUAL "CSK6001_MPW")
        add_compile_options(-DCSK6001_MPW)
    endif()
    # Keep build paths out of the image (__FILE__ in asserts, debug info), so
    # the same sources give the same image wherever they are built. The build
    # directory, often inside the repository, comes last: the last prefix that
    # matches wins.
    add_compile_options(
        -ffile-prefix-map=${SDK_PATH}/=
        -ffile-prefix-map=${CMAKE_BINARY_DIR}/=build/
    )
    if(XTENSA_TOOLCHAIN STREQUAL "gcc")
        add_compile_options(-ffile-prefix-map=${XTENSA_GCC_SUPPORT}/=xtensa-gcc-venus/)
    endif()

    add_subdirectory(${SDK_PATH} ${CMAKE_BINARY_DIR}/sdk)
    if(XTENSA_TOOLCHAIN STREQUAL "gcc")
        include(${XTENSA_GCC_SUPPORT}/cmake/xthal.cmake)	# libxthal (xtensa-gcc-venus)
        # The SDK libraries call the HAL and the C library: declare it, so the
        # linker sees libxthal/libc after them.
        cmake_policy(SET CMP0079 NEW)	# allow it from this directory
        foreach(lib xos dbg bsp driver opicpy urpc)
            target_link_libraries(${lib} PUBLIC xthal c gcc)
        endforeach()
    endif()

    add_executable(${name})
    set_target_properties(${name} PROPERTIES SUFFIX ".elf")
    add_custom_command(TARGET ${name} POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:${name}> ${CMAKE_BINARY_DIR}/${name}.bin
        COMMENT "Creating ${name}.bin"
    )
endmacro()

function(set_link_script target dir)
    if(EXISTS ${dir}/board.cmake)
        set(_target ${target})
        include(${dir}/board.cmake)
    else()
        # An LSP directory (specs + ldscripts), such as the vendor's arch/min-rt.
        # NOTE: images linked this way do not carry the boot header the c62 ARM
        # loader expects; use ${SDK_PATH}/boards/c62 for the c62 board.
        target_link_options(${target} PRIVATE -mlsp=${dir})
    endif()
endfunction()
