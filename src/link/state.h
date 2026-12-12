/* What a link keeps between runs, in its state directory:
 *
 *   device.key   the device key (Ed25519; app/keys.h format, 0600 on POSIX)
 *   link.conf    settings, one per line:
 *                  p2p off|group|nearby
 *                  p2p-group CODE             the group code for "group"
 *                  device <network> <cid>     the key is registered there
 *
 * <network> is the first server's static key in hex: the device key is
 * registered per account and network. Unknown lines are kept as they are.
 * Writes go to link.conf.new, synced, then renamed over link.conf.
 */
#ifndef OPENFSD_LINK_STATE_H
#define OPENFSD_LINK_STATE_H

#include <stddef.h>
#include <stdint.h>

#define LNK_STATE_MAX 16384u
#define LNK_P2P_UNSET (-1)

typedef struct {
    char dir[512];
    int p2p;                  /* V2_P2P_* or LNK_P2P_UNSET */
    char p2p_group[33];       /* group code (TOKEN, docs/p2p.md), "" if none */
    char text[LNK_STATE_MAX]; /* the file's other lines */
    size_t n;
} lnk_state;

/* Read dir/link.conf (missing: defaults). 0, or -1 (unreadable, too long). */
int lnk_state_load(lnk_state *s, const char *dir);
int lnk_state_save(const lnk_state *s);
int lnk_state_device_registered(const lnk_state *s, const char *network, uint32_t cid);
/* 0, or -1 if the line does not fit. */
int lnk_state_set_device(lnk_state *s, const char *network, uint32_t cid, int registered);
/* "off", "group", "nearby" -> V2_P2P_*; -1 otherwise. */
int lnk_p2p_parse(const char *s);
const char *lnk_p2p_name(int p2p);
/* Load or create dir/device.key (creating dir). 0 or -1. */
int lnk_state_device_key(const lnk_state *s, uint8_t secret[64]);

#endif
