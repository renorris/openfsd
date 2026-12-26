/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The framework's fault guard with setjmp, for the test on this computer: included before everything else. */
#ifndef HOST_GUARD_H
#define HOST_GUARD_H

#include <setjmp.h>

#include "client.h"

jmp_buf *host_mark(oan_guard *g);

#undef OAN_TRY_IF_
#define OAN_TRY_IF_(begin)                                        \
    {                                                             \
        oan_guard oan_g_ __attribute__((cleanup(oan_guard_end))); \
        if (begin(&oan_g_) && setjmp(*host_mark(&oan_g_)) == 0)

#endif
