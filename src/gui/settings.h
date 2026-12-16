/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the GUI client remembers between runs, in its settings directory
 * (~/.openfsd-client, %APPDATA%\openfsd-client on Windows):
 *
 *   device.key   the device key (Ed25519; app/keys.h format, owner-only)
 *   client.conf  settings, one per line (owner-only, written atomically):
 *                  link openfsd://host:port#key
 *                  cid 123456
 *                  label OBS1
 *                  name Jane Doe
 *                  p2p off|group|nearby
 *                  p2p-group CODE
 *                  view <lat> <lon> <range nm>
 *                  device <network> <cid>      the device key is registered there
 *                  updates on|off              look for new releases (default on)
 *                  update-channel stable|beta|dev   (default: the channel of
 *                                              this build's own release)
 *                  update-skip <version>       a release not to offer again
 *
 * <network> is the first server's static key in hex, as for `openfsd link`
 * (docs/link.md). No password is ever written: after the first login with
 * a password the device key is registered, and later logins use it.
 * Unknown lines are ignored. Parsing and formatting are pure; gset_load,
 * gset_save and gset_device_key touch the disk.
 */
#ifndef OPENFSD_GUI_SETTINGS_H
#define OPENFSD_GUI_SETTINGS_H

#include <stddef.h>
#include <stdint.h>

#include "v2/msg.h"

#define GSET_MAX 8192u
#define GSET_DEVICES 16u

typedef struct {
    char link[512];
    uint32_t cid;
    char label[V2_LABEL_MAX + 1];
    char real_name[65];
    int p2p; /* V2_P2P_* */
    char p2p_group[V2_P2P_GROUP_MAX + 1];
    int have_view;
    double lat, lon, range_nm;
    struct {
        char network[65];
        uint32_t cid;
    } dev[GSET_DEVICES];
    size_t ndev;
    int updates;        /* 1: look for new releases */
    int update_channel; /* GUP_* (gui/update.h); -1: this build's own */
    char update_skip[64];
} gset;

void gset_defaults(gset *s);
/* Lines of text into s (over the defaults it already holds). 0, or -1 if
 * the text is too long. Bad values are skipped. */
int gset_parse(gset *s, const char *text, size_t n);
/* The file's text into out: its length, or -1 if it does not fit. */
int gset_format(const gset *s, char *out, size_t cap);
int gset_device_registered(const gset *s, const char *network, uint32_t cid);
void gset_set_device(gset *s, const char *network, uint32_t cid, int registered);
/* "off", "group", "nearby" <-> V2_P2P_*; -1 for anything else. */
int gset_p2p_parse(const char *z);
const char *gset_p2p_name(int p2p);
/* The network name of a join link (its key in hex) into out[65]. 0 or -1. */
int gset_network_of(const char *link, char out[65]);

/* dir/client.conf: 0 (missing is fine: defaults), or -1. */
int gset_load(gset *s, const char *dir);
int gset_save(const gset *s, const char *dir);
/* Load or create dir/device.key (creating dir). 0 or -1. */
int gset_device_key(const char *dir, uint8_t secret[64]);

#endif
