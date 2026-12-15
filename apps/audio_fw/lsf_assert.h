/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * Forced into every LSF server source (CMakeLists.txt, -include) so that its
 * IC_ASSERT reports through fault.c instead of spinning silently in
 * `while (1);` (ic_common.h). The LSF sources are compiled unmodified from
 * third_party/lsf: ic_common.h is included here first, its include guard then
 * keeps the original definition from coming back.
 */
#ifndef LSF_ASSERT_H
#define LSF_ASSERT_H

#include "ic_common.h"
#include "fault.h"

#undef IC_ASSERT
#define IC_ASSERT(cond, ...)                                  \
	do {                                                  \
		if (!(cond))                                  \
			fault_assert(__FILE__, __LINE__);     \
	} while (0)

#endif /* LSF_ASSERT_H */
