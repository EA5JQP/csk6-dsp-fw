# Modified by EA5JQP (2026) for the CSK6 c62 board port;
# see the git history of this repository for the changes.
set(XTENSA_CORE venus_hifi4)
set(XTENSA_RI RI-2021.7)

set(XTENSA_DEVTLS $ENV{XT_DEVTOOLS})
set(XTENSA_TOOLCHAIN_PATH ${XTENSA_DEVTLS}/${XTENSA_RI}-linux)

set(XTENSA_SYSTEM ${XTENSA_DEVTLS}/${XTENSA_RI}-linux/${XTENSA_CORE}/config)

set(OPTIM -Os)

set(SDK_DEFINES
    -DXOS_USED
    -DIC_BOARD=1
    -DCSK6001
    -DPLATFORM_CP -DHAVE_XOS -DHIFI_ONLY_XAF -D__TOOLS_RI6_PLUS__
)

if(XTENSA_TOOLCHAIN STREQUAL "gcc")
    # GNU toolchain for the venus_hifi4 core (cmake/sdk.cmake). The Cadence
    # runtime headers (<xtensa/hal.h>, <xtensa/xos.h>, the core config) come
    # from the support directory; compat/ replaces the TIE intrinsic headers,
    # which only Cadence's compilers understand, so it goes first.
    include_directories(SYSTEM
        ${XTENSA_GCC_SUPPORT}/compat
        ${XTENSA_GCC_SUPPORT}/cadence)
    add_compile_options(
        ${SDK_DEFINES}
        ${OPTIM} -g
        -Wall -Wno-format -Wno-unused -Wno-comment -MMD
        -ffunction-sections -fdata-sections -mlongcalls
        -Wno-unknown-pragmas
    )
    # -nostdlib: no startup files (entry.S is the startup) and none of the
    # default Xtensa ELF libraries (Cadence simulator: -lsim, -lhandlers-sim,
    # -lhal); boards/c62/board.cmake links xthal, newlib and libgcc explicitly.
    add_link_options(${OPTIM} -static -nostdlib -Wl,-gc-sections)
    # A branch from .iram0.text to another file's symbol: GNU as would want a
    # trampoline inside that small section. Both end up in the same .text
    # output section (c62_dsp.ld), so a plain jump fixed up by ld reaches.
    set(CMAKE_ASM_FLAGS -Wa,--no-trampolines)
else()
    set(COREFLAGS --xtensa-system=${XTENSA_SYSTEM} --xtensa-core=${XTENSA_CORE})
    add_compile_options(
        ${SDK_DEFINES}
        ${COREFLAGS}
        ${OPTIM} -g
        -Wall -Wno-format -Wno-unused -Wno-comment -MMD
        -ffunction-sections -fdata-sections -mno-coproc -mlongcalls -mno-l32r-flix
        -Wno-unused-command-line-argument
    )
    add_link_options(
        ${OPTIM}
        ${COREFLAGS}
        -static
        -Wl,-gc-sections
    )
    set(CMAKE_ASM_FLAGS -Wa,--schedule)
endif()

set(CMAKE_C_FLAGS -std=c11)
set(CMAKE_CXX_FLAGS -std=c++11)
