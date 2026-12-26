/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Prometheus text exposition (format 0.0.4) and a fixed-bucket histogram.
 *
 * Nothing here is shared between threads: each owner keeps its own
 * counters and histograms and copies them out for rendering.
 */
#ifndef OPENFSD_CORE_METRICS_H
#define OPENFSD_CORE_METRICS_H

#include <stddef.h>

#include "core/buf.h"

#define METRIC_HIST_MAX 16

/* Cumulative counts are computed when rendering; counts[i] holds the
 * observations <= bounds[i] and > bounds[i-1]; counts[n] is the overflow. */
typedef struct {
    const double *bounds; /* ascending upper bounds, static storage */
    size_t n;             /* at most METRIC_HIST_MAX */
    unsigned long long counts[METRIC_HIST_MAX + 1];
    unsigned long long count;
    double sum;
} metric_hist;

void metric_hist_init(metric_hist *h, const double *bounds, size_t n);
void metric_hist_observe(metric_hist *h, double v);

/* Bucket sets (seconds) shared by the server's histograms. */
extern const double METRIC_BUCKETS_LAG[];     /* event-loop and flush lateness */
extern const size_t METRIC_BUCKETS_LAG_N;
extern const double METRIC_BUCKETS_FAST[];    /* short operations: a flush, a store probe */
extern const size_t METRIC_BUCKETS_FAST_N;
extern const double METRIC_BUCKETS_TICK[];    /* snapshot ticks: there are 33 ms for one */
extern const size_t METRIC_BUCKETS_TICK_N;

/* "# HELP name help\n# TYPE name type\n". type: counter, gauge, histogram. */
void prom_head(buf *b, const char *name, const char *type, const char *help);
/* "name{labels} value\n"; labels is "" or `k="v",k2="v2"` (already escaped). */
void prom_u64(buf *b, const char *name, const char *labels, unsigned long long v);
void prom_f64(buf *b, const char *name, const char *labels, double v);
/* A label value with \, " and newlines escaped, between quotes. */
void prom_label_value(buf *b, const char *v);
/* Head plus the _bucket, _sum and _count series. */
void prom_hist(buf *b, const char *name, const char *help, const metric_hist *h);
/* One-sample metrics: head plus a single unlabeled value. */
void prom_counter1(buf *b, const char *name, const char *help, unsigned long long v);
void prom_gauge1(buf *b, const char *name, const char *help, double v);

#endif
