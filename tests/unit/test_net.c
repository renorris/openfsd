#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "net/loop.h"
#include "net/sock.h"
#include "net/workers.h"

typedef struct {
    sock_t listener, server_side;
    char got[64];
    size_t got_len;
    int accepted;
} echo_state;

static void on_client_readable(loop *l, sock_t s, unsigned ev, void *ud)
{
    echo_state *st = ud;
    long r;
    (void)ev;
    r = sock_recv(s, st->got + st->got_len, sizeof st->got - st->got_len);
    if (r > 0) {
        st->got_len += (size_t)r;
        (void)sock_send(s, st->got, st->got_len); /* echo back */
    } else if (r == 0 || r == -2) {
        loop_remove(l, s);
    }
}

static void on_accept(loop *l, sock_t s, unsigned ev, void *ud)
{
    echo_state *st = ud;
    sock_t c;
    char ip[64];
    (void)ev;
    c = sock_accept(s, ip, sizeof ip);
    if (c == SOCK_INVALID)
        return;
    T_EQ_STR(ip, "127.0.0.1");
    st->server_side = c;
    st->accepted = 1;
    loop_add(l, c, LOOP_READ, on_client_readable, st);
}

static void test_loop_echo(void)
{
    loop *l = loop_new();
    echo_state st;
    int port = 0, i;
    sock_t cli;
    char back[64];
    long r = -1;

    T_CASE("loop accept + echo over loopback");
    memset(&st, 0, sizeof st);
    st.listener = sock_listen("127.0.0.1:0", 16, &port);
    T_ASSERT(st.listener != SOCK_INVALID);
    T_ASSERT(port > 0);
    T_EQ_INT(loop_add(l, st.listener, LOOP_READ, on_accept, &st), 0);
    cli = sock_connect_loopback(port);
    T_ASSERT(cli != SOCK_INVALID);
    for (i = 0; i < 50 && !st.accepted; i++)
        loop_run_once(l, 100);
    T_EQ_INT(st.accepted, 1);
    T_EQ_INT(sock_send(cli, "$PIA:B:1\r\n", 10), 10);
    for (i = 0; i < 50 && st.got_len < 10; i++)
        loop_run_once(l, 100);
    T_EQ_MEM(st.got, st.got_len, "$PIA:B:1\r\n");
    sock_set_nonblocking(cli);
    for (i = 0; i < 50 && r <= 0; i++) {
        r = sock_recv(cli, back, sizeof back);
        if (r <= 0)
            loop_run_once(l, 20);
    }
    T_EQ_MEM(back, r > 0 ? (size_t)r : 0, "$PIA:B:1\r\n");

    T_CASE("loop remove during dispatch");
    loop_remove(l, st.server_side);
    loop_remove(l, st.listener);
    T_EQ_INT(loop_run_once(l, 0), 0);

    sock_close(cli);
    sock_close(st.server_side);
    sock_close(st.listener);
    loop_free(l);
}

typedef struct {
    job base; /* must be first */
    int input, output;
    int *delivered;
} square_job;

static void square_run(job *j)
{
    square_job *s = (square_job *)j;
    s->output = s->input * s->input;
}

static void square_done(job *j)
{
    square_job *s = (square_job *)j;
    *s->delivered += s->output;
    free(s);
}

static void test_workers(void)
{
    loop *l = loop_new();
    workers *w;
    int delivered = 0, i, want = 0;

    T_CASE("workers run jobs and deliver on the loop");
    w = workers_start(l, 4);
    T_ASSERT(w != NULL);
    if (w == NULL) {
        loop_free(l);
        return;
    }
    for (i = 1; i <= 100; i++) {
        square_job *s = calloc(1, sizeof *s);
        s->base.run = square_run;
        s->base.done = square_done;
        s->input = i;
        s->delivered = &delivered;
        want += i * i;
        workers_submit(w, &s->base);
    }
    for (i = 0; i < 200 && delivered != want; i++)
        loop_run_once(l, 50);
    T_EQ_INT(delivered, want);
    workers_stop(w);
    loop_free(l);
}

void suite_net(void)
{
    T_CASE("sock_global_init");
    T_EQ_INT(sock_global_init(), 0);
    test_loop_echo();
    test_workers();
}
