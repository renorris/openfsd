/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The target table: how each address of targets.h is found, and which are hooked. */
#include "builds.h"
#include "glue.h"
#include "names.h"
#include "sigs_3214.h"
#include "targets.h"
#include "voice.h"

#define VAR(n) void *a_##n;
#define VAR_S(n, a, b, c) VAR(n)
#define VAR_C(n, a, b, c) VAR(n)
ES_BYTES(VAR, VAR, VAR, VAR, VAR)
ES_STRINGS(VAR_S, VAR_S)
ES_CALLS(VAR_C)
#define VAR_A(n, one) VAR(n)
ES_ALL(VAR_A)
void *a_dialog_show, *a_atis_connect, *a_sink, *a_on_coord, *a_settings_set_int, *a_settings_set_str;

#define STEPS(n) static const oan_step st_##n[] = {{OAN_S_CODE, SIG_##n, 0}, {OAN_S_END, NULL, 0}};
ES_BYTES(STEPS, STEPS, STEPS, STEPS, STEPS)
static const oan_step st_dialog_show[] = {{OAN_S_CODE, SIG_dialog_show, 0}, {OAN_S_END, NULL, 0}};
static const oan_step st_sink[] = {{OAN_S_CODE, SIG_sink, 0}, {OAN_S_END, NULL, 0}};
static const oan_step st_atis_connect[] = {{OAN_S_CODE, SIG_atis_connect, 0}, {OAN_S_END, NULL, 0}};
static const oan_step st_on_coord[] = {{OAN_S_CODE, SIG_on_coord, 0}, {OAN_S_END, NULL, 0}};
#define STEPS_S(n, str, back, pro) static const oan_step st_##n[] = { \
    {OAN_S_STRING, str, 0}, {OAN_S_XREF, NULL, 0}, {OAN_S_BACK, pro, back}, {OAN_S_END, NULL, 0}};
ES_STRINGS(STEPS_S, STEPS_S)
#define STEPS_C(n, from, at, begins) static const oan_step st_##n[] = { \
    {OAN_S_ANCHOR, NAME(from), 0}, {OAN_S_ADD, NULL, (at) + 1}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};
ES_CALLS(STEPS_C)
#define STEPS_A(n, one) static const oan_step st_##n[] = { \
    {OAN_S_ANCHOR, NAME(one), 0}, {OAN_S_FWD, ES_BEHIND, 320}, {OAN_S_END, NULL, 0}};
ES_ALL(STEPS_A)
#define IMPORTS(H, G0, G2) G0(sentry_init, "sentry.dll!sentry_init") G2(curl_setopt, "libcurl.dll!curl_easy_setopt") \
    G2(curl_perform, "libcurl.dll!curl_easy_perform") H(curl_getinfo, "libcurl.dll!curl_easy_getinfo") \
    H(curl_cleanup, "libcurl.dll!curl_easy_cleanup")
#define STEPS_I(n, what) static const oan_step st_##n[] = {{OAN_S_IMPORT, what, 0}, {OAN_S_END, NULL, 0}};
IMPORTS(STEPS_I, STEPS_I, STEPS_I)
/* the setters: the call after the push of a label only that call uses */
static const oan_step st_settings_set_int[] = {{OAN_S_STRING, "Last facility", 0}, {OAN_S_XREF, NULL, 0},
    {OAN_S_FWD, "E8", 32}, {OAN_S_ADD, NULL, 1}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};

static const oan_step st_settings_set_str[] = {{OAN_S_STRING, "Last callsign", 0}, {OAN_S_XREF, NULL, 0},
    {OAN_S_FWD, "E8", 32}, {OAN_S_ADD, NULL, 1}, {OAN_S_REL32, NULL, 0}, {OAN_S_END, NULL, 0}};

#define CALLED(n) {NAME(n), NULL, ES_3214, st_##n, "55 8B EC", &a_##n, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
#define CALLED_C(n, a, b, begins) {NAME(n), NULL, ES_3214, st_##n, begins, &a_##n, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
#define CALLED_A(n, one) {NAME(n), NULL, ES_3214, st_##n, ES_BEHIND, &a_##n, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
#define AT(n, begins) NAME(n), NULL, ES_3214, st_##n, begins, &a_##n, OAN_HOOK_INLINE, (oan_fn)d_##n
#define BY_IMPORT(n) NAME(n), NULL, ES_3214, st_##n, NULL, NULL, OAN_HOOK_POINTER, (oan_fn)d_##n
#define PASS(n) {AT(n, "55 8B EC"), &o_##n, OAN_PASS, NULL, NULL},
#define GATE0(n) {AT(n, "55 8B EC"), NULL, OAN_GATE, (oan_fn)r_##n, NULL},
#define GATE1(n) {AT(n, "55 8B EC"), &o_##n, OAN_GATE, (oan_fn)r_##n, NULL},
#define GATE2(n) {AT(n, "55 8B EC"), &o_##n, OAN_GATE, (oan_fn)r_##n, &x_##n},
#define PASS_S(n, a, b, c) PASS(n)
#define GATE0_S(n, a, b, c) GATE0(n)
#define PASS_I(n, what) {BY_IMPORT(n), &o_##n, OAN_PASS, NULL, NULL},
#define GATE0_I(n, what) {BY_IMPORT(n), NULL, OAN_GATE, (oan_fn)r_##n, NULL},
#define GATE2_I(n, what) {BY_IMPORT(n), &o_##n, OAN_GATE, (oan_fn)r_##n, &x_##n},
const oan_target es_targets[] = {
    ES_BYTES(CALLED, PASS, GATE0, GATE1, GATE2)
    ES_STRINGS(PASS_S, GATE0_S)
    ES_CALLS(CALLED_C)
    ES_ALL(CALLED_A)
    CALLED(on_coord)
    PASS(sink)
    {AT(dialog_show, "56 8B F1"), &o_dialog_show, OAN_GATE, (oan_fn)r_dialog_show, NULL},
    GATE2(settings_set_int)
    GATE2(settings_set_str)
    GATE0(atis_connect)
    IMPORTS(PASS_I, GATE0_I, GATE2_I)
};
const size_t es_ntargets = sizeof es_targets / sizeof *es_targets;

const oan_client oan_client_glue = {
    .abi = OAN_ABI,
    .targets = es_targets,
    .ntargets = sizeof es_targets / sizeof *es_targets,
    .on_loaded = es_on_loaded,
    .on_start = es_on_start,
    .on_event = es_on_event,
    .on_shutdown = oan_voice_end,
    .on_disabled = es_on_disabled,
};
