/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* swift's widgets by their names. Main thread. */
#include <string.h>

#include "sw_glue.h"

/* name: or "BEGIN*END" */
static int named(const char *have, const char *name)
{
    const char *star = strchr(name, '*');
    size_t head = star != NULL ? (size_t)(star - name) : 0, tail = star != NULL ? strlen(star + 1) : 0, n = strlen(have);
    if (star == NULL)
        return strcmp(have, name) == 0;
    return n >= head + tail && memcmp(have, name, head) == 0 && strcmp(have + n - tail, star + 1) == 0;
}

static void *find_below(const void *object, const char *name, int depth)
{
    const sw_ptrs *c = sw.q_children(object);
    int64_t i;
    for (i = 0; i < c->n; i++) {
        sw_str s;
        char b[80];
        void *hit;
        (void)sw_u8(sw.q_obj_name(c->p[i], &s), b, sizeof b);
        sw.q_str_dtor(&s);
        if (named(b, name))
            return c->p[i];
        if (depth > 0 && (hit = find_below(c->p[i], name, depth - 1)) != NULL)
            return hit;
    }
    return NULL;
}

void *sw_find(const void *object, const char *name) { return object != NULL ? find_below(object, name, 40) : NULL; }

int sw_show_tones(const void *main_window, int shown)
{
    /* the page is there twice: in the settings, and beside the radios (its name is spelled like that) */
    static const char *const page[] = {"comp_AudioNotification", "comp_AudioNotificaton"};
    static const char *const box[] = {"cb_Setup*Clicked", "cb_Setup*Blocked"};
    int i, k, n = 0;
    for (i = 0; i < 2; i++)
        for (k = 0; k < 2; k++) {
            void *w = sw_find(sw_find(main_window, page[i]), box[k]);
            if (w != NULL) {
                sw.w_set_visible(w, shown != 0);
                n++;
            }
        }
    return n;
}
