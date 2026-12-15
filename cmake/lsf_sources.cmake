# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 EA5JQP
# LSF server sources (ListenAI's inter-core framework, DSP side), compiled from
# the submodule third_party/lsf (OpenRTX/listenai-modules-lsf, the same code
# OpenRTX's c62 target builds its LSF client from). Sets LSF_SERVER_DIR (include dir), LSF_SRCS,
# LSF_COMPILE_OPTIONS (extra options for LSF_SRCS) and LSF_COMPAT_DIR: put it
# first on the include path (BEFORE) so that <xtensa/xos.h> is the SDK's XOS,
# not the toolchain's.
#
# With the GNU toolchain the sources are compiled from a patched copy in the
# build tree (the submodule stays untouched). Two constructs only
# Cadence's compiler accepts:
#  - `} __attribute__((aligned(N))) head, __attribute__((aligned(N))) tail;`
#    (fifo.h, mpoolq.h): GCC rejects an attribute before a later declarator.
#    The first attribute already aligns the union type, so dropping the second
#    keeps the layout, which these structs share with the ARM.
#  - `extern void XT_BREAK(immediate, immediate);` (ic_stream_producer.c):
#    `immediate` is an xt-clang type; the declaration is dropped.
# And one latent bug: ic_fence.c's message queues are uint8_t arrays cast to
# XosMsgQueue; xt-clang happens to align such arrays, GCC doesn't (the first
# 16-bit store faulted). They get an explicit alignment.

set(_lsf_src ${SDK_PATH}/third_party/lsf/lsf_server/src)
if(NOT EXISTS ${_lsf_src})
    message(FATAL_ERROR "LSF sources missing: run 'git submodule update --init'")
endif()

if(XTENSA_TOOLCHAIN STREQUAL "gcc")
    set(LSF_SERVER_DIR ${CMAKE_BINARY_DIR}/lsf_server_gcc)
    file(GLOB_RECURSE _lsf_files RELATIVE ${_lsf_src} ${_lsf_src}/*.c ${_lsf_src}/*.h)
    foreach(f ${_lsf_files})
        file(READ ${_lsf_src}/${f} _text)
        string(REPLACE "    __attribute__ ((aligned (IC_MAX_DCACHE_LINESIZE))) tail"
                       "    tail" _text "${_text}")
        string(REPLACE "extern void XT_BREAK(immediate imms, immediate immt);" ""
                       _text "${_text}")
        string(REGEX REPLACE "static uint8_t (_obj[0-9]+_Queue_buf)"
                       "static uint8_t __attribute__((aligned(8))) \\1" _text "${_text}")
        set(_out ${LSF_SERVER_DIR}/${f})
        set(_old "")
        if(EXISTS ${_out})
            file(READ ${_out} _old)
        endif()
        if(NOT _old STREQUAL _text)
            file(WRITE ${_out} "${_text}")
        endif()
    endforeach()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_lsf_src})
    # GCC 14 turns these into errors; xt-clang only warns.
    set(LSF_COMPILE_OPTIONS -Wno-error=incompatible-pointer-types -Wno-error=int-conversion)
else()
    set(LSF_SERVER_DIR ${_lsf_src})
    set(LSF_COMPILE_OPTIONS)
endif()

file(GLOB LSF_SRCS ${LSF_SERVER_DIR}/*.c)
set(LSF_COMPAT_DIR ${CMAKE_CURRENT_LIST_DIR}/lsf_compat)
