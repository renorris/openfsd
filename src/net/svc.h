/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Service manager integration, without libsystemd.
 *
 * POSIX: the sd_notify protocol. When $NOTIFY_SOCKET names a unix datagram
 * socket (a path, or "@name" for Linux's abstract namespace), READY=1,
 * STATUS=, STOPPING=1 and WATCHDOG=1 are sent to it. With $WATCHDOG_USEC
 * (and $WATCHDOG_PID unset or ours) svc_watchdog pings at half the
 * interval. Pinged from the event loop, so a stuck loop stops the pings and
 * systemd restarts the process. A loop that sleeps because nobody is there
 * tells systemd so first (svc_watchdog_rest).
 *
 * Windows: svc_run_service runs the server under the Service Control
 * Manager (`openfsd --service`), reporting running/stopping/stopped and
 * turning a stop request into the same graceful shutdown as Ctrl+C.
 *
 * Everything here is a no-op when not supervised. Loop thread only.
 */
#ifndef OPENFSD_NET_SVC_H
#define OPENFSD_NET_SVC_H

/* Read the environment. Call once at startup. */
void svc_init(void);
/* 1 if a service manager is listening (systemd or the Windows SCM). */
int svc_active(void);
void svc_ready(const char *status);
void svc_status(const char *status);
void svc_stopping(const char *status);
/* Send WATCHDOG=1 if half the interval has passed since the last one.
 * Returns ms until the next ping is due, or -1 if there is no watchdog. */
int svc_watchdog(long long now_ms);
/* The loop wants to sleep for up to sleep_ms, with nobody on the server. Call
 * it before every such wait, instead of svc_watchdog. Once it has been so for
 * half the interval, systemd is told a period that is long enough
 * (WATCHDOG_USEC=), and no ping is needed any more. Returns how long the loop
 * may sleep because of the watchdog, or -1: as long as it likes. A systemd
 * older than 248 is not told, as it may not know the message: it gets its
 * pings as ever. */
int svc_watchdog_rest(long long now_ms, int sleep_ms);
/* The loop is awake: before its first work (loop_on_woke), so that a hang in
 * it is noticed as soon as ever. Nothing to do if the period is the usual. */
void svc_watchdog_woke(long long now_ms);
/* The watchdog interval systemd asked for, in ms (0 = none). */
long long svc_watchdog_interval_ms(void);
/* Release the notify socket (and, on Windows, report "stopped" with exit_code). */
void svc_shutdown(int exit_code);

/* Windows: run fn under the Service Control Manager; on_stop is called (from
 * the SCM's thread) when the service is asked to stop and must only set a
 * flag. Returns fn's result, or -1 if the process was not started by the
 * SCM. Elsewhere: always -1. */
int svc_run_service(int (*fn)(int argc, char **argv), void (*on_stop)(void), int argc, char **argv);

#endif
