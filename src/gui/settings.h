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
 *                  net <n> <key> <value>       a saved network of the launcher (n from
 *                                              1): title, link, cid, name, label, p2p,
 *                                              p2p-group, remember on|off,
 *                                              saved on|off, signed on|off,
 *                                              p2p-offered on|off (what the
 *                                              server said at the last login)
 *                  net-selected <n>            the one the launcher shows
 *                  client-dir <id> <path>      where the user said a client is (adapters.h)
 *                  adapter-key <id> <network> <cid>   that client's adapter has signed
 *                                              in there: its own device key does from now on
 *
 * The launcher keeps up to GSET_NETS networks, each with its account. The
 * lines link, cid, label, name, p2p and p2p-group are the selected
 * network's too, as clients before the launcher read them; a file with
 * those and no net lines (from such a client) becomes network 1. With
 * "remember on" the launcher keeps the network's password in the OS
 * key store (platform.h), named by gset_secret_account, never in this
 * file; "saved on" says one is there. "signed on" says a login with this
 * account has worked.
 *
 * <network> is the first server's static key in hex, as in an adapter's
 * state directory (adapter/state.h). No password is ever written: after the first login with
 * a password the device key is registered, and later logins use it.
 * Unknown lines are ignored. Parsing and formatting are pure; gset_load,
 * gset_save and gset_device_key touch the disk.
 */
#ifndef OPENFSD_GUI_SETTINGS_H
#define OPENFSD_GUI_SETTINGS_H

#include <stddef.h>
#include <stdint.h>

#include "gui/adapters.h"
#include "v2/msg.h"

#define GSET_MAX 32768u
#define GSET_DEVICES 16u
#define GSET_NETS 16u
#define GSET_TITLE_MAX 48u
#define GSET_ADKEYS 32u

typedef struct {
    char title[GSET_TITLE_MAX + 1]; /* what the launcher calls it */
    char link[512];
    uint32_t cid;
    char real_name[65];
    char label[V2_LABEL_MAX + 1];   /* the map's callsign */
    int p2p;                        /* V2_P2P_* */
    char p2p_group[V2_P2P_GROUP_MAX + 1];
    int remember;                   /* keep its password in the OS key store */
    int saved;                      /* a password is there */
    int p2p_there;                  /* the network offers peer to peer: 1 yes, -1 no, 0 not known yet */
    int signed_in;                  /* a login with this account: 1 worked, -1 was refused, 0 not known */
} gset_net;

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
    gset_net net[GSET_NETS];
    size_t nnet;
    int sel;            /* the selected network, or -1 */
    int updates;        /* 1: look for new releases */
    int update_channel; /* GUP_* (gui/update.h); -1: this build's own */
    char update_skip[64];
    char client_dir[GAD_COUNT][GAD_DIR_MAX]; /* by adapters.h's index; "" not set */
    struct {
        int client;     /* adapters.h's index */
        char network[65];
        uint32_t cid;
    } adkey[GSET_ADKEYS];
    size_t nadkey;
} gset;

void gset_defaults(gset *s);
/* Lines of text into s (over the defaults it already holds). 0, or -1 if
 * the text is too long. Bad values are skipped. */
int gset_parse(gset *s, const char *text, size_t n);
/* The file's text into out: its length, or -1 if it does not fit. */
int gset_format(const gset *s, char *out, size_t cap);
int gset_device_registered(const gset *s, const char *network, uint32_t cid);
void gset_set_device(gset *s, const char *network, uint32_t cid, int registered);
/* Client i's adapter has signed in with this account there before. set: the
 * oldest goes when there are too many. */
int gset_adapter_key(const gset *s, int client, const char *network, uint32_t cid);
void gset_set_adapter_key(gset *s, int client, const char *network, uint32_t cid);

/* The saved networks. add: the new one's index, or -1 when full. remove
 * keeps the selection on the same network (or none). select also copies
 * the network into the single lines (link, cid, ...). */
int gset_net_add(gset *s, const gset_net *n);
void gset_net_remove(gset *s, size_t i);
void gset_net_select(gset *s, int i);
/* The network's name for another program: its title, else the join link's
 * host; no control characters, no leading '-' or space, cut to fit whole
 * characters. */
void gset_net_name(const gset_net *n, char *out, size_t cap);
/* A new network's defaults, titled after the join link's host if it has one. */
void gset_net_init(gset_net *n, const char *link);
/* The name a network's password has in the OS key store ("NETWORK:CID",
 * NETWORK as in gset_network_of): 0, or -1 without a valid link and CID. */
int gset_secret_account(const gset_net *n, char out[80]);
/* After loading: a file from a client before the launcher becomes network 1. */
void gset_migrate(gset *s);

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
