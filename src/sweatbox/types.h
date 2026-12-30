/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Aircraft types of the sweatbox: how each one moves, and which ones `add`
 * picks. PURE, constant data. */
#ifndef OPENFSD_SWEATBOX_TYPES_H
#define OPENFSD_SWEATBOX_TYPES_H

#include <stddef.h>
#include <stdint.h>

/* Speeds in knots, rates in ft/min, accelerations in kt/s. In the air they are indicated airspeeds, but max_kt is a true one. */
typedef struct {
    char icao[5];
    char engine;            /* 'P' 'T' 'J' 'H' */
    char weight;            /* 'S' 'M' 'L' 'H' (small, small+, large, heavy) */
    uint8_t common;         /* how often generated traffic is one, against the others (0: only when named) */
    char equip;             /* equipment suffix `add` files: 'L', 'A', 'G' ... */
    uint8_t autothrottle;   /* it keeps a speed exactly: fly_astray */
    double taxi_kt;
    double rotate_kt, climb_kt, cruise_kt, downwind_kt, base_kt, final_kt, max_kt, min_kt;
    double climb_fpm, descend_fpm;
    double accel, decel;    /* in the air */
    double roll_accel, brake; /* on the runway */
    double bank;            /* degrees in a normal turn */
    double length_ft, span_ft; /* a helicopter's span: its rotor */
} sbx_type;

/* A type by its designator, with or without a prefix and suffix ("H/B763/L"),
 * or NULL. */
const sbx_type *sbx_type_find(const char *name);
/* How large a part of an airline's fleet it is (fleet.c). 0: it has none. An airline not known: the usual ones. */
unsigned sbx_type_share(const char *airline, const sbx_type *t);
/* What flies like it: the type itself, or a typical one of that engine (and
 * weight, 0: any). Never NULL. */
const sbx_type *sbx_type_like(const char *name, char engine, char weight);
size_t sbx_type_count(void);
const sbx_type *sbx_type_at(size_t i);
/* Is there any type of that weight and engine (`add`)? */
int sbx_type_combination(char weight, char engine);
/* The code letter of the smallest stand it fits on, by its span: 'A'..'F'. */
char sbx_type_size(const sbx_type *t);
/* The fastest it flies at that altitude, true airspeed as max_kt: less where the air is dense. */
double sbx_type_max_kt(const sbx_type *t, double alt_ft);

#endif
