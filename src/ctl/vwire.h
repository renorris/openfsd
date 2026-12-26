/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Voice between edges on the wire: the bodies of CTD_VOICE, PB_VOICE_COUPLE
 * and PB_VOICE_TX (wire.h). voice.c is what sends and takes them.
 *
 *   CTD_VOICE   u32 inc32, u16 number, records to the end. number counts the
 *               datagrams to this edge, to find the lost ones
 *   record      u16 kind << 14 | length, u16 tx, length bytes
 *                 VW_END   the tail of an END: over
 *                 VW_ONE   a tail with one frame
 *                 VW_TWO   a tail with that frame and the one before it
 *                 VW_INFO  info
 *               tx: the sender's number for the transmission. A tail is the
 *               end of a client's VOICE datagram (docs/protocol-v2-voice.md),
 *               byte for byte.
 *   info        u64 session, u8 flags (VW_F_RECORDING), u8 kind (V2_ROLE_*),
 *               u8 length and label, radios
 *   radios      u8 n, n x (u32 lat, u32 lon, i32 altitude_cm) the different
 *               places of all radios, at most 64,
 *               u8 n, n x (u24 frequency_khz, u8 flags, u8 group, u64 places)
 *               radios, at most 32. flags: 1 receives, 2 transmits, 4 a ground
 *               station; places: bit k is place k. So radios with the same
 *               sites cost no more than any others. A transmission's radios
 *               have neither 1, 2 nor a group.
 *
 * Bytes after the end of info or radios belong to a later version and are
 * ignored. Pure: no I/O, no allocation. */
#ifndef OPENFSD_CTL_VWIRE_H
#define OPENFSD_CTL_VWIRE_H

#include <stddef.h>
#include <stdint.h>

#include "v2/msg.h"
#include "v2srv/v2srv.h"

#define VW_HEAD 6u
#define VW_REC 4u                /* a record's head */
#define VW_RADIOS 32u
#define VW_PLACES 64u
#define VW_RADIOS_MAX (1u + 12u * VW_PLACES + 1u + VW_RADIOS * 13u)
#define VW_INFO_MAX (11u + V2_LABEL_MAX + VW_RADIOS_MAX)
#define VW_F_RECORDING 0x01u

enum { VW_END = 0, VW_ONE, VW_TWO, VW_INFO };

typedef struct {
    unsigned kind;
    uint16_t tx;
    const uint8_t *body;
    size_t n;
} vw_rec;

/* What a decoded v2srv_voice_tx points into. Radios with the same places
 * share them. */
typedef struct {
    char label[V2_LABEL_MAX + 1u];
    v2srv_voice_radio radio[VW_RADIOS];
    v2srv_voice_place place[VW_RADIOS * VW_PLACES];
} vw_room;

void vw_head_put(uint8_t out[VW_HEAD], uint32_t inc, uint16_t number);
int vw_head_get(const uint8_t *p, size_t n, uint32_t *inc, uint16_t *number); /* 0 or -1 */
void vw_rec_put(uint8_t out[VW_REC], unsigned kind, uint16_t tx, size_t len);
/* The record at *pos, and on to the next: 1; 0 at the end, -1: malformed. */
int vw_rec_get(const uint8_t *p, size_t n, size_t *pos, vw_rec *r);

/* Bytes written, or 0: no room. At most VW_PLACES different places; what is
 * more is left out (the router takes no more either). */
size_t vw_radios_put(uint8_t *to, size_t cap, const v2srv_voice_radio *r, size_t n);
size_t vw_info_put(uint8_t *to, size_t cap, const v2srv_voice_tx *t);
/* 0, or -1: malformed. */
int vw_radios_get(const uint8_t *p, size_t len, vw_room *to, size_t *n);
int vw_info_get(const uint8_t *p, size_t len, vw_room *to, v2srv_voice_tx *t);

/* Radios as they are on the wire: the different places once, and which of them
 * a radio has. */
typedef struct {
    uint32_t freq_khz;
    uint8_t flags, ground, group;
    uint64_t at;
} vw_radio;
typedef struct {
    size_t nplaces, nradios;
    v2srv_voice_place place[VW_PLACES];
    vw_radio radio[VW_RADIOS];
} vw_table;
int vw_radios_table(const uint8_t *p, size_t len, vw_table *t); /* 0, or -1: malformed */
int vw_info_table(const uint8_t *p, size_t len, vw_table *t);   /* the radios of an info that vw_info_put wrote */

/* An entry of PB_VOICE_MUTE (wire.h). */
#define VW_MUTE 18u
typedef struct {
    uint32_t cid, version;
    uint16_t by;
    uint32_t left_s, keep_s;
} vw_mute;
void vw_mute_put(uint8_t out[VW_MUTE], const vw_mute *m);
void vw_mute_get(const uint8_t p[VW_MUTE], vw_mute *m);

/* An entry of PB_VOICE_SUBS (wire.h). */
#define VW_CELL 6u
typedef struct {
    uint32_t khz;
    uint8_t lat, lon, height;
} vw_cell;
void vw_cell_put(uint8_t out[VW_CELL], const vw_cell *c);
void vw_cell_get(const uint8_t p[VW_CELL], vw_cell *c);

/* A height for PB_VOICE_SUBS that is never below alt_cm: in 500 ft and in
 * steps that grow with it, so that a climb changes it seldom. */
uint8_t vw_height(int32_t alt_cm);
int32_t vw_height_cm(uint8_t h); /* of 1..254 */

#endif
