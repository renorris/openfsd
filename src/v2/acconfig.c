/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "v2/acconfig.h"

#include <string.h>

#include "core/json.h"

#define ENGINES_READ 8
#define ENGINES_WRITTEN 4 /* v2 does not say how many there are; FSD clients know four */
#define ENGINES_KNOWN ((1u << ENGINES_WRITTEN) - 1u)
#define FLAPS_READ_MAX 1000000

static const struct {
    const char *name;
    uint8_t bit;
} lights[] = {
    {"strobe_on", V2_LIGHT_STROBE}, {"landing_on", V2_LIGHT_LANDING}, {"taxi_on", V2_LIGHT_TAXI},
    {"beacon_on", V2_LIGHT_BEACON}, {"nav_on", V2_LIGHT_NAV},         {"logo_on", V2_LIGHT_LOGO},
};
#define NLIGHTS (sizeof lights / sizeof lights[0])
#define LIGHTS_KNOWN \
    (V2_LIGHT_STROBE | V2_LIGHT_LANDING | V2_LIGHT_TAXI | V2_LIGHT_BEACON | V2_LIGHT_NAV | V2_LIGHT_LOGO)

/* ---- reading --------------------------------------------------------------- */

/* The member name of the object at obj: 0 not there (or null), 1 read, -1
 * not a boolean. */
static int get_bool(const json_tok *t, int obj, const char *name, int *out)
{
    int i = json_get(t, obj, name);
    if (i < 0 || t[i].kind == JSON_NULL)
        return 0;
    return json_bool(&t[i], out) == 0 ? 1 : -1;
}

/* The member name of the object at obj if it is an object itself: its index,
 * 0 not there (or null), -1 something else. (0 is the outermost object, so
 * never a member.) */
static int get_object(const json_tok *t, int obj, const char *name)
{
    int i = json_get(t, obj, name);
    if (i < 0 || t[i].kind == JSON_NULL)
        return 0;
    return t[i].kind == JSON_OBJECT ? i : -1;
}

static int read_bit(const json_tok *t, int obj, const char *name, uint8_t bit, uint8_t *bits)
{
    int on = 0, rc = get_bool(t, obj, name, &on);
    if (rc == 1)
        *bits = (uint8_t)(on ? *bits | bit : *bits & ~(unsigned)bit);
    return rc < 0 ? -1 : 0;
}

static int read_config(const json_tok *t, int cfg, v2_acc *a)
{
    int full = 0, i, o;
    if (get_bool(t, cfg, "is_full_data", &full) < 0)
        return -1;
    if (full)
        a->lights = a->engines = a->reversing = 0;
    if ((o = get_object(t, cfg, "lights")) < 0)
        return -1;
    for (i = 0; o > 0 && i < (int)NLIGHTS; i++)
        if (read_bit(t, o, lights[i].name, lights[i].bit, &a->lights) != 0)
            return -1;
    if ((o = get_object(t, cfg, "engines")) < 0)
        return -1;
    for (i = 0; o > 0 && i < ENGINES_READ; i++) {
        char name[2];
        int e;
        uint8_t bit = (uint8_t)(1u << i);
        name[0] = (char)('1' + i);
        name[1] = '\0';
        if ((e = get_object(t, o, name)) < 0)
            return -1;
        if (e > 0 && (read_bit(t, e, "on", bit, &a->engines) != 0 ||
                      read_bit(t, e, "is_reversing", bit, &a->reversing) != 0))
            return -1;
    }
    if (read_bit(t, cfg, "gear_down", 1, &a->gear_down) != 0 ||
        read_bit(t, cfg, "spoilers_out", 1, &a->spoilers) != 0 ||
        read_bit(t, cfg, "on_ground", 1, &a->on_ground) != 0)
        return -1;
    i = json_get(t, cfg, "flaps_pct");
    if (i >= 0 && t[i].kind != JSON_NULL) {
        int64_t pct;
        if (json_int(&t[i], -FLAPS_READ_MAX, FLAPS_READ_MAX, &pct) != 0)
            return -1;
        a->flaps = (uint8_t)(pct < 0 ? 0 : pct > 100 ? 100 : pct);
    }
    return full ? V2_ACC_FULL : V2_ACC_CHANGE;
}

int v2_acc_read(slice json, v2_acc *a)
{
    json_tok t[V2_ACC_TOKENS];
    v2_acc got = *a;
    int i, rc;
    if (json.n > V2_ACC_JSON_MAX || json_parse(json, t, V2_ACC_TOKENS) < 1 || t[0].kind != JSON_OBJECT)
        return -1;
    i = json_get(t, 0, "request");
    if (i >= 0)
        return t[i].kind == JSON_STRING && slice_eq_cstr(t[i].raw, "full") ? V2_ACC_REQUEST : V2_ACC_NOTHING;
    i = get_object(t, 0, "config");
    if (i <= 0)
        return i < 0 ? -1 : V2_ACC_NOTHING;
    rc = read_config(t, i, &got);
    if (rc > 0)
        *a = got;
    return rc;
}

/* ---- writing --------------------------------------------------------------- */

static void put_name(buf *b, int *n, const char *name)
{
    if ((*n)++ > 0)
        buf_putc(b, ',');
    buf_putc(b, '"');
    buf_puts(b, name);
    buf_puts(b, "\":");
}

static void put_bool(buf *b, int *n, const char *name, int on)
{
    put_name(b, n, name);
    buf_puts(b, on ? "true" : "false");
}

int v2_acc_write(buf *b, const v2_acc *a, const v2_acc *was)
{
    int n = 0, k, i;
    int all = was == NULL;
    int lit = all || ((a->lights ^ was->lights) & LIGHTS_KNOWN) != 0;
    int eng = all || (((a->engines ^ was->engines) | (a->reversing ^ was->reversing)) & ENGINES_KNOWN) != 0;
    if (!all && !lit && !eng && a->gear_down == was->gear_down && a->flaps == was->flaps &&
        a->spoilers == was->spoilers && a->on_ground == was->on_ground)
        return 0;
    buf_puts(b, "{\"config\":{");
    if (all)
        put_bool(b, &n, "is_full_data", 1);
    if (lit) {
        put_name(b, &n, "lights");
        buf_putc(b, '{');
        for (i = 0, k = 0; i < (int)NLIGHTS; i++)
            put_bool(b, &k, lights[i].name, a->lights & lights[i].bit);
        buf_putc(b, '}');
    }
    if (eng) {
        put_name(b, &n, "engines");
        buf_putc(b, '{');
        for (i = 0, k = 0; i < ENGINES_WRITTEN; i++) {
            char name[2];
            int e = 0;
            name[0] = (char)('1' + i);
            name[1] = '\0';
            put_name(b, &k, name);
            buf_putc(b, '{');
            put_bool(b, &e, "on", a->engines & 1u << i);
            put_bool(b, &e, "is_reversing", a->reversing & 1u << i);
            buf_putc(b, '}');
        }
        buf_putc(b, '}');
    }
    if (all || a->gear_down != was->gear_down)
        put_bool(b, &n, "gear_down", a->gear_down);
    if (all || a->flaps != was->flaps) {
        put_name(b, &n, "flaps_pct");
        buf_put_i64(b, a->flaps);
    }
    if (all || a->spoilers != was->spoilers)
        put_bool(b, &n, "spoilers_out", a->spoilers);
    if (all || a->on_ground != was->on_ground)
        put_bool(b, &n, "on_ground", a->on_ground);
    buf_puts(b, "}}");
    return 1;
}

/* ---- the motion state ------------------------------------------------------ */

void v2_acc_from_motion(const v2_motion *m, v2_acc *a)
{
    const v2_discrete *d = &m->disc;
    a->lights = d->lights;
    a->gear_down = (d->config & V2_CFG_GEAR_DOWN) != 0;
    a->spoilers = (d->config & V2_CFG_SPOILERS) != 0;
    a->flaps = d->flaps;
    a->engines = d->engines;
    a->reversing = (d->config & V2_CFG_REVERSERS) ? d->engines : 0;
    a->on_ground = (m->flags & V2_MF_ON_GROUND) != 0;
}

void v2_acc_to_discrete(const v2_acc *a, v2_discrete *d)
{
    d->lights = a->lights;
    d->config = (uint8_t)((a->gear_down ? V2_CFG_GEAR_DOWN : 0u) | (a->spoilers ? V2_CFG_SPOILERS : 0u) |
                          (a->reversing ? V2_CFG_REVERSERS : 0u));
    d->flaps = a->flaps;
    d->engines = a->engines;
}
