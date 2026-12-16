/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Seed sweeps of the Raft simulation:
 *   build/sim [-s first_seed] [-n seeds] [-t steps] [-S] [-v] [-k]
 * -S runs the replicated SQLite state machine (temporary files in $TMPDIR)
 * instead of the key-value model.
 * A failure prints its seed; `build/sim -s SEED -n 1 -t STEPS -v` replays
 * it exactly with a trace. -k keeps going after a failure. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/slice.h"
#include "sim.h"

static int arg_u64(const char *s, uint64_t *out)
{
    return slice_to_u64(slice_cstr(s), 10, out);
}

int main(int argc, char **argv)
{
    uint64_t first = 1, seeds = 100, steps = 5000, i, failures = 0;
    uint64_t ev = 0, ops = 0, unk = 0, elections = 0, crashes = 0, torn = 0, wipes = 0;
    uint64_t transfers = 0, snaps = 0, gaveup = 0, simms = 0, conf = 0, claims = 0, dups = 0;
    int verbose = 0, keep = 0, store = 0, a;
    for (a = 1; a < argc; a++) {
        if (strcmp(argv[a], "-v") == 0) {
            verbose = 1;
        } else if (strcmp(argv[a], "-vv") == 0) {
            verbose = 2;
        } else if (strcmp(argv[a], "-k") == 0) {
            keep = 1;
        } else if (strcmp(argv[a], "-S") == 0) {
            store = 1;
        } else if (a + 1 < argc && strcmp(argv[a], "-s") == 0) {
            if (arg_u64(argv[++a], &first) != 0)
                goto usage;
        } else if (a + 1 < argc && strcmp(argv[a], "-n") == 0) {
            if (arg_u64(argv[++a], &seeds) != 0)
                goto usage;
        } else if (a + 1 < argc && strcmp(argv[a], "-t") == 0) {
            if (arg_u64(argv[++a], &steps) != 0)
                goto usage;
        } else {
            goto usage;
        }
    }
    log_set_level(verbose ? LOG_DEBUG : LOG_ERROR);
    for (i = first; i < first + seeds; i++) {
        raftsim_opts o;
        raftsim_result r;
        o.seed = i;
        o.steps = steps;
        o.verbose = verbose;
        o.store = store;
        raftsim_run(&o, &r);
        ev += r.events;
        ops += r.ops_ok;
        unk += r.ops_unknown;
        elections += r.elections;
        crashes += r.crashes;
        torn += r.torn;
        wipes += r.wipes;
        transfers += r.transfers;
        snaps += r.snapshots_sent;
        gaveup += r.lin_gaveup;
        simms += r.sim_ms;
        conf += r.conf_changes;
        claims += r.claims_ok;
        dups += r.audit_dups;
        if (!r.ok) {
            failures++;
            printf("FAIL seed=%llu steps=%llu%s: %s\n", (unsigned long long)i,
                   (unsigned long long)steps, store ? " (-S)" : "", r.why);
            fflush(stdout);
            if (!keep)
                break;
        }
    }
    printf("sim: seeds %llu..%llu, %llu steps each: %llu failures; %llu events, %llu s simulated, "
           "%llu ops ok, %llu unknown, %llu elections, %llu crashes (%llu torn), %llu disk "
           "losses, %llu conf changes, %llu transfers, %llu snapshot chunks, %llu lin searches "
           "gave up\n",
           (unsigned long long)first, (unsigned long long)(first + seeds - 1),
           (unsigned long long)steps, (unsigned long long)failures, (unsigned long long)ev,
           (unsigned long long)(simms / 1000), (unsigned long long)ops, (unsigned long long)unk,
           (unsigned long long)elections, (unsigned long long)crashes, (unsigned long long)torn,
           (unsigned long long)wipes, (unsigned long long)conf, (unsigned long long)transfers,
           (unsigned long long)snaps, (unsigned long long)gaveup);
    if (store)
        printf("sim: store mode: %llu sector claims granted, %llu writes proposed twice\n",
               (unsigned long long)claims, (unsigned long long)dups);
    return failures ? 1 : 0;
usage:
    fprintf(stderr, "usage: sim [-s first_seed] [-n seeds] [-t steps] [-S] [-v] [-k]\n");
    return 2;
}
