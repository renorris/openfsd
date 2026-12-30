/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The circle the traffic map asks for (see scope.h). */
#include "gui/scope.h"

#include <math.h>
#include <string.h>

#define CLOSE 1.1          /* the circle of a map at rest, in radii of the map */
#define WIDE 2.0           /* and of one that moves: room for the next steps */
#define ASK_US 250000u     /* at most four changes a second */
#define REST_US 3000000u   /* without a zoom, before the circle gets smaller */
#define OWN_US 200000u     /* the position goes to the client core's filter this often */

void gscope_reset(gscope *s) { memset(s, 0, sizeof *s); }

static int send_radius(gscope *s, v2c *c, uint32_t nm)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_ATC_CONFIG);
    m.u.atc_config.facility = 0; /* OBS */
    m.u.atc_config.range_nm = nm;
    if (v2c_send(c, &m) != 0)
        return -1;
    s->nm = nm;
    return 0;
}

static int send_centre(gscope *s, v2c *c, double lat, double lon)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_VIS_CENTER);
    m.u.vis_center.index = 0;
    m.u.vis_center.lat_e7 = (int32_t)(lat * 1e7);
    m.u.vis_center.lon_e7 = (int32_t)(lon * 1e7);
    if (v2c_send(c, &m) != 0)
        return -1;
    s->lat = lat;
    s->lon = lon;
    s->own_at = 0; /* the position too, now */
    s->own_moved = 1;
    return 0;
}

/* In the order that keeps both the old and the new circle covered. What
 * could not be sent is not noted, so the next frames try it again. */
static void ask(gscope *s, v2c *c, const gm_view *v, double radius, uint64_t now)
{
    uint32_t nm = (uint32_t)ceil(fmin(fmax(radius, GSC_MIN_NM), GSC_MAX_NM));
    int moved = !s->asked || gm_dist_nm(s->lat, s->lon, v->lat0, v->lon0) > 0;
    s->asked_at = now;
    if (nm > s->nm && send_radius(s, c, nm) != 0)
        return;
    if (moved && send_centre(s, c, v->lat0, v->lon0) != 0)
        return;
    s->asked = 1;
    if (nm < s->nm)
        (void)send_radius(s, c, nm);
}

/* The map has not been zoomed for a while: does a smaller circle do, or one
 * with the map in its middle? */
static void settle(gscope *s, v2c *c, const gm_view *v, double off, uint64_t now)
{
    int still = now - s->moved_at >= REST_US;
    double want = s->map_nm * (still ? CLOSE : WIDE);
    v2_motion own;
    /* Servers that share their aircraft go by the position they have, so
     * the circle holds the map from there too: smaller once a new one is
     * there. */
    if (v2c_own_arrived(c, &own) == 0)
        want = fmax(want, s->map_nm + gm_dist_nm(gm_lat_deg(own.lat), gm_lon_deg(own.lon), v->lat0, v->lon0));
    want = fmax(want, GSC_MIN_NM);
    if ((double)s->nm > want * 7.0 / 6.0 || (still && off > (double)s->nm / 6.0))
        ask(s, c, v, fmin(want, (double)s->nm), now);
}

void gscope_frame(gscope *s, v2c *c, const gm_view *v, uint64_t now)
{
    double r = gm_view_radius_nm(v);
    /* A map wider than the server allows: as much of its middle as can be. */
    double need = fmin(r, GSC_MAX_NM / CLOSE);
    if (fabs(r - s->map_nm) > 0)
        s->zoomed_at = s->moved_at = now;
    if (fabs(v->lat0 - s->map_lat) > 0 || fabs(v->lon0 - s->map_lon) > 0)
        s->moved_at = now;
    s->map_nm = r;
    s->map_lat = v->lat0;
    s->map_lon = v->lon0;
    if (s->asked_at == 0 || now - s->asked_at >= ASK_US) {
        double off = s->asked ? gm_dist_nm(s->lat, s->lon, v->lat0, v->lon0) : 0;
        if (!s->asked)
            ask(s, c, v, r * CLOSE, now);
        else if (off + need > (double)s->nm)
            ask(s, c, v, fmax(need * WIDE, (double)s->nm), now);
        else if (now - s->zoomed_at >= REST_US && now - s->asked_at >= REST_US)
            settle(s, c, v, off, now);
    }
    if (s->asked && (s->own_at == 0 || now - s->own_at >= OWN_US)) {
        /* Where the observer looks from: the circle's centre, standing still. */
        v2_motion own;
        memset(&own, 0, sizeof own);
        own.kind = V2_MODEL_STATIC;
        own.lat = gm_lat_bin(s->lat);
        own.lon = gm_lon_bin(s->lon);
        /* Moved, not driven: without the flag the core's filter, which may
         * have to wait for seconds, can send the old place once more. */
        own.flags = (uint8_t)(V2_MF_ON_GROUND | (s->own_moved ? V2_MF_TELEPORT : 0u));
        if (v2c_set_own(c, &own, now) >= 0)
            s->own_moved = 0;
        s->own_at = now;
    }
}
