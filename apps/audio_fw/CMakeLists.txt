# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 EA5JQP
# audio_fw: DSP audio firmware for OpenRTX on the CSK6 / Retevis C62.
# See README.md in this directory.
#
# Options:
#   AUDIO_FW_TEST_TONE  test-tone capture and null playback, no codec access
#   AUDIO_FW_TRACE      per-interrupt trace words in the diag area
#   AUDIO_FW_DEFINES    extra definitions for test builds
cmake_minimum_required(VERSION 3.10)
include(${SDK_PATH}/cmake/sdk.cmake)

project(venus_cp)
add_binary_target(${PROJECT_NAME})

option(AUDIO_FW_TEST_TONE "Test-tone capture and null playback (no codec access)" OFF)
option(AUDIO_FW_TRACE "Per-interrupt trace words in the diag area" OFF)
# Test builds only, e.g. -DAUDIO_FW_DEFINES="DAC_STANDBY_STRESS_FRAMES=50"
# (CMAKE_C_FLAGS does not work: sdk.cmake sets the compiler flags itself).
set(AUDIO_FW_DEFINES "" CACHE STRING "Extra compile definitions (tests)")

if(AUDIO_FW_TEST_TONE)
    set(AUDIO_BACKENDS capture_tone.c playback_null.c)
else()
    set(AUDIO_BACKENDS capture_adc.c playback_dac.c)
endif()

set(AUDIO_FW_SRCS main.c af_service.c streams.c audio_pump.c fault.c resampler.c
    resampler_taps.c ${AUDIO_BACKENDS})

# LSF server (inter-core framework, DSP side), from third_party/lsf.
include(${SDK_PATH}/cmake/lsf_sources.cmake)

target_sources(${PROJECT_NAME} PRIVATE ${AUDIO_FW_SRCS} ${LSF_SRCS})
# Our sources only: the vendor LSF code is compiled as it is. Unused-parameter
# warnings come from inline functions in the SDK headers (venus_cp.h).
set_source_files_properties(${AUDIO_FW_SRCS} PROPERTIES
    COMPILE_OPTIONS "-Wall;-Wextra;-Wno-unused-parameter")
# The resampler's dot products are the pump's main load: optimize for speed
# (the rest of the firmware is built for size, -Os, by sdk.cmake).
set_source_files_properties(resampler.c PROPERTIES
    COMPILE_OPTIONS "-Wall;-Wextra;-Wno-unused-parameter;-O2")

# <xtensa/xos.h> must resolve to the SDK's XOS, not the toolchain's.
target_include_directories(${PROJECT_NAME} BEFORE PRIVATE ${LSF_COMPAT_DIR})
target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${LSF_SERVER_DIR})

# LSF sources: the SDK's XOS headers need xos.h first; lsf_assert.h routes their
# IC_ASSERT into fault.c.
set_source_files_properties(${LSF_SRCS} PROPERTIES
    COMPILE_OPTIONS "-include;xos.h;-include;lsf_assert.h;${LSF_COMPILE_OPTIONS}")

target_link_libraries(${PROJECT_NAME} PRIVATE xos dbg bsp driver opicpy urpc)

# GCC doesn't vectorize for the HiFi4: the resampler's dot products use the
# toolchain's 2-way SIMD hwfp_vdot() (xtensa-gcc-venus). xt-clang builds the
# portable C loop (about 25% slower, apps/audio_fw/README.md section 4).
if(XTENSA_TOOLCHAIN STREQUAL "gcc")
    include(${XTENSA_GCC_SUPPORT}/cmake/hwfp.cmake)
    target_link_libraries(${PROJECT_NAME} PRIVATE hwfp)
    target_compile_definitions(${PROJECT_NAME} PRIVATE RESAMPLER_HWFP=1)
endif()

if(AUDIO_FW_TEST_TONE)
    target_compile_definitions(${PROJECT_NAME} PRIVATE AUDIO_FW_TEST_TONE=1)
endif()
if(AUDIO_FW_TRACE)
    target_compile_definitions(${PROJECT_NAME} PRIVATE AUDIO_FW_TRACE=1)
endif()
if(AUDIO_FW_DEFINES)
    target_compile_definitions(${PROJECT_NAME} PRIVATE ${AUDIO_FW_DEFINES})
endif()

# No console: CLOG* without logInit() blocks the caller (once XOS runs it writes
# into a ring buffer and event that only logInit() sets up). The LSF server and
# the SDK libraries log too (ADC_PDM_Initialize, ...); the SDK libraries are
# built per app (sdk.cmake), so silence them here as well.
target_compile_definitions(${PROJECT_NAME} PRIVATE CLOG_LEVEL=0)
foreach(lib xos dbg bsp driver opicpy urpc)
    target_compile_definitions(${lib} PRIVATE CLOG_LEVEL=0)
endforeach()

set_link_script(${PROJECT_NAME} ${SDK_PATH}/boards/c62)
