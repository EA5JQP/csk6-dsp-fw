# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 EA5JQP
# AUDIO_FW_AA: the network, ListenAI's Thinker executor (built from source) and
# their NPU library (prebuilt). Included by CMakeLists.txt.
set(T ${THINKER_DIR}/executor)
if(NOT EXISTS ${AA_MODEL} OR NOT EXISTS ${T}/c_api)
    message(FATAL_ERROR "AUDIO_FW_AA needs AA_MODEL (${AA_MODEL}) and THINKER_DIR (${THINKER_DIR}): "
            "see README.md section 9")
endif()
enable_language(ASM)

# The network, and the self-test's vectors, in the image.
set(AA_INCBIN "aa_model:\n\t.incbin \"${AA_MODEL}\"\naa_model_end:\n")
set(AA_SYMBOLS "aa_model, aa_model_end")
set(AA_FILES ${AA_MODEL})
if(AUDIO_FW_AA_BENCH)
    string(APPEND AA_INCBIN "\t.balign 64\naa_bench_in:\n\t.incbin \"${AUDIO_FW_AA_BENCH}/aa_in.bin\"\n"
           "aa_bench_in_end:\n\t.balign 64\naa_bench_ref:\n\t.incbin \"${AUDIO_FW_AA_BENCH}/aa_ref.bin\"\n")
    string(APPEND AA_SYMBOLS ", aa_bench_in, aa_bench_in_end, aa_bench_ref")
    list(APPEND AA_FILES ${AUDIO_FW_AA_BENCH}/aa_in.bin ${AUDIO_FW_AA_BENCH}/aa_ref.bin)
    target_compile_definitions(${PROJECT_NAME} PRIVATE AUDIO_FW_AA_BENCH=1)
endif()
set(AA_DATA ${CMAKE_CURRENT_BINARY_DIR}/aa_data.S)
file(WRITE ${AA_DATA} "\t.section .rodata.aa, \"a\"\n\t.balign 64\n\t.global ${AA_SYMBOLS}\n${AA_INCBIN}")
set_property(SOURCE ${AA_DATA} APPEND PROPERTY OBJECT_DEPENDS ${AA_FILES})

# Thinker's executor for venus, as its own CMakeLists.txt builds it with
# THINKER_TARGET_PLATFORM=VENUS.
file(GLOB THINKER_SRCS ${T}/c_api/thinker_api.c ${T}/core/*.c ${T}/core/ops/*.c
     ${T}/core/comm/*.c ${T}/core/shape_infer/*.c ${T}/core/ops/venus/*.c)
set(THINKER_INCLUDES ${T} ${T}/include ${T}/include/thinker ${T}/core ${T}/core/comm ${T}/c_api
    ${T}/core/ops/venus/luna ${T}/core/ops/venus/hifi)
set(THINKER_DEFINITIONS THINKER_USE_VENUS=1 THINKER_PARAM_CHECK=0 THINKER_RUNTIME_CHECK=0
    THINKER_USE_MTQ=0)
set(THINKER_OPTIONS "")
if(XTENSA_TOOLCHAIN STREQUAL "gcc")
    # Written for clang: GCC 14 turns some of its warnings into errors.
    set(THINKER_OPTIONS "-fpermissive;-w;-include;${CMAKE_CURRENT_SOURCE_DIR}/compat/thinker_gcc.h")
endif()
target_sources(${PROJECT_NAME} PRIVATE ${AA_DATA} ${THINKER_SRCS})
set_source_files_properties(${THINKER_SRCS} PROPERTIES
    COMPILE_OPTIONS "${THINKER_OPTIONS}" COMPILE_DEFINITIONS "${THINKER_DEFINITIONS}")
target_include_directories(${PROJECT_NAME} PRIVATE ${THINKER_INCLUDES})

# Per-frame float loops: for speed, as resampler.c.
set_source_files_properties(aa.c aa_ns.c aa_npu.c PROPERTIES
    COMPILE_OPTIONS "-Wall;-Wextra;-Wno-unused-parameter;-O2")
target_compile_definitions(${PROJECT_NAME} PRIVATE AUDIO_FW_AA=1)
target_link_libraries(${PROJECT_NAME} PRIVATE
    ${T}/libs/venus/chip/libluna.a ${T}/libs/venus/chip/libhifi.a)
