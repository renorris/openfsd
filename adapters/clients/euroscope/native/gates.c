/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* EuroScope glue: the gates.
 *
 * Every way of the program to a connection of its own ends here, for the
 * whole life of the process (client.h, "Gates and passes"): d_ runs while the
 * adapter works, r_ once it is off. The account and the web have theirs in
 * store.c and web.c, the line that logs in has its in out.c.
 *
 * The last one, tcp_open, lies under all the others: the program has a single
 * function that opens an outgoing connection, and it always fails. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <string.h>

#include "glue.h"

int(OAN_THISCALL *o_connect_directly)(void *, void *);
void(OAN_THISCALL *o_dialog_show)(void *);
int(OAN_THISCALL *o_do_connect)(void *, void *);

/* Something that does not exist on openfsd networks; nothing has failed. */
static void not_here(const char *text)
{
    OAN_TRY {
        if (oan_is_home())
            es_say(text);
    } OAN_END;
}

/* Runs the original, which ends in do_connect: without the program's own login token. */
int OAN_THISCALL d_connect_directly(void *st, void *conn)
{
    volatile int go = 0;
    OAN_TRY {
        if (strncmp(es_std((char *)conn + ES_C_REALNAME), "ATCOSim", 7) == 0) {
            es_say("Training sessions are not available on openfsd networks.");
        } else {
            *((uint8_t *)conn + ES_C_TOVATSIM) = 0;
            go = 1;
        }
    } OAN_END;
    return go ? o_connect_directly(st, conn) : 0;
}
int OAN_THISCALL r_connect_directly(void *st, void *conn)
{
    (void)st, (void)conn;
    oan_refused();
    return 0;
}

/* The program would connect now. We log in instead; its own step runs when we are online (session.c). */
int OAN_THISCALL d_do_connect(void *st, void *conn)
{
    (void)conn;
    OAN_TRY {
        es_session_connect(st);
    } OAN_END;
    return 0;
}
int OAN_THISCALL r_do_connect(void *st, void *conn) { return r_connect_directly(st, conn); }

int OAN_THISCALL d_connect_simulator(void *st, void *conn, int a)
{
    (void)st, (void)conn, (void)a;
    not_here("Simulator sessions are not available on openfsd networks.");
    return 0;
}
int OAN_THISCALL r_connect_simulator(void *st, void *conn, int a)
{
    (void)a;
    return r_connect_directly(st, conn);
}

#define NO_PROXY "Sharing one connection between EuroScope windows is not available on openfsd networks."
int OAN_THISCALL d_connect_proxy(void *st, void *conn)
{
    (void)st, (void)conn;
    not_here(NO_PROXY);
    return 0;
}
int OAN_THISCALL r_connect_proxy(void *st, void *conn) { return r_connect_directly(st, conn); }

/* The program also tries this by itself. 1: it is satisfied, and does not look for another window to join. */
int OAN_THISCALL d_proxy_server(void *comm, int a)
{
    (void)comm, (void)a;
    not_here(NO_PROXY);
    return 1;
}
int OAN_THISCALL r_proxy_server(void *comm, int a)
{
    (void)comm, (void)a;
    return 1;
}

/* The Reconnect button: log off and on again, with the text lines as they are in the dialog now. */
void OAN_THISCALL d_reconnect(void *st, void *conn)
{
    OAN_TRY {
        es_session_again(st, conn);
    } OAN_END;
}
void OAN_THISCALL r_reconnect(void *st, void *conn) { (void)r_connect_directly(st, conn); }

/* Handing a position over to another EuroScope with the same callsign. */
void OAN_THISCALL d_reconnect_as(void *st, void *conn)
{
    (void)conn;
    *(int *)((char *)st + ES_ST_SHIFT) = 0;
    not_here("A shift change is not available on openfsd networks. Disconnect, and let the other controller connect.");
}
void OAN_THISCALL r_reconnect_as(void *st, void *conn) { (void)r_connect_directly(st, conn); }

int OAN_THISCALL d_atis_connect(void *comm, int a, int b, int c, int d, int e, int f, int g, int h, int i)
{
    (void)comm, (void)a, (void)b, (void)c, (void)d, (void)e, (void)f, (void)g, (void)h, (void)i;
    not_here("A separate ATIS connection is not available on openfsd networks. Write your ATIS into the INFO lines "
             "of the connect window: everybody who asks for it gets them.");
    return 0;
}
int OAN_THISCALL r_atis_connect(void *comm, int a, int b, int c, int d, int e, int f, int g, int h, int i)
{
    (void)a, (void)b, (void)c, (void)d, (void)e, (void)f, (void)g, (void)h, (void)i;
    return r_connect_directly(comm, NULL);
}

/* The connect window: not without us, because the user could type a password into it. */
void OAN_THISCALL d_dialog_show(void *dialog) { o_dialog_show(dialog); }
void OAN_THISCALL r_dialog_show(void *dialog) { (void)r_connect_directly(dialog, NULL); }

/* Under all the others. As the program itself leaves it when there is no socket. */
static void no_socket(void *sock)
{
    *(uint32_t *)((char *)sock + ES_SOCK_HANDLE) = 0xffffffffu;
    *(int *)((char *)sock + ES_SOCK_STATE) = ES_SOCK_FAILED;
    oan_log("a connection of the program itself was refused");
}
void OAN_THISCALL d_tcp_open(void *sock, const char *host, uint32_t len, int port)
{
    (void)host, (void)len, (void)port;
    OAN_TRY_ALWAYS {
        no_socket(sock);
    } OAN_END;
}
void OAN_THISCALL r_tcp_open(void *sock, const char *host, uint32_t len, int port) { d_tcp_open(sock, host, len, port); }

#ifdef ES_TEST_KNOCK
/* Every gate through the program's own entry points, as its own code would reach it, on and off. */
__attribute__((used)) static const char mark[] = "test build that knocks on its gates: never publish this file";
typedef int(OAN_THISCALL *two)(void *, void *);
static void knock(const char *when)
{
    static uint32_t sock[64];
    char *st = es_service(ES_STATE), *conn = st ? st + ES_ST_CONN : NULL;
    void *comm = es_service(ES_COMM), *dlg[16] = {0};
    if (!st || !comm)
        return;
    oan_log("KNOCK %s: adapter %s", when, oan_enabled() ? "on" : "off");
    if (!oan_enabled()) { /* on: a normal login goes these ways */
        oan_log("KNOCK direct %d", ((two)a_connect_directly)(st, conn));
        oan_log("KNOCK do_connect %d, its original %d", ((two)a_do_connect)(st, conn), o_do_connect(st, conn));
        oan_log("KNOCK the original of direct %d", o_connect_directly(st, conn));
        ((void(OAN_THISCALL *)(void *))a_dialog_show)(dlg); /* the original would use what is not there, and fault */
        o_dialog_show(dlg);
        ((void(OAN_THISCALL *)(void *, int, int, const char *))a_send_login)(comm, 1, 0, "");
        oan_log("KNOCK window and login line: nothing happened");
    }
    oan_log("KNOCK simulator %d", ((int(OAN_THISCALL *)(void *, void *, int))a_connect_simulator)(st, conn, 0));
    oan_log("KNOCK proxy %d", ((two)a_connect_proxy)(st, conn));
    oan_log("KNOCK proxy server %d", ((int(OAN_THISCALL *)(void *, int))a_proxy_server)(comm, 0));
    oan_log("KNOCK atis %d", ((int(OAN_THISCALL *)(void *, int, int, int, int, int, int, int, int, int))a_atis_connect)(
                                 comm, 0, 0, 0, 0, 0, 0, 0, 0, 0));
    ((two)a_reconnect)(st, conn);
    *(int *)(st + ES_ST_SHIFT) = 7;
    ((two)a_reconnect_as)(st, conn);
    oan_log("KNOCK reconnect came back; shift change came back, state %d", *(int *)(st + ES_ST_SHIFT));
    *(int *)(st + ES_ST_SHIFT) = 0;
    memset(sock, 0, sizeof sock);
    ((void(OAN_THISCALL *)(void *, const char *, uint32_t, int))a_tcp_open)(sock, "198.51.100.7", 12, 6809);
    oan_log("KNOCK socket %08x state %u", (unsigned)sock[ES_SOCK_HANDLE / 4], (unsigned)sock[ES_SOCK_STATE / 4]);
}
/* Late, so that the tester can open the connect window first. */
static void CALLBACK knock_later(HWND w, UINT m, UINT_PTR id, DWORD t)
{
    static int n;
    (void)w, (void)m, (void)t;
    if (++n == 45) {
        knock("first");
        oan_disable("knock test");
    } else if (n >= 48) {
        KillTimer(NULL, id);
        knock("second");
    }
}
void es_knock(void) { SetTimer(NULL, 0, 1000, knock_later); }
#endif
