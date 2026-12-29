# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 EA5JQP
# Host unit tests for the portable parts of the DSP firmware. Catch2 v3.13.0,
# the version OpenRTX uses (subprojects/catch2.wrap), fetched at configure time.
#
#   cmake -S tests -B build/tests && cmake --build build/tests -j &&
#   ctest --test-dir build/tests --output-on-failure
cmake_minimum_required(VERSION 3.16)
project(csk6_dsp_fw_tests C CXX)

include(FetchContent)
FetchContent_Declare(Catch2
    URL https://github.com/catchorg/Catch2/archive/refs/tags/v3.13.0.tar.gz
    URL_HASH SHA256=650795f6501af514f806e78c554729847b98db6935e69076f36bb03ed2e985ef)
FetchContent_MakeAvailable(Catch2)

set(CMAKE_C_STANDARD 99)
set(CMAKE_CXX_STANDARD 14)
set(AUDIO_FW ${CMAKE_CURRENT_SOURCE_DIR}/../apps/audio_fw)

add_executable(resampler_test
    resampler_test.cpp
    ${AUDIO_FW}/resampler.c
    ${AUDIO_FW}/resampler_taps.c)
target_include_directories(resampler_test PRIVATE ${AUDIO_FW})
target_compile_options(resampler_test PRIVATE -Wall -Wextra -Werror)
target_link_libraries(resampler_test PRIVATE Catch2::Catch2WithMain)

add_executable(aa_ns_test
    aa_ns_test.cpp
    ${AUDIO_FW}/aa_ns.c)
target_include_directories(aa_ns_test PRIVATE ${AUDIO_FW})
target_compile_options(aa_ns_test PRIVATE -Wall -Wextra -Werror)
target_link_libraries(aa_ns_test PRIVATE Catch2::Catch2WithMain m)

enable_testing()
add_test(NAME "Resampler" COMMAND resampler_test)
add_test(NAME "NoiseSuppression" COMMAND aa_ns_test)
