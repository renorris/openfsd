/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A session as text, and back. */
#include "sweatbox/internal.h"

int sbx_sim_save(const sbx_sim *s, buf *out)
{
    (void)s;
    (void)out;
    return -1; /* follows with openfsd's own airport files */
}

int sbx_sim_load(sbx_sim *s, slice text, char *err, size_t cap)
{
    (void)s;
    (void)text;
    copy_str(err, cap, "Saved sessions cannot be read yet.");
    return -1;
}
