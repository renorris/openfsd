/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Somebody who connects to a v2 server and never logs in: for idle_check.py.
 *
 *     idle-silent openfsd://127.0.0.1:PORT#KEY
 *
 * Says "up" when the connection stands and "closed" when it is over, and ends
 * then: with 0 if both have happened. IPv4 addresses only. */
#include <stdio.h>
#include <string.h>

#include "crypto/keytext.h"
#include "transport/driver.h"

static int up, closed;

static void on_event(void *ud, const tp_event *ev)
{
    (void)ud;
    if (ev->type == TP_EV_ESTABLISHED) {
        up = 1;
        puts("up");
    } else if (ev->type == TP_EV_CLOSED) {
        closed = 1;
        puts("closed");
    }
    fflush(stdout);
}

int main(int argc, char **argv)
{
    joinlink to;
    tp_peer peer;
    tp_config tc;
    udp_sock us;
    loop *l = loop_new();
    tp_endpoint *ep;
    tp_driver *d;
    udp_addr a;
    if (argc != 2 || l == NULL || joinlink_parse(slice_cstr(argv[1]), &to) != 0 ||
        udp_addr_parse(&a, to.host, to.port) != 0 || udp_open(&us, "0.0.0.0", 0, 0) != 0)
        return 2;
    memset(&peer, 0, sizeof peer);
    tp_addr_from_udp(&peer.addr, &a);
    memcpy(peer.pub, to.pub, 32);
    tp_config_default(&tc);
    tc.accept_incoming = 0;
    tc.max_conns = 1;
    tc.on_event = on_event;
    if (noise_keypair_generate(&tc.static_key) != 0 || (ep = tp_endpoint_new(&tc, tp_driver_now())) == NULL ||
        (d = tp_driver_new(l, us, ep)) == NULL ||
        tp_endpoint_connect(ep, tp_driver_now(), &peer, 1, "", 0, NULL, 0, NULL) == NULL)
        return 2;
    do
        tp_driver_service(d);
    while (!closed && loop_run_once(l, tp_driver_timeout_ms(d)) >= 0);
    return !up;
}
