/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * The LSF server sources include <xtensa/xos_log.h>. The Cadence toolchain ships
 * its own XOS headers under that name; this file, first on the include path
 * (LSF_INCLUDE_DIRS, cmake/lsf_sources.cmake), makes them resolve to the SDK's
 * XOS in modules/xos, the one that is linked.
 */
#include <xos_log.h>
