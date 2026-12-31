/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's view model (see model.h). */
#include "gui/model.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "text/gui.h"

#define PI 3.14159265358979323846
#define DEG (PI / 180.0)
#define NM_PER_RAD (180.0 / PI * 60.0)
#define TWO32 4294967296.0

/* ---- text ------------------------------------------------------------------------------ */

void gm_str_init(gm_str *s, char *p, size_t cap)
{
    s->p = p;
    s->cap = cap;
    s->n = 0;
    if (cap > 0)
        p[0] = '\0';
}

void gm_str_putn(gm_str *s, const char *p, size_t n)
{
    size_t room;
    if (s->cap == 0)
        return;
    room = s->cap - 1u - s->n;
    if (n > room)
        n = room;
    if (n > 0) {
        memcpy(s->p + s->n, p, n);
        s->n += n;
    }
    s->p[s->n] = '\0';
}

void gm_str_puts(gm_str *s, const char *z) { gm_str_putn(s, z, strlen(z)); }
void gm_str_putc(gm_str *s, char c) { gm_str_putn(s, &c, 1); }

void gm_str_u64(gm_str *s, uint64_t v)
{
    char t[24];
    size_t i = sizeof t;
    do {
        t[--i] = (char)('0' + (int)(v % 10u));
        v /= 10u;
    } while (v > 0);
    gm_str_putn(s, t + i, sizeof t - i);
}

void gm_str_i64(gm_str *s, int64_t v)
{
    if (v < 0) {
        gm_str_putc(s, '-');
        gm_str_u64(s, (uint64_t)(-(v + 1)) + 1u);
    } else {
        gm_str_u64(s, (uint64_t)v);
    }
}

void gm_str_zpad(gm_str *s, uint64_t v, int width)
{
    char t[24];
    gm_str d;
    int k;
    gm_str_init(&d, t, sizeof t);
    gm_str_u64(&d, v);
    for (k = (int)d.n; k < width; k++)
        gm_str_putc(s, '0');
    gm_str_putn(s, t, d.n);
}

void gm_str_fixed(gm_str *s, double v, int decimals)
{
    static const double tens[] = {1, 10, 100, 1000, 10000, 100000, 1000000};
    double scaled;
    uint64_t whole, frac, mult;
    if (decimals < 0)
        decimals = 0;
    if (decimals > 6)
        decimals = 6;
    if (!(v == v) || v > 9e15 || v < -9e15) {
        gm_str_puts(s, "?");
        return;
    }
    mult = (uint64_t)tens[decimals];
    scaled = floor(fabs(v) * tens[decimals] + 0.5);
    if (v < 0 && scaled > 0)
        gm_str_putc(s, '-');
    whole = (uint64_t)scaled / mult;
    frac = (uint64_t)scaled % mult;
    gm_str_u64(s, whole);
    if (decimals > 0) {
        gm_str_putc(s, '.');
        gm_str_zpad(s, frac, decimals);
    }
}

void gm_str_hex(gm_str *s, uint64_t v, int digits)
{
    static const char hx[] = "0123456789abcdef";
    int i;
    if (digits < 1)
        digits = 1;
    if (digits > 16)
        digits = 16;
    for (i = digits - 1; i >= 0; i--)
        gm_str_putc(s, hx[(v >> (4 * i)) & 15u]);
}

void gm_str_text(gm_str *s, const char *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)p[i];
        gm_str_putc(s, c < 0x20u || c == 0x7fu ? '?' : (char)c);
    }
}

void gm_str_fmt(gm_str *s, const char *fmt, ...)
{
    va_list ap;
    size_t room = s->cap > s->n ? s->cap - s->n : 0, at;
    int n;
    if (room == 0)
        return;
    va_start(ap, fmt);
    n = text_vsnprintf(s->p + s->n, room, fmt, ap);
    va_end(ap);
    if (n < 0) {
        s->p[s->n] = '\0';
        return;
    }
    if ((size_t)n < room) {
        s->n += (size_t)n;
        return;
    }
    for (at = s->cap - 1u; at > s->n && ((unsigned char)s->p[at - 1u] & 0xC0u) == 0x80u; at--) {}
    if (at > s->n) { /* p[at - 1] begins the last character: is all of it there? */
        unsigned char c = (unsigned char)s->p[at - 1u];
        s->n = at - 1u + (c >= 0xF0u ? 4u : c >= 0xE0u ? 3u : c >= 0xC0u ? 2u : 1u) > s->cap - 1u ? at - 1u : s->cap - 1u;
    }
    s->p[s->n] = '\0';
}

void gm_fmt_freq(gm_str *s, uint32_t khz)
{
    gm_str_u64(s, khz / 1000u);
    gm_str_putc(s, '.');
    gm_str_zpad(s, khz % 1000u, 3);
}

int gm_parse_freq(const char *z, uint32_t *khz)
{
    const char *dot = strchr(z, '.');
    uint64_t mhz, frac = 0;
    size_t fn = 0, i;
    if (dot == NULL) {
        if (slice_to_u64(slice_cstr(z), 10, &mhz) != 0 || mhz < 1u || mhz > V2_MAX_FREQ_KHZ)
            return -1;
        if (mhz < 1000u)
            mhz *= 1000u; /* "122" as MHz */
        *khz = (uint32_t)mhz;
        return 0;
    }
    if (slice_to_u64(slice_make(z, (size_t)(dot - z)), 10, &mhz) != 0 || mhz > 999u)
        return -1;
    fn = strlen(dot + 1);
    if (fn == 0 || fn > 3 || slice_to_u64(slice_make(dot + 1, fn), 10, &frac) != 0)
        return -1;
    for (i = fn; i < 3; i++)
        frac *= 10u;
    if (mhz * 1000u + frac < 1u)
        return -1;
    *khz = (uint32_t)(mhz * 1000u + frac);
    return 0;
}

static void copy_z(char *dst, size_t cap, const char *src)
{
    gm_str s;
    gm_str_init(&s, dst, cap);
    gm_str_puts(&s, src);
}

static void copy_slice_text(char *dst, size_t cap, slice v)
{
    gm_str s;
    gm_str_init(&s, dst, cap);
    gm_str_text(&s, v.p, v.n);
}

/* ---- angles and the map ---------------------------------------------------------------- */

double gm_lat_deg(uint32_t lat) { return (double)lat * (360.0 / TWO32) - 90.0; }
double gm_lon_deg(uint32_t lon) { return (double)(int32_t)lon * (360.0 / TWO32); }

uint32_t gm_lat_bin(double deg)
{
    double v = (deg + 90.0) * (TWO32 / 360.0);
    if (v < 0)
        v = 0;
    if (v > (double)V2_LAT_MAX)
        v = (double)V2_LAT_MAX;
    return (uint32_t)v;
}

static double wrap180(double d)
{
    d = fmod(d + 180.0, 360.0);
    if (d < 0)
        d += 360.0;
    return d - 180.0;
}

uint32_t gm_lon_bin(double deg)
{
    double v = wrap180(deg) * (TWO32 / 360.0);
    int64_t i = (int64_t)floor(v + 0.5);
    return (uint32_t)((uint64_t)i & 0xFFFFFFFFu);
}

void gm_view_set_rect(gm_view *v, float x, float y, float w, float h)
{
    v->x = x;
    v->y = y;
    v->w = w > 1.0f ? w : 1.0f;
    v->h = h > 1.0f ? h : 1.0f;
}

static double clamp_ppnm(double p)
{
    return p < GM_PPNM_MIN ? GM_PPNM_MIN : p > GM_PPNM_MAX ? GM_PPNM_MAX : p;
}

void gm_view_init(gm_view *v, double lat, double lon, double range_nm, float w, float h)
{
    memset(v, 0, sizeof *v);
    gm_view_set_rect(v, 0, 0, w, h);
    v->lat0 = lat < -89.0 ? -89.0 : lat > 89.0 ? 89.0 : lat;
    v->lon0 = wrap180(lon);
    if (range_nm < 0.1)
        range_nm = 0.1;
    /* range_nm from the centre to the nearer edge (gm_view_range_nm) */
    if (range_nm < NM_PER_RAD * PI / 2.0)
        range_nm = NM_PER_RAD * sin(range_nm / NM_PER_RAD);
    else
        range_nm = range_nm - NM_PER_RAD * PI / 2.0 + NM_PER_RAD;
    v->ppnm = clamp_ppnm((double)(v->w < v->h ? v->w : v->h) / 2.0 / range_nm);
}

double gm_globe_px(const gm_view *v) { return NM_PER_RAD * v->ppnm; }

int gm_project(const gm_view *v, double lat, double lon, float *x, float *y)
{
    double p0 = v->lat0 * DEG, p = lat * DEG, dl = (lon - v->lon0) * DEG;
    double cosc = sin(p0) * sin(p) + cos(p0) * cos(p) * cos(dl), xr, yr;
    if (cosc < 0.0)
        return -1; /* the far side */
    xr = cos(p) * sin(dl);
    yr = cos(p0) * sin(p) - sin(p0) * cos(p) * cos(dl);
    *x = (float)((double)v->x + (double)v->w / 2.0 + xr * NM_PER_RAD * v->ppnm);
    *y = (float)((double)v->y + (double)v->h / 2.0 - yr * NM_PER_RAD * v->ppnm);
    return 0;
}

int gm_unproject(const gm_view *v, float x, float y, double *lat, double *lon)
{
    double xr = ((double)x - (double)v->x - (double)v->w / 2.0) / v->ppnm / NM_PER_RAD;
    double yr = -((double)y - (double)v->y - (double)v->h / 2.0) / v->ppnm / NM_PER_RAD;
    double rho = sqrt(xr * xr + yr * yr), c, p0 = v->lat0 * DEG, s;
    int rc = 0;
    if (rho < 1e-12) {
        *lat = v->lat0;
        *lon = v->lon0;
        return 0;
    }
    if (rho > 1.0) {
        rc = -1;
        /* off the globe: its edge in that direction */
        xr /= rho;
        yr /= rho;
        rho = 1.0;
    }
    c = asin(rho);
    s = cos(c) * sin(p0) + yr * sin(c) * cos(p0) / rho;
    if (s > 1.0)
        s = 1.0;
    if (s < -1.0)
        s = -1.0;
    *lat = asin(s) / DEG;
    *lon = wrap180(v->lon0 + atan2(xr * sin(c), rho * cos(p0) * cos(c) - yr * sin(p0) * sin(c)) / DEG);
    return rc;
}

void gm_view_pan(gm_view *v, float dx, float dy)
{
    double lat, lon;
    gm_unproject(v, v->x + v->w / 2.0f - dx, v->y + v->h / 2.0f - dy, &lat, &lon);
    v->lat0 = lat < -89.0 ? -89.0 : lat > 89.0 ? 89.0 : lat;
    v->lon0 = lon;
}

void gm_view_zoom(gm_view *v, double factor, float ax, float ay)
{
    double lat, lon, ppnm = clamp_ppnm(v->ppnm * factor);
    double dx = (double)ax - (double)v->x - (double)v->w / 2.0, dy = (double)ay - (double)v->y - (double)v->h / 2.0;
    double d = sqrt(dx * dx + dy * dy);
    int i;
    if (!(factor > 0))
        return;
    /* Off the globe, or near its edge after the zoom, there is no point to
     * hold (or holding it would spin the globe): zoom about the centre. */
    if (d >= 0.95 * NM_PER_RAD * v->ppnm || d >= 0.95 * NM_PER_RAD * ppnm) {
        v->ppnm = ppnm;
        return;
    }
    gm_unproject(v, ax, ay, &lat, &lon);
    v->ppnm = ppnm;
    for (i = 0; i < 8; i++) {
        float px, py;
        if (gm_project(v, lat, lon, &px, &py) != 0)
            break;
        if (fabsf(px - ax) < 0.01f && fabsf(py - ay) < 0.01f)
            break;
        gm_view_pan(v, ax - px, ay - py);
    }
}

double gm_view_radius_nm(const gm_view *v)
{
    double hw = (double)v->w / 2.0, hh = (double)v->h / 2.0, s = sqrt(hw * hw + hh * hh) / v->ppnm;
    return s >= NM_PER_RAD ? NM_PER_RAD * PI / 2.0 : NM_PER_RAD * asin(s / NM_PER_RAD);
}

double gm_view_range_nm(const gm_view *v)
{
    double s = (double)(v->w < v->h ? v->w : v->h) / 2.0 / v->ppnm;
    return s < NM_PER_RAD ? NM_PER_RAD * asin(s / NM_PER_RAD) : s - NM_PER_RAD + NM_PER_RAD * PI / 2.0;
}

int gm_view_whole(const gm_view *v) { return (double)(v->w < v->h ? v->w : v->h) / 2.0 / v->ppnm >= NM_PER_RAD; }

double gm_dist_nm(double lat1, double lon1, double lat2, double lon2)
{
    double p1 = lat1 * DEG, p2 = lat2 * DEG, dp = p2 - p1, dl = (lon2 - lon1) * DEG;
    double a = sin(dp / 2) * sin(dp / 2) + cos(p1) * cos(p2) * sin(dl / 2) * sin(dl / 2);
    if (a > 1.0)
        a = 1.0;
    return 2.0 * atan2(sqrt(a), sqrt(1.0 - a)) * NM_PER_RAD;
}

double gm_bearing_deg(double lat1, double lon1, double lat2, double lon2)
{
    double p1 = lat1 * DEG, p2 = lat2 * DEG, dl = (lon2 - lon1) * DEG;
    double b = atan2(sin(dl) * cos(p2), cos(p1) * sin(p2) - sin(p1) * cos(p2) * cos(dl)) / DEG;
    return b < 0 ? b + 360.0 : b;
}

void gm_destination(double lat, double lon, double bearing_deg, double nm, double *lat2, double *lon2)
{
    double p1 = lat * DEG, d = nm / NM_PER_RAD, b = bearing_deg * DEG;
    double s = sin(p1) * cos(d) + cos(p1) * sin(d) * cos(b), p2;
    if (s > 1.0)
        s = 1.0;
    if (s < -1.0)
        s = -1.0;
    p2 = asin(s);
    *lat2 = p2 / DEG;
    *lon2 = wrap180(lon + atan2(sin(b) * sin(d) * cos(p1), cos(d) - sin(p1) * sin(p2)) / DEG);
}

double gm_grid_step_deg(const gm_view *v)
{
    static const double steps[] = {0.1, 0.25, 0.5, 1, 2, 5, 10, 15, 30};
    size_t i;
    for (i = 0; i < sizeof steps / sizeof steps[0]; i++)
        if (steps[i] * 60.0 * v->ppnm >= 90.0)
            return steps[i];
    return 30.0;
}

double gm_ring_step_nm(const gm_view *v)
{
    static const double steps[] = {0.5, 1, 2, 5, 10, 20, 25, 50, 100, 200, 250, 500, 1000, 2000};
    size_t i;
    for (i = 0; i < sizeof steps / sizeof steps[0]; i++)
        if (steps[i] * v->ppnm >= 70.0)
            return steps[i];
    return 2000.0;
}

/* ---- label placement --------------------------------------------------------------------- */

void gm_label_rect(const gm_label *l, int slot, float gap, float *x, float *y)
{
    switch (slot) {
    case 0: *x = l->x + gap; *y = l->y - gap - l->h; break;
    case 1: *x = l->x + gap * 1.5f; *y = l->y - l->h / 2.0f; break;
    case 2: *x = l->x + gap; *y = l->y + gap; break;
    case 3: *x = l->x - l->w / 2.0f; *y = l->y + gap * 1.5f; break;
    case 4: *x = l->x - gap - l->w; *y = l->y + gap; break;
    case 5: *x = l->x - gap * 1.5f - l->w; *y = l->y - l->h / 2.0f; break;
    case 6: *x = l->x - gap - l->w; *y = l->y - gap - l->h; break;
    default: *x = l->x - l->w / 2.0f; *y = l->y - gap * 1.5f - l->h; break;
    }
}

static float overlap(float ax, float ay, float aw, float ah, float bx, float by, float bw, float bh)
{
    float w = (ax + aw < bx + bw ? ax + aw : bx + bw) - (ax > bx ? ax : bx);
    float h = (ay + ah < by + bh ? ay + ah : by + bh) - (ay > by ? ay : by);
    return w > 0 && h > 0 ? w * h : 0.0f;
}

void gm_place_labels(gm_label *ls, size_t n, float vx, float vy, float vw, float vh, float gap, float sym)
{
    size_t i, j;
    for (i = 0; i < n; i++) {
        gm_label *l = &ls[i];
        float score[GM_LABEL_SLOTS], area = l->w * l->h, hyst = area * 0.2f + 1.0f;
        int s, best = 0;
        for (s = 0; s < GM_LABEL_SLOTS; s++) {
            float x, y, sc = (float)s * 0.5f, inside;
            gm_label_rect(l, s, gap, &x, &y);
            /* labels placed before this one */
            for (j = 0; j < i; j++)
                sc += overlap(x, y, l->w, l->h, ls[j].lx, ls[j].ly, ls[j].w, ls[j].h);
            /* every other symbol */
            for (j = 0; j < n; j++)
                if (j != i)
                    sc += 0.5f * overlap(x, y, l->w, l->h, ls[j].x - sym, ls[j].y - sym, 2 * sym, 2 * sym);
            /* off the viewport counts more than an overlap */
            inside = overlap(x, y, l->w, l->h, vx, vy, vw, vh);
            sc += 2.0f * (area - inside);
            score[s] = sc;
            if (sc < score[best])
                best = s;
        }
        if (l->prev >= 0 && l->prev < GM_LABEL_SLOTS && score[l->prev] <= score[best] + hyst)
            best = l->prev;
        l->slot = best;
        gm_label_rect(l, best, gap, &l->lx, &l->ly);
    }
}

/* ---- the model ------------------------------------------------------------------------------ */

gm_model *gm_new(void)
{
    gm_model *m = calloc(1, sizeof *m);
    if (m == NULL)
        return NULL;
    m->next_query = 1;
    (void)gm_chat_channel(m, GM_CH_SERVER, 0, 0);
    m->active_ch = 0;
    return m;
}

void gm_free(gm_model *m)
{
    if (m == NULL)
        return;
    free(m->tr);
    free(m->idx);
    free(m);
}

static void changed(gm_model *m) { m->changes++; }

void gm_reset_session(gm_model *m)
{
    m->ntr = 0;
    if (m->idx != NULL)
        memset(m->idx, 0, m->idxcap * sizeof *m->idx);
    m->selected = 0;
    memset(m->plans, 0, sizeof m->plans);
    memset(&m->search, 0, sizeof m->search);
    m->st.session = 0;
    m->st.have_rtt = 0;
    m->st.p2p_peers = m->st.p2p_direct = 0;
    changed(m);
}

void gm_log(gm_model *m, uint32_t t_ms, int level, const char *text)
{
    gm_logline *l = &m->log[m->log_head];
    l->t_ms = t_ms;
    l->level = level;
    {
        gm_str s;
        gm_str_init(&s, l->text, sizeof l->text);
        gm_str_text(&s, text, strlen(text));
    }
    m->log_head = (m->log_head + 1u) % GM_LOG_LINES;
    if (m->log_count < GM_LOG_LINES)
        m->log_count++;
    changed(m);
}

const gm_logline *gm_log_at(const gm_model *m, unsigned i)
{
    if (i >= m->log_count)
        return NULL;
    return &m->log[(m->log_head + GM_LOG_LINES - m->log_count + i) % GM_LOG_LINES];
}

/* ---- traffic index -------------------------------------------------------------------------- */

static size_t hslot(uint64_t s, size_t cap)
{
    s ^= s >> 33;
    s *= 0xff51afd7ed558ccdULL;
    s ^= s >> 33;
    return (size_t)(s & (uint64_t)(cap - 1u));
}

static int idx_rebuild(gm_model *m, size_t cap)
{
    uint32_t *n = calloc(cap, sizeof *n);
    size_t i;
    if (n == NULL)
        return -1;
    for (i = 0; i < m->ntr; i++) {
        size_t h = hslot(m->tr[i].session, cap);
        while (n[h] != 0)
            h = (h + 1u) & (cap - 1u);
        n[h] = (uint32_t)(i + 1u);
    }
    free(m->idx);
    m->idx = n;
    m->idxcap = cap;
    return 0;
}

gm_traffic *gm_find(const gm_model *m, uint64_t session)
{
    size_t h;
    if (m->idxcap == 0 || session == 0)
        return NULL;
    h = hslot(session, m->idxcap);
    while (m->idx[h] != 0) {
        gm_traffic *t = &m->tr[m->idx[h] - 1u];
        if (t->session == session)
            return t;
        h = (h + 1u) & (m->idxcap - 1u);
    }
    return NULL;
}

static void idx_insert(gm_model *m, uint64_t session, size_t i)
{
    size_t h = hslot(session, m->idxcap);
    while (m->idx[h] != 0)
        h = (h + 1u) & (m->idxcap - 1u);
    m->idx[h] = (uint32_t)(i + 1u);
}

static size_t idx_slot(const gm_model *m, uint64_t session)
{
    size_t h = hslot(session, m->idxcap);
    while (m->idx[h] != 0 && m->tr[m->idx[h] - 1u].session != session)
        h = (h + 1u) & (m->idxcap - 1u);
    return h;
}

/* Linear probing deletion: shift back the entries that probed past the
 * hole, so every lookup still finds its entry. */
static void idx_remove(gm_model *m, uint64_t session)
{
    size_t mask = m->idxcap - 1u, j = idx_slot(m, session), k = j;
    if (m->idx[j] == 0)
        return;
    for (;;) {
        size_t home;
        k = (k + 1u) & mask;
        if (m->idx[k] == 0)
            break;
        home = hslot(m->tr[m->idx[k] - 1u].session, m->idxcap);
        /* the entry at k may move to j if its home is not in (j, k] */
        if (j <= k ? (home <= j || home > k) : (home <= j && home > k)) {
            m->idx[j] = m->idx[k];
            j = k;
        }
    }
    m->idx[j] = 0;
}

gm_traffic *gm_bind(gm_model *m, const v2c_aircraft *ac)
{
    gm_traffic *t = gm_find(m, ac->session);
    if (t == NULL) {
        if (ac->session == 0)
            return NULL;
        if (m->ntr == m->captr) {
            size_t nc = m->captr ? m->captr * 2u : 64u;
            gm_traffic *n = realloc(m->tr, nc * sizeof *n);
            if (n == NULL)
                return NULL;
            m->tr = n;
            m->captr = nc;
        }
        if ((m->ntr + 1u) * 2u > m->idxcap && idx_rebuild(m, m->idxcap ? m->idxcap * 2u : 128u) != 0)
            return NULL;
        t = &m->tr[m->ntr];
        memset(t, 0, sizeof *t);
        t->session = ac->session;
        t->label_slot = -1;
        idx_insert(m, ac->session, m->ntr);
        m->ntr++;
    }
    t->handle = ac->handle;
    t->kind = ac->kind;
    t->flags = ac->flags;
    t->rating = ac->rating;
    t->cid = ac->cid;
    t->sim_type = ac->sim_type;
    copy_z(t->label, sizeof t->label, ac->label);
    copy_z(t->aircraft, sizeof t->aircraft, ac->aircraft);
    copy_z(t->real_name, sizeof t->real_name, ac->real_name);
    changed(m);
    return t;
}

void gm_unbind(gm_model *m, uint64_t session)
{
    gm_traffic *t = gm_find(m, session);
    size_t i, last;
    if (t == NULL)
        return;
    i = (size_t)(t - m->tr);
    last = m->ntr - 1u;
    idx_remove(m, session);
    if (i != last) {
        m->tr[i] = m->tr[last];
        m->idx[idx_slot(m, m->tr[i].session)] = (uint32_t)(i + 1u);
    }
    m->ntr--;
    changed(m); /* a selection stays: the details pane says it left the view */
}

void gm_pose_to(const v2_pose *p, double *lat, double *lon, double *alt_ft, double *gs_kt, double *trk_deg,
                double *hdg_deg, double *vs_fpm)
{
    double vn = (double)p->vn, ve = (double)p->ve, trk;
    *lat = gm_lat_deg(p->lat);
    *lon = gm_lon_deg(p->lon);
    *alt_ft = (double)p->alt / 30.48;
    *gs_kt = sqrt(vn * vn + ve * ve) / 51.444444;
    trk = atan2(ve, vn) / DEG;
    *trk_deg = trk < 0 ? trk + 360.0 : trk;
    *hdg_deg = (double)p->hdg * (360.0 / 65536.0);
    *vs_fpm = (double)p->vu / 30.48 * 60.0;
}

void gm_set_pose(gm_model *m, uint64_t session, const v2_pose *p, uint8_t mflags, const v2_discrete *disc,
                 uint32_t last_ms)
{
    gm_traffic *t = gm_find(m, session);
    if (t == NULL)
        return;
    gm_pose_to(p, &t->lat, &t->lon, &t->alt_ft, &t->gs_kt, &t->trk_deg, &t->hdg_deg, &t->vs_fpm);
    if (t->gs_kt < 1.0)
        t->trk_deg = t->hdg_deg;
    t->on_ground = (mflags & V2_MF_ON_GROUND) != 0;
    if (disc != NULL) {
        t->squawk = disc->xpdr_code;
        t->xpdr_mode = disc->xpdr_mode;
    }
    if (!t->have_pose || t->last_ms != last_ms)
        t->updates++;
    t->have_pose = 1;
    t->last_ms = last_ms;
}

void gm_name_of(const gm_model *m, uint64_t session, gm_str *out)
{
    const gm_traffic *t = gm_find(m, session);
    size_t i;
    if (session == 0) {
        gm_str_puts(out, "SERVER");
        return;
    }
    if (session == m->st.session && m->st.label[0]) {
        gm_str_puts(out, m->st.label);
        return;
    }
    if (t != NULL) {
        gm_str_puts(out, t->label);
        return;
    }
    for (i = 0; i < m->search.count; i++)
        if (m->search.c[i].session == session) {
            gm_str_puts(out, m->search.c[i].label);
            return;
        }
    gm_str_putc(out, '#');
    gm_str_hex(out, session, 6);
}

void gm_select(gm_model *m, uint64_t session)
{
    if (m->selected != session) {
        m->selected = session;
        changed(m);
    }
}

uint64_t gm_pick(const gm_model *m, float x, float y, float radius)
{
    uint64_t best = 0;
    float bd = radius * radius;
    size_t i;
    for (i = 0; i < m->ntr; i++) {
        const gm_traffic *t = &m->tr[i];
        float dx = t->sx - x, dy = t->sy - y, d = dx * dx + dy * dy;
        if (!t->on_screen)
            continue;
        if (d <= bd) {
            bd = d;
            best = t->session;
        }
    }
    return best;
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; }

static int contains_ci(const char *hay, const char *needle)
{
    size_t i, j, hn = strlen(hay), nn = strlen(needle);
    if (nn == 0)
        return 1;
    for (i = 0; i + nn <= hn; i++) {
        for (j = 0; j < nn && lower((unsigned char)hay[i + j]) == lower((unsigned char)needle[j]); j++) {
        }
        if (j == nn)
            return 1;
    }
    return 0;
}

static const gm_model *sort_model;

static int by_label(const void *a, const void *b)
{
    const gm_traffic *x = &sort_model->tr[*(const size_t *)a], *y = &sort_model->tr[*(const size_t *)b];
    int c = strcmp(x->label, y->label);
    if (c != 0)
        return c;
    return x->session < y->session ? -1 : x->session > y->session;
}

size_t gm_filter(const gm_model *m, const char *filter, size_t *out, size_t cap)
{
    size_t i, n = 0;
    for (i = 0; i < m->ntr && n < cap; i++)
        if (contains_ci(m->tr[i].label, filter) || contains_ci(m->tr[i].aircraft, filter))
            out[n++] = i;
    sort_model = m;
    qsort(out, n, sizeof *out, by_label);
    sort_model = NULL;
    return n;
}

/* ---- flight plans and search ---------------------------------------------------------------- */

gm_plan *gm_plan_find(gm_model *m, uint64_t session)
{
    size_t i;
    for (i = 0; i < GM_PLANS; i++)
        if (m->plans[i].state != GM_PLAN_NONE && m->plans[i].session == session)
            return &m->plans[i];
    return NULL;
}

/* The slot for session: its own, a free one, or the oldest. */
static gm_plan *plan_slot(gm_model *m, uint64_t session)
{
    gm_plan *p = gm_plan_find(m, session), *old = &m->plans[0];
    size_t i;
    if (p != NULL)
        return p;
    for (i = 0; i < GM_PLANS; i++) {
        if (m->plans[i].state == GM_PLAN_NONE) {
            old = &m->plans[i];
            break;
        }
        if ((int32_t)(m->plans[i].at_ms - old->at_ms) < 0)
            old = &m->plans[i];
    }
    memset(old, 0, sizeof *old);
    old->session = session;
    return old;
}

void gm_plan_asked(gm_model *m, uint64_t session, uint32_t t_ms)
{
    gm_plan *p = plan_slot(m, session);
    if (p->state != GM_PLAN_HAVE)
        p->state = GM_PLAN_ASKED;
    p->at_ms = t_ms;
    changed(m);
}

static void plan_store(gm_model *m, const v2_flight_plan *fp, uint32_t t_ms)
{
    gm_plan *p;
    const v2_plan *x = &fp->plan;
    if (fp->subject == 0)
        return;
    p = plan_slot(m, fp->subject);
    p->state = GM_PLAN_HAVE;
    p->at_ms = t_ms;
    p->revision = fp->revision;
    copy_slice_text(p->rules, sizeof p->rules, x->rules);
    copy_slice_text(p->aircraft, sizeof p->aircraft, x->aircraft);
    copy_slice_text(p->tas, sizeof p->tas, x->tas);
    copy_slice_text(p->dep, sizeof p->dep, x->dep);
    copy_slice_text(p->dep_time, sizeof p->dep_time, x->dep_time);
    copy_slice_text(p->act_dep_time, sizeof p->act_dep_time, x->act_dep_time);
    copy_slice_text(p->alt, sizeof p->alt, x->alt);
    copy_slice_text(p->dest, sizeof p->dest, x->dest);
    copy_slice_text(p->hrs_enroute, sizeof p->hrs_enroute, x->hrs_enroute);
    copy_slice_text(p->min_enroute, sizeof p->min_enroute, x->min_enroute);
    copy_slice_text(p->hrs_fuel, sizeof p->hrs_fuel, x->hrs_fuel);
    copy_slice_text(p->min_fuel, sizeof p->min_fuel, x->min_fuel);
    copy_slice_text(p->alternate, sizeof p->alternate, x->alternate);
    copy_slice_text(p->remarks, sizeof p->remarks, x->remarks);
    copy_slice_text(p->route, sizeof p->route, x->route);
    changed(m);
}

uint32_t gm_search_begin(gm_model *m, const char *label)
{
    memset(&m->search, 0, sizeof m->search);
    m->search.state = GM_SEARCH_PENDING;
    m->search.query_id = m->next_query++;
    if (m->next_query == 0)
        m->next_query = 1;
    copy_z(m->search.label, sizeof m->search.label, label);
    changed(m);
    return m->search.query_id;
}

static void search_result(gm_model *m, const v2_label_result *r)
{
    size_t i;
    if (m->search.state != GM_SEARCH_PENDING || r->query_id != m->search.query_id)
        return;
    m->search.state = GM_SEARCH_DONE;
    m->search.count = r->count;
    for (i = 0; i < r->count && i < V2_MAX_CANDIDATES; i++) {
        m->search.c[i].session = r->c[i].session;
        m->search.c[i].kind = r->c[i].kind;
        m->search.c[i].distance_dnm = r->c[i].distance_dnm;
        copy_slice_text(m->search.c[i].label, sizeof m->search.c[i].label, r->c[i].label);
    }
    changed(m);
}

/* ---- chat ------------------------------------------------------------------------------------ */

int gm_chat_channel(gm_model *m, int kind, uint64_t session, uint32_t freq_khz)
{
    int i, free_i = -1, old = -1;
    gm_channel *c;
    for (i = 0; i < GM_CHANNELS; i++) {
        c = &m->ch[i];
        if (!c->used) {
            if (free_i < 0)
                free_i = i;
            continue;
        }
        if (c->kind != kind)
            continue;
        if ((kind == GM_CH_PRIVATE && c->session == session) || (kind == GM_CH_FREQ && c->freq_khz == freq_khz) ||
            (kind != GM_CH_PRIVATE && kind != GM_CH_FREQ))
            return i;
    }
    if (free_i < 0) {
        /* full: reuse the quietest channel that is neither the server's
         * nor the one on the screen */
        for (i = 1; i < GM_CHANNELS; i++) {
            if (i == m->active_ch)
                continue;
            if (old < 0 || (int32_t)(m->ch[i].last_ms - m->ch[old].last_ms) < 0)
                old = i;
        }
        if (old < 0)
            return -1;
        free_i = old;
    }
    c = &m->ch[free_i];
    memset(c, 0, sizeof *c);
    c->used = 1;
    c->kind = kind;
    c->session = kind == GM_CH_PRIVATE ? session : 0;
    c->freq_khz = kind == GM_CH_FREQ ? freq_khz : 0;
    {
        gm_str s;
        gm_str_init(&s, c->title, sizeof c->title);
        switch (kind) {
        case GM_CH_SERVER: gm_str_puts(&s, T(gui_map_channel_server)); break;
        case GM_CH_PRIVATE: gm_name_of(m, session, &s); break;
        case GM_CH_FREQ: gm_fmt_freq(&s, freq_khz); break;
        case GM_CH_BROADCAST: gm_str_puts(&s, T(gui_map_channel_broadcast)); break;
        case GM_CH_ATC: gm_str_puts(&s, T(gui_map_channel_atc)); break;
        default: gm_str_puts(&s, T(gui_map_channel_nearby)); break;
        }
    }
    changed(m);
    return free_i;
}

int gm_chat_route(gm_model *m, const v2_text *t, uint64_t own, int outgoing)
{
    size_t i;
    if (!outgoing && t->from == 0)
        return gm_chat_channel(m, GM_CH_SERVER, 0, 0);
    switch (t->to.kind) {
    case V2_DEST_SESSION: {
        uint64_t peer = outgoing ? t->to.session : t->from;
        if (peer == 0 || peer == own)
            return gm_chat_channel(m, GM_CH_SERVER, 0, 0);
        return gm_chat_channel(m, GM_CH_PRIVATE, peer, 0);
    }
    case V2_DEST_FREQUENCY:
        if (t->to.nfreq == 0)
            return -1;
        /* a channel already open for one of its frequencies, else the first */
        for (i = 0; i < t->to.nfreq && i < V2_MAX_FREQS; i++) {
            int k;
            for (k = 0; k < GM_CHANNELS; k++)
                if (m->ch[k].used && m->ch[k].kind == GM_CH_FREQ && m->ch[k].freq_khz == t->to.freq_khz[i])
                    return k;
        }
        return gm_chat_channel(m, GM_CH_FREQ, 0, t->to.freq_khz[0]);
    case V2_DEST_ALL:
    case V2_DEST_SUPERVISORS:
    case V2_DEST_ALL_ATC:
    case V2_DEST_ALL_PILOTS: return gm_chat_channel(m, GM_CH_BROADCAST, 0, 0);
    case V2_DEST_ATC_CHAT: return gm_chat_channel(m, GM_CH_ATC, 0, 0);
    case V2_DEST_ATC_NEARBY:
    case V2_DEST_NEARBY: return gm_chat_channel(m, GM_CH_NEARBY, 0, 0);
    case V2_DEST_SERVER: return gm_chat_channel(m, GM_CH_SERVER, 0, 0);
    default: return -1;
    }
}

void gm_chat_add(gm_model *m, int ch, uint32_t t_ms, uint64_t from, int outgoing, const char *who, const char *text,
                 size_t n)
{
    gm_channel *c;
    gm_line *l;
    gm_str s;
    if (ch < 0 || ch >= GM_CHANNELS || !m->ch[ch].used)
        return;
    c = &m->ch[ch];
    l = &c->lines[c->head];
    l->t_ms = t_ms;
    l->from = from;
    l->outgoing = outgoing;
    copy_z(l->who, sizeof l->who, who);
    gm_str_init(&s, l->text, sizeof l->text);
    gm_str_text(&s, text, n);
    c->head = (c->head + 1u) % GM_CHAN_LINES;
    if (c->count < GM_CHAN_LINES)
        c->count++;
    c->last_ms = t_ms;
    if (!outgoing && ch != m->active_ch)
        c->unread++;
    changed(m);
}

const gm_line *gm_chat_line(const gm_model *m, int ch, unsigned i)
{
    const gm_channel *c;
    if (ch < 0 || ch >= GM_CHANNELS)
        return NULL;
    c = &m->ch[ch];
    if (!c->used || i >= c->count)
        return NULL;
    return &c->lines[(c->head + GM_CHAN_LINES - c->count + i) % GM_CHAN_LINES];
}

void gm_chat_open(gm_model *m, int ch)
{
    if (ch < 0 || ch >= GM_CHANNELS || !m->ch[ch].used)
        return;
    m->active_ch = ch;
    m->ch[ch].unread = 0;
    changed(m);
}

int gm_chat_dest(const gm_model *m, int ch, v2_dest *out)
{
    const gm_channel *c;
    if (ch < 0 || ch >= GM_CHANNELS || !m->ch[ch].used)
        return -1;
    c = &m->ch[ch];
    memset(out, 0, sizeof *out);
    switch (c->kind) {
    case GM_CH_PRIVATE:
        out->kind = V2_DEST_SESSION;
        out->session = c->session;
        return 0;
    case GM_CH_FREQ:
        out->kind = V2_DEST_FREQUENCY;
        out->nfreq = 1;
        out->freq_khz[0] = c->freq_khz;
        return 0;
    case GM_CH_BROADCAST: out->kind = V2_DEST_ALL; return 0;
    case GM_CH_ATC: out->kind = V2_DEST_ATC_CHAT; return 0;
    case GM_CH_NEARBY: out->kind = V2_DEST_NEARBY; return 0;
    default: return -1;
    }
}

/* ---- events ----------------------------------------------------------------------------------- */

void gm_map_title(char *out, size_t cap, const char *callsign, const char *network)
{
    if (network[0])
        (void)text_snprintf(out, cap, T(gui_map_title), callsign, network);
    else
        (void)text_snprintf(out, cap, T(gui_map_title_alone), callsign);
}

void gm_connecting(gm_model *m, const char *server, const char *label)
{
    gm_reset_session(m);
    m->st.state = GM_CONNECTING;
    m->st.reason[0] = '\0';
    m->st.need_password = 0;
    copy_z(m->st.server, sizeof m->st.server, server);
    copy_z(m->st.label, sizeof m->st.label, label);
    changed(m);
}

void gm_disconnected(gm_model *m, const char *why)
{
    gm_reset_session(m);
    m->st.state = GM_OFFLINE;
    copy_z(m->st.reason, sizeof m->st.reason, why ? why : "");
    changed(m);
}

static void on_text(gm_model *m, const v2_text *t, uint32_t t_ms)
{
    char who[24];
    gm_str s;
    int ch = gm_chat_route(m, t, m->st.session, 0);
    gm_str_init(&s, who, sizeof who);
    gm_name_of(m, t->from, &s);
    gm_chat_add(m, ch, t_ms, t->from, 0, who, t->text.p, t->text.n);
}

static void on_error(gm_model *m, const v2_error *e, uint32_t t_ms)
{
    char line[GM_LOG_LEN];
    gm_str s;
    const char *name = v2_error_name(e->code);
    if (e->code == V2_EC_NO_FLIGHT_PLAN && e->subject != 0) {
        gm_plan *p = plan_slot(m, e->subject);
        p->state = GM_PLAN_MISSING;
        p->at_ms = t_ms;
    }
    gm_str_init(&s, line, sizeof line);
    if (e->message.n > 0) {
        char said[GM_LOG_LEN];
        gm_str q;
        gm_str_init(&q, said, sizeof said);
        gm_str_text(&q, e->message.p, e->message.n);
        if (name != NULL)
            gm_str_fmt(&s, T(gui_map_events_server_error_said), name, said);
        else
            gm_str_fmt(&s, T(gui_map_events_server_error_unknown_said), said);
    } else if (name != NULL)
        gm_str_fmt(&s, T(gui_map_events_server_error), name);
    else
        gm_str_puts(&s, T(gui_map_events_server_error_unknown));
    gm_log(m, t_ms, e->code == V2_EC_NO_FLIGHT_PLAN ? 0 : 1, line);
}

void gm_on_message(gm_model *m, const v2_msg *msg, uint32_t t_ms)
{
    switch (msg->type) {
    case V2_MSG_TEXT: on_text(m, &msg->u.text, t_ms); break;
    case V2_MSG_FLIGHT_PLAN: plan_store(m, &msg->u.fp, t_ms); break;
    case V2_MSG_LABEL_RESULT: search_result(m, &msg->u.result); break;
    case V2_MSG_ERROR: on_error(m, &msg->u.error, t_ms); break;
    case V2_MSG_SERVER_NOTICE: {
        int ch = gm_chat_channel(m, GM_CH_SERVER, 0, 0);
        gm_chat_add(m, ch, t_ms, 0, 0, "SERVER", msg->u.notice.text.p, msg->u.notice.text.n);
        break;
    }
    case V2_MSG_ATC_CONFIG: {
        gm_traffic *t = gm_find(m, msg->u.atc_config.from);
        size_t i;
        if (t == NULL)
            break;
        t->facility = msg->u.atc_config.facility;
        t->range_nm = msg->u.atc_config.range_nm;
        t->nfreq = msg->u.atc_config.nfreq <= V2_MAX_FREQS ? msg->u.atc_config.nfreq : (uint8_t)V2_MAX_FREQS;
        for (i = 0; i < t->nfreq; i++)
            t->freq_khz[i] = msg->u.atc_config.freq_khz[i];
        changed(m);
        break;
    }
    case V2_MSG_DEVICE_KEY_RESULT:
        if (msg->u.device_key_result.result == V2_EC_OK) {
            m->st.device_registered = 1;
            gm_log(m, t_ms, 0, T(gui_map_events_key_registered));
        } else {
            const char *name = v2_error_name(msg->u.device_key_result.result);
            char line[GM_LOG_LEN];
            gm_str s;
            gm_str_init(&s, line, sizeof line);
            if (name != NULL)
                gm_str_fmt(&s, T(gui_map_events_key_refused), name);
            else
                gm_str_puts(&s, T(gui_map_events_key_refused_unknown));
            gm_log(m, t_ms, 1, line);
        }
        changed(m);
        break;
    default: break;
    }
}

void gm_on_event(gm_model *m, const v2c_event *ev, uint32_t t_ms)
{
    char line[GM_LOG_LEN], id[24];
    gm_str s, hex;
    gm_str_init(&s, line, sizeof line);
    switch (ev->type) {
    case V2C_EV_ONLINE:
        if (ev->quiet && m->st.state == GM_ONLINE) { /* the server was started again, or moved: no news for anybody */
            m->st.session = ev->session;
            break;
        }
        m->st.state = GM_ONLINE;
        m->st.reason[0] = '\0';
        m->st.need_password = 0;
        m->st.session = ev->session;
        m->st.auth = ev->code;
        if (ev->resumed)
            m->st.resumes++;
        else
            m->st.logins++;
        if (ev->code == V2_AUTH_DEVICE)
            m->st.device_registered = 1;
        gm_str_init(&hex, id, sizeof id);
        gm_str_hex(&hex, ev->session, 16);
        if (ev->code == V2_AUTH_DEVICE)
            gm_str_fmt(&s, ev->resumed ? T(gui_map_events_resumed_key) : T(gui_map_events_online_key), m->st.label, id);
        else
            gm_str_fmt(&s, ev->resumed ? T(gui_map_events_resumed) : T(gui_map_events_online), m->st.label, id);
        gm_log(m, t_ms, 0, line);
        break;
    case V2C_EV_LOGIN_FAILED:
        m->st.state = GM_FAILED;
        m->st.refused = 1;
        gm_str_init(&s, m->st.reason, sizeof m->st.reason);
        {
            /* the server's own words; the code's name only when it has none */
            const char *name = v2_error_name(ev->code);
            if (ev->text != NULL && ev->text[0]) {
                gm_str_text(&s, ev->text, strlen(ev->text));
            } else if (name != NULL)
                gm_str_fmt(&s, T(gui_map_events_refused_code), name);
            else
                gm_str_puts(&s, T(gui_map_events_refused));
        }
        gm_str_init(&s, line, sizeof line);
        gm_str_fmt(&s, T(gui_map_events_login_failed), m->st.reason);
        gm_log(m, t_ms, 2, line);
        gm_reset_session(m);
        break;
    case V2C_EV_MESSAGE:
        if (ev->msg != NULL)
            gm_on_message(m, ev->msg, t_ms);
        break;
    case V2C_EV_BIND:
        if (ev->ac != NULL)
            (void)gm_bind(m, ev->ac);
        break;
    case V2C_EV_UNBIND:
        if (ev->ac != NULL)
            gm_unbind(m, ev->ac->session);
        break;
    case V2C_EV_STATE: break; /* positions come with the frame (gm_set_pose) */
    case V2C_EV_DEMAND: break;
    case V2C_EV_OFFLINE:
        m->st.drops += m->st.state == GM_ONLINE;
        m->st.state = ev->code ? GM_RECONNECTING : GM_FAILED;
        m->st.have_rtt = 0;
        gm_str_init(&s, m->st.reason, sizeof m->st.reason);
        gm_str_text(&s, ev->text ? ev->text : "", ev->text ? strlen(ev->text) : 0u);
        if (s.n == 0)
            gm_str_puts(&s, ev->code ? T(gui_map_events_lost) : T(gui_map_events_unreachable));
        gm_str_init(&s, line, sizeof line);
        gm_str_fmt(&s, ev->code ? T(gui_map_events_offline_retry) : T(gui_map_events_offline), m->st.reason);
        gm_log(m, t_ms, ev->code ? 1 : 2, line);
        break;
    case V2C_EV_KILLED:
        m->st.state = GM_FAILED;
        gm_str_init(&s, m->st.reason, sizeof m->st.reason);
        if (ev->text != NULL && ev->text[0]) {
            char said[sizeof m->st.reason];
            gm_str q;
            gm_str_init(&q, said, sizeof said);
            gm_str_text(&q, ev->text, strlen(ev->text));
            gm_str_fmt(&s, T(gui_map_events_disconnected_said), said);
        } else
            gm_str_puts(&s, T(gui_map_events_disconnected));
        gm_log(m, t_ms, 2, m->st.reason);
        gm_reset_session(m);
        break;
    case V2C_EV_FAILOVER:
        m->st.failovers++;
        m->st.state = GM_RECONNECTING;
        gm_str_fmt(&s, T(gui_map_events_failover), (ev->code >= 0 ? ev->code : 0) + 1);
        gm_log(m, t_ms, 1, line);
        break;
    case V2C_EV_DEVICE_REFUSED:
        m->st.device_registered = 0;
        gm_log(m, t_ms, 1, T(gui_map_events_key_unknown));
        break;
    case V2C_EV_PEER:
        gm_str_init(&hex, id, sizeof id);
        gm_str_hex(&hex, ev->session, 16);
        gm_str_fmt(&s, T(gui_map_events_peer), id, ev->text ? ev->text : "");
        gm_log(m, t_ms, 0, line);
        break;
    case V2C_EV_TOKEN: break;
    default: break;
    }
    /* A newer state alone changes nothing on the screen: the shown pose
     * moves with the frame (gm_set_pose), paced by gm_anim_interval_ms. */
    if (ev->type != V2C_EV_STATE && ev->type != V2C_EV_DEMAND && ev->type != V2C_EV_TOKEN)
        changed(m);
}

int gm_anim_interval_ms(const gm_model *m, const gm_view *v)
{
    double fastest = 0; /* px/s */
    size_t i;
    for (i = 0; i < m->ntr; i++) {
        const gm_traffic *t = &m->tr[i];
        double pxs;
        if (!t->have_pose || !t->on_screen)
            continue;
        pxs = (t->gs_kt / 3600.0) * v->ppnm;
        if (pxs > fastest)
            fastest = pxs;
    }
    if (fastest <= 1e-6)
        return -1;
    {
        double ms = 500.0 / fastest; /* half a pixel */
        if (ms < 16.0)
            ms = 16.0;
        if (ms > 1000.0)
            ms = 1000.0;
        return (int)ms;
    }
}

#define PACE_FRAMES 10u
#define PACE_SLOW_S 0.2

void gm_pace_add(gm_pace *p, double took_s)
{
    if (took_s < 0.0)
        return;
    if (p->n < PACE_FRAMES)
        p->n++;
    p->avg += (took_s - p->avg) / (double)p->n;
}

double gm_pace_gap(const gm_pace *p, double frame_s) { return 2.0 * p->avg > frame_s ? 2.0 * p->avg : frame_s; }

int gm_pace_slow(const gm_pace *p) { return p->n >= PACE_FRAMES && p->avg > PACE_SLOW_S; }

void gm_fit(int *at, int *size, int before, int after, int min, int from, int len)
{
    int room = len - before - after;
    if (*size > room)
        *size = room > min ? room : min;
    if (*at + *size + after > from + len)
        *at = from + len - after - *size;
    if (*at - before < from)
        *at = from + before;
}
