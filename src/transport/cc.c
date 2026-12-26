/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Congestion control: a compact BBR (v1-style) model.
 *
 * The sender estimates the bottleneck bandwidth (windowed max of delivery
 * rate samples over 10 round trips) and the path's minimum RTT (10 s
 * window). It paces at gain x bandwidth and keeps at most cwnd_gain x BDP in
 * flight, so the bottleneck queue stays near one BDP whatever the buffer
 * size: delay-based, not loss-based. Loss does not shrink the window; it
 * only shows up as lower delivery rates.
 *
 * Modes: STARTUP (gain 2.89 until bandwidth stops growing 25% per round for
 * three rounds), DRAIN (drain the startup queue), PROBE_BW (gain cycle
 * 1.25, 0.75, 1 x 6, one phase per min RTT), PROBE_RTT (every 10 s without
 * a new min RTT: window of 4 packets for 200 ms). Most v2 traffic is
 * app-limited; app-limited samples only ever raise the estimate.
 *
 * On top: a pacing token bucket (burst of two packets or 1 ms at the pacing
 * rate) and the hard per-connection budget bucket (burst of 100 ms at the
 * budget, at least two packets). Integer arithmetic throughout; gains are in
 * 1/256 units.
 *
 * Voice packets (voice.c) are not part of the model. They are
 * charged to the budget and to nothing else: not to the window or pacing,
 * which they do not wait for, and they give no delivery rate samples. A
 * voice stream is a few KB/s with an ACK every 500 ms; each such ACK would
 * begin a round, and ten rounds of tiny samples push the real estimate out
 * of the bandwidth filter and shrink the window to its minimum, although
 * the path has not changed. Their loss is not reported here either: loss
 * would not shrink the window, but it is not lost data, so it does not
 * belong in `lost`.
 */
#include "transport/internal.h"

enum { M_STARTUP, M_DRAIN, M_PROBE_BW, M_PROBE_RTT };

#define GAIN_UNIT 256u
#define HIGH_GAIN 739u /* 2.885 */
#define DRAIN_GAIN 89u /* 1 / 2.885 */
#define INIT_CWND (10u * TP_MSS)
#define MIN_CWND (4u * TP_MSS)
#define MIN_RTT_WINDOW_US (10u * TP_US)
#define PROBE_RTT_US 200000u
#define DEFAULT_RTT_US 100000u

static const unsigned CYCLE[8] = {320, 192, 256, 256, 256, 256, 256, 256};

static uint64_t mul_div(uint64_t a, uint64_t b, uint64_t d)
{
    /* a * b / d without overflow for the magnitudes used here (rates up to
     * ~2^40 B/s, times up to ~2^34 us). */
    if (d == 0)
        return 0;
    if (a != 0 && b > UINT64_MAX / a)
        return (a / d) * b + ((a % d) * b) / d;
    return a * b / d;
}

static uint64_t rtt_for_model(const tp_cc *cc)
{
    if (cc->min_rtt != UINT64_MAX)
        return cc->min_rtt ? cc->min_rtt : 1;
    return cc->srtt_hint ? cc->srtt_hint : DEFAULT_RTT_US;
}

static uint64_t bdp(const tp_cc *cc, unsigned gain)
{
    return mul_div(mul_div(cc->btl_bw, rtt_for_model(cc), TP_US), gain, GAIN_UNIT);
}

static unsigned pacing_gain(const tp_cc *cc)
{
    switch (cc->mode) {
    case M_STARTUP: return HIGH_GAIN;
    case M_DRAIN: return DRAIN_GAIN;
    case M_PROBE_BW: return CYCLE[cc->cycle_idx];
    default: return GAIN_UNIT;
    }
}

static void set_rates(tp_cc *cc)
{
    uint64_t rate, floor_rate;
    unsigned cwnd_gain = cc->mode == M_PROBE_BW ? 2u * GAIN_UNIT : HIGH_GAIN;
    if (cc->btl_bw == 0) {
        cc->cwnd = INIT_CWND;
        rate = mul_div(INIT_CWND, (uint64_t)HIGH_GAIN * TP_US, (uint64_t)GAIN_UNIT * rtt_for_model(cc));
    } else {
        cc->cwnd = bdp(cc, cwnd_gain);
        if (cc->cwnd < MIN_CWND)
            cc->cwnd = MIN_CWND;
        rate = mul_div(cc->btl_bw, pacing_gain(cc), GAIN_UNIT);
    }
    if (cc->mode == M_PROBE_RTT)
        cc->cwnd = MIN_CWND;
    /* Never pace slower than the minimum window per round trip. */
    floor_rate = mul_div(MIN_CWND, TP_US, rtt_for_model(cc));
    if (rate < floor_rate)
        rate = floor_rate;
    if (cc->budget_rate && rate > cc->budget_rate)
        rate = cc->budget_rate;
    cc->pacing_rate = rate;
}

void cc_init(tp_cc *cc, uint64_t now, uint64_t budget)
{
    unsigned i;
    cc->delivered = 0;
    cc->delivered_time = now;
    cc->first_sent_time = now;
    cc->lost = 0;
    cc->btl_bw = 0;
    for (i = 0; i < 10; i++)
        cc->bw_slot[i] = 0;
    cc->round_count = 0;
    cc->next_round_delivered = 0;
    cc->min_rtt = UINT64_MAX;
    cc->min_rtt_stamp = now;
    cc->mode = M_STARTUP;
    cc->cycle_idx = 0;
    cc->filled_pipe = 0;
    cc->full_bw_cnt = 0;
    cc->full_bw = 0;
    cc->cycle_stamp = now;
    cc->probe_rtt_done = 0;
    cc->mode_stamp = now;
    cc->budget_rate = budget;
    cc->pace_tokens = 2 * (int64_t)TP_MSS;
    cc->budget_tokens = 2 * (int64_t)TP_MSS;
    cc->pace_stamp = now;
    cc->budget_stamp = now;
    cc->reserve = 0;
    cc->data_at = 0;
    cc->app_limited_until = 0;
    cc->srtt_hint = 0;
    set_rates(cc);
}

static int64_t clamp_add(int64_t tokens, uint64_t rate, uint64_t dt, int64_t cap)
{
    uint64_t add;
    if (dt > TP_US)
        dt = TP_US;
    add = mul_div(rate, dt, TP_US);
    if (add > (uint64_t)INT64_MAX / 2u)
        add = (uint64_t)INT64_MAX / 2u;
    tokens += (int64_t)add;
    return tokens > cap ? cap : tokens;
}

static int64_t pace_cap(const tp_cc *cc)
{
    uint64_t q = cc->pacing_rate / 1000u; /* 1 ms worth */
    if (q < 2u * TP_MSS)
        q = 2u * TP_MSS;
    return (int64_t)q;
}

int64_t cc_budget_cap(uint64_t rate)
{
    uint64_t q = rate / 10u;
    if (q < 2u * TP_MSS)
        q = 2u * TP_MSS;
    return (int64_t)q;
}

static void refill(tp_cc *cc, uint64_t now)
{
    if (now > cc->pace_stamp) {
        cc->pace_tokens = clamp_add(cc->pace_tokens, cc->pacing_rate, now - cc->pace_stamp, pace_cap(cc));
        cc->pace_stamp = now;
    }
    if (cc->budget_rate)
        cc_budget_refill(cc, now, cc->budget_rate, cc_budget_cap(cc->budget_rate));
}

void cc_on_sent(tp_cc *cc, uint64_t now, uint32_t bytes, int data, uint64_t inflight_before, tp_cc_pkt *rec)
{
    refill(cc, now);
    if (data) {
        if (inflight_before == 0) {
            cc->first_sent_time = now;
            cc->delivered_time = now;
        }
        cc->pace_tokens -= (int64_t)bytes;
        cc->data_at = now;
    }
    if (cc->budget_rate)
        cc->budget_tokens -= (int64_t)bytes;
    rec->delivered = cc->delivered;
    rec->delivered_time = cc->delivered_time;
    rec->first_sent_time = cc->first_sent_time;
    rec->time_sent = now;
    rec->size = bytes;
    rec->app_limited = cc->app_limited_until > cc->delivered;
}

void cc_app_limited(tp_cc *cc, uint64_t inflight)
{
    uint64_t m = cc->delivered + inflight;
    cc->app_limited_until = m > 0 ? m : 1;
}

void cc_on_packet_acked(tp_cc *cc, uint64_t now, const tp_cc_pkt *p)
{
    cc->delivered += p->size;
    cc->delivered_time = now;
    if (p->time_sent > cc->first_sent_time)
        cc->first_sent_time = p->time_sent;
}

static void enter_probe_bw(tp_cc *cc, uint64_t now)
{
    cc->mode = M_PROBE_BW;
    cc->cycle_idx = 2; /* start at gain 1, not with a probe */
    cc->cycle_stamp = now;
}

void cc_on_ack(tp_cc *cc, uint64_t now, const tp_cc_pkt *p, uint64_t rtt_sample, uint64_t inflight)
{
    uint64_t send_el, ack_el, interval, rate = 0;
    int round_start = 0;
    unsigned i;

    if (cc->app_limited_until && cc->delivered > cc->app_limited_until)
        cc->app_limited_until = 0;

    /* round counting */
    if (p->delivered >= cc->next_round_delivered) {
        cc->next_round_delivered = cc->delivered;
        cc->round_count++;
        round_start = 1;
        cc->bw_slot[cc->round_count % 10u] = 0;
    }

    /* min RTT */
    if (rtt_sample && (rtt_sample <= cc->min_rtt || now - cc->min_rtt_stamp > MIN_RTT_WINDOW_US)) {
        int expired = cc->min_rtt != UINT64_MAX && now - cc->min_rtt_stamp > MIN_RTT_WINDOW_US;
        cc->min_rtt = rtt_sample;
        cc->min_rtt_stamp = now;
        if (expired && cc->mode != M_PROBE_RTT && cc->filled_pipe) {
            cc->mode = M_PROBE_RTT;
            cc->probe_rtt_done = now + PROBE_RTT_US;
        }
    }

    /* delivery rate sample */
    send_el = p->time_sent > p->first_sent_time ? p->time_sent - p->first_sent_time : 0;
    ack_el = now > p->delivered_time ? now - p->delivered_time : 0;
    interval = send_el > ack_el ? send_el : ack_el;
    if (interval > 0 && cc->delivered > p->delivered &&
        (cc->min_rtt == UINT64_MAX || interval >= cc->min_rtt / 2u))
        rate = mul_div(cc->delivered - p->delivered, TP_US, interval);
    if (rate && (!p->app_limited || rate > cc->btl_bw)) {
        uint64_t *slot = &cc->bw_slot[cc->round_count % 10u];
        if (rate > *slot)
            *slot = rate;
    }
    cc->btl_bw = 0;
    for (i = 0; i < 10; i++)
        if (cc->bw_slot[i] > cc->btl_bw)
            cc->btl_bw = cc->bw_slot[i];

    /* state machine */
    switch (cc->mode) {
    case M_STARTUP:
        if (round_start && !p->app_limited && cc->btl_bw) {
            if (cc->btl_bw >= cc->full_bw + cc->full_bw / 4u) {
                cc->full_bw = cc->btl_bw;
                cc->full_bw_cnt = 0;
            } else if (++cc->full_bw_cnt >= 3) {
                cc->filled_pipe = 1;
                cc->mode = M_DRAIN;
                cc->mode_stamp = now;
            }
        }
        break;
    case M_DRAIN:
        if (inflight <= bdp(cc, GAIN_UNIT))
            enter_probe_bw(cc, now);
        break;
    case M_PROBE_BW:
        if (now - cc->cycle_stamp > rtt_for_model(cc)) {
            cc->cycle_idx = (cc->cycle_idx + 1) % 8;
            cc->cycle_stamp = now;
        }
        break;
    default: /* PROBE_RTT */
        if (now >= cc->probe_rtt_done) {
            cc->min_rtt_stamp = now;
            if (cc->filled_pipe)
                enter_probe_bw(cc, now);
            else
                cc->mode = M_STARTUP;
        }
        break;
    }
    set_rates(cc);
}

void cc_on_lost(tp_cc *cc, uint32_t bytes) { cc->lost += bytes; }

int cc_can_send(tp_cc *cc, uint64_t now, uint64_t inflight)
{
    return cc_ready_at(cc, now, inflight) <= now; /* one answer to both questions */
}

/* When the budget has filled up to `level` again. */
static uint64_t budget_at(const tp_cc *cc, uint64_t now, int64_t level)
{
    if (cc->budget_tokens >= level)
        return now;
    return now + mul_div((uint64_t)(level - cc->budget_tokens), TP_US, cc->budget_rate) + 1u;
}

/* When the budget lets data go. Data leaves the reserve to voice; but voice
 * goes on until the budget is empty, so if there is more of it than the
 * budget holds, the reserve is never full again. Then data has a turn now and
 * then. Such a turn may begin a packet below zero, no lower: voice, which
 * waits for zero, always leaves it that much. */
static uint64_t budget_ready_at(const tp_cc *cc, uint64_t now)
{
    uint64_t at = budget_at(cc, now, cc->reserve);
    if (cc->reserve && at > now) {
        uint64_t every = mul_div(TP_DATA_TURN_SHARE * (uint64_t)TP_MSS, TP_US, cc->budget_rate);
        uint64_t turn = cc->data_at + (every > TP_DATA_TURN_US ? every : TP_DATA_TURN_US);
        uint64_t least = budget_at(cc, now, -(int64_t)TP_MSS);
        if (turn < least)
            turn = least;
        if (turn < at)
            at = turn;
    }
    return at;
}

uint64_t cc_ready_at(tp_cc *cc, uint64_t now, uint64_t inflight)
{
    uint64_t at = now;
    refill(cc, now);
    if (inflight >= cc->cwnd)
        return UINT64_MAX;
    if (cc->pace_tokens < 0 && cc->pacing_rate) {
        uint64_t t = now + mul_div((uint64_t)-cc->pace_tokens, TP_US, cc->pacing_rate) + 1u;
        if (t > at)
            at = t;
    }
    if (cc->budget_rate) {
        uint64_t t = budget_ready_at(cc, now);
        if (t > at)
            at = t;
    }
    return at;
}
