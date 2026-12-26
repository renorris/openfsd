/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The client's screens: edited copies of its interface files, in memory (rcc.c, edits.c). They are made before
 * the client runs, all or none; without them it does not start, since its own ask for the account of another network. */
#include "xp.h"
#include "rcc.h"

#include <stdio.h>
#include <string.h>

uint8_t (*o_res_register)(int, const uint8_t *, const uint8_t *, const uint8_t *);
static const uint8_t *g_tree;       /* the client's table with its screens, */
static uint8_t *g_tree2, *g_data2;  /* and ours in its place, for as long as the process */

/* What the instruction at p (lea reg, [rip + d32], 7 bytes) loads. */
static const uint8_t *lea(const uint8_t *p)
{
    int32_t d;
    memcpy(&d, p + 3, sizeof d);
    return p + 7 + d;
}
int ui_prepare(void)
{
    const oan_settings *s = oan_get_settings();
    const uint8_t *code = oan_address("screens"); /* the client's own call that registers the table */
    char err[200] = "it is not where it should be", cid[16];
    ui_names who;
    rcc r;
    fault_at("screens");
    (void)snprintf(cid, sizeof cid, "%u", (unsigned)s->cid);
    who.network = s->network[0] ? s->network : "openfsd";
    who.name = s->real_name[0] ? s->real_name : "your account";
    who.cid = cid;
    if (code != NULL) {
        r.data = lea(code + 4);
        r.names = lea(code + 16);
        r.tree = lea(code + 23);
        if (ui_patch(&r, UI_EDITS, UI_NEDITS, &who, &g_tree2, &g_data2, err, sizeof err) == 0) {
            g_tree = r.tree;
            oan_log("the client's screens are adapted: %u changes", (unsigned)UI_NEDITS);
            return 0;
        }
    }
    oan_log("the client's screens cannot be adapted (%s): not started, because they would ask for another network's password", err);
    return -1;
}
uint8_t h_res_register(int version, const uint8_t *tree, const uint8_t *names, const uint8_t *data)
{
    if (tree == g_tree) /* also when the adapter is off */
        return o_res_register(version, g_tree2, names, g_data2);
    return o_res_register(version, tree, names, data);
}

/* What the windows show of voice: the same way (edits.c). It changes with everyone who is heard: not for the log. */
void ui_voice(int voice, uint32_t transmitting, int page, const char *text)
{
    char line[300];
    qstr q;
    void *args[2];
    if (g_nm == NULL)
        return;
    (void)snprintf(line, sizeof line, "\x02%c%c%c%s", voice ? '1' : '0', '0' + (int)(transmitting & 3), page ? '1' : '0', text);
    q = qs(line);
    args[0] = NULL;
    args[1] = &q;
    f_nm_meta(g_nm, 0, SIG_NM_SERVER, args);
    qs_free(&q);
}
/* The state line is a message to the main window that only the edited one understands. */
void ui_state(xp_state s, const char *text)
{
    char line[440];
    qstr q;
    void *args[2];
    oan_log("state: %s", text);
    if (g_nm == NULL)
        return;
    (void)snprintf(line, sizeof line, "\x01%c%s", '0' + (int)s, text);
    q = qs(line);
    args[0] = NULL;
    args[1] = &q;
    f_nm_meta(g_nm, 0, SIG_NM_SERVER, args);
    qs_free(&q);
}
