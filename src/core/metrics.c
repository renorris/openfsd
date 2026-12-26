/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "core/metrics.h"

#include <string.h>

const double METRIC_BUCKETS_LAG[] = {0.001, 0.0025, 0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1.0, 2.5, 5.0};
const size_t METRIC_BUCKETS_LAG_N = sizeof METRIC_BUCKETS_LAG / sizeof METRIC_BUCKETS_LAG[0];
const double METRIC_BUCKETS_FAST[] = {0.0001, 0.00025, 0.0005, 0.001, 0.0025, 0.005, 0.01,
                                      0.025,  0.05,    0.1,    0.25,  0.5,    1.0,   2.5};
const size_t METRIC_BUCKETS_FAST_N = sizeof METRIC_BUCKETS_FAST / sizeof METRIC_BUCKETS_FAST[0];
const double METRIC_BUCKETS_TICK[] = {0.0005, 0.001, 0.002, 0.003, 0.005, 0.0075, 0.01,
                                      0.015,  0.02,  0.025, 0.033, 0.05,  0.1,    0.25};
const size_t METRIC_BUCKETS_TICK_N = sizeof METRIC_BUCKETS_TICK / sizeof METRIC_BUCKETS_TICK[0];

void metric_hist_init(metric_hist *h, const double *bounds, size_t n)
{
    memset(h, 0, sizeof *h);
    h->bounds = bounds;
    h->n = n > METRIC_HIST_MAX ? METRIC_HIST_MAX : n;
}

void metric_hist_observe(metric_hist *h, double v)
{
    size_t i = 0;
    while (i < h->n && v > h->bounds[i])
        i++;
    h->counts[i]++;
    h->count++;
    h->sum += v;
}

void prom_head(buf *b, const char *name, const char *type, const char *help)
{
    buf_puts(b, "# HELP ");
    buf_puts(b, name);
    buf_putc(b, ' ');
    buf_puts(b, help);
    buf_puts(b, "\n# TYPE ");
    buf_puts(b, name);
    buf_putc(b, ' ');
    buf_puts(b, type);
    buf_putc(b, '\n');
}

static void series(buf *b, const char *name, const char *labels)
{
    buf_puts(b, name);
    if (labels && *labels) {
        buf_putc(b, '{');
        buf_puts(b, labels);
        buf_putc(b, '}');
    }
    buf_putc(b, ' ');
}

void prom_u64(buf *b, const char *name, const char *labels, unsigned long long v)
{
    series(b, name, labels);
    buf_put_u64(b, v);
    buf_putc(b, '\n');
}

/* Integers print as integers; everything else with microsecond precision
 * (no exponent, no locale). */
static void put_f64(buf *b, double v)
{
    if (v != v) {
        buf_puts(b, "NaN");
    } else if (v >= 0 && v < 9.0e15 && v == (double)(unsigned long long)v) {
        buf_put_u64(b, (unsigned long long)v);
    } else if (v < 0 && v > -9.0e15 && v == (double)(long long)v) {
        buf_put_i64(b, (long long)v);
    } else {
        size_t start = b->len;
        buf_put_fixed(b, v, 6);
        /* "0.250000" -> "0.25"; an integer was printed above. */
        while (!b->err && b->len > start + 1 && b->p[b->len - 1] == '0')
            b->len--;
        if (!b->err && b->len > start && b->p[b->len - 1] == '.')
            b->len--;
    }
}

void prom_f64(buf *b, const char *name, const char *labels, double v)
{
    series(b, name, labels);
    put_f64(b, v);
    buf_putc(b, '\n');
}

void prom_label_value(buf *b, const char *v)
{
    buf_putc(b, '"');
    for (; *v; v++) {
        if (*v == '\\' || *v == '"') {
            buf_putc(b, '\\');
            buf_putc(b, *v);
        } else if (*v == '\n') {
            buf_puts(b, "\\n");
        } else {
            buf_putc(b, *v);
        }
    }
    buf_putc(b, '"');
}

void prom_hist(buf *b, const char *name, const char *help, const metric_hist *h)
{
    unsigned long long cum = 0;
    size_t i;
    prom_head(b, name, "histogram", help);
    for (i = 0; i <= h->n; i++) {
        cum += h->counts[i];
        buf_puts(b, name);
        buf_puts(b, "_bucket{le=\"");
        if (i < h->n)
            put_f64(b, h->bounds[i]);
        else
            buf_puts(b, "+Inf");
        buf_puts(b, "\"} ");
        buf_put_u64(b, cum);
        buf_putc(b, '\n');
    }
    buf_puts(b, name);
    buf_puts(b, "_sum ");
    put_f64(b, h->sum);
    buf_putc(b, '\n');
    buf_puts(b, name);
    buf_puts(b, "_count ");
    buf_put_u64(b, h->count);
    buf_putc(b, '\n');
}

void prom_counter1(buf *b, const char *name, const char *help, unsigned long long v)
{
    prom_head(b, name, "counter", help);
    prom_u64(b, name, "", v);
}

void prom_gauge1(buf *b, const char *name, const char *help, double v)
{
    prom_head(b, name, "gauge", help);
    prom_f64(b, name, "", v);
}
