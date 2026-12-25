/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The pilot and controller clients on this computer (adapters.h): looking
 * for them, starting one through its adapter, and following it. The program
 * of an adapter and what it writes are docs/adapters.md's "launch contract";
 * the words for a client's row are clistat.h's.
 *
 * An adapter that says the client's build is not supported (exit code 3) may
 * just be old (this client was updated, its adapter not yet): the release's
 * list is asked for a newer one at once, and when there is one it is installed and gcl_poll asks for the start again, once.
 *
 * OPENFSD_CLIENT_FIND (tests, and Windows clients under Wine) names a file
 * with what to find instead of looking: "ID DIRECTORY|VERSION" lines.
 */
#ifndef OPENFSD_GUI_CLIENTS_H
#define OPENFSD_GUI_CLIENTS_H

#include <stddef.h>
#include <stdint.h>

#include "gui/adchan.h"
#include "gui/clistat.h"
#include "gui/settings.h"

typedef struct gcl gcl;

/* dir: the settings directory; an adapter's state is in DIR/ID. */
gcl *gcl_new(const char *dir, gadc *ch);
void gcl_free(gcl *c); /* the clients run on */

/* Look again when it is time (or now). s: the directories the user chose. */
void gcl_detect(gcl *c, const gset *s, double now, int force);
const gad_found *gcl_found(const gcl *c, int i);
/* The version people know client i by, "" unknown; as of the last gcl_poll. */
const char *gcl_version(const gcl *c, int i);

/* Start client i on network n with its account. name: what its windows call
 * the network (gset_net_shown). password: "" for none. 0, or -1 with why[]
 * set. */
int gcl_start(gcl *c, int i, const gset_net *n, const char *name, const char *password, double now, char *why,
              size_t cap);

/* Follow all of them; on: the network and CID the launcher shows. Fills
 * row[] and returns what happened, one thing a call:
 *   GCL_ONLINE  client *i came online with the account it was started with
 *   GCL_AGAIN   a newer adapter for client *i is here: start it again */
enum { GCL_NOTHING = 0, GCL_ONLINE, GCL_AGAIN };
int gcl_poll(gcl *c, const gset_net *shown, double now, gcs_out row[GAD_COUNT], int *i);
/* 1 while the window of one that was started is awaited: gcl_poll puts it in
 * front of the app when it is there, so poll more often. */
int gcl_starting(const gcl *c, double now);
/* The account client i was started with: 0, or -1. */
int gcl_account(const gcl *c, int i, char network[65], uint32_t *cid);

#endif
