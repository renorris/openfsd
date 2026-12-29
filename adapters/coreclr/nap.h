/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */
#ifndef OPENFSD_ADAPTERS_CORECLR_NAP_H
#define OPENFSD_ADAPTERS_CORECLR_NAP_H

/* macOS does not slow this process down while its windows are out of sight (nap.c). 0, or -1: it may. */
int ocr_no_nap(void);

#endif
