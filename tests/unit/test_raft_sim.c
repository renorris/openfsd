/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A short run of the deterministic Raft simulation (tests/sim/). Long
 * sweeps: make sim SIM_SEEDS=N SIM_STEPS=M. */
#include <stdio.h>

#include "harness.h"
#include "suites.h"

#include "../sim/sim.h"
#include "core/log.h"

#define SIM_UNIT_SEEDS 300
#define SIM_UNIT_STEPS 4000
/* The replicated SQLite state machine on temporary files (-S). */
#define SIM_STORE_SEEDS 40
#define SIM_STORE_STEPS 3000

/* Seeds long sweeps once failed, replayed at the steps they failed at.
 * 223653: a witness led while the only live full voter needed a snapshot it
 * could not send; it now hands over to an up-to-date learner. */
static const uint64_t regression_seeds[] = {223653};
#define REGRESSION_STEPS 20000

void suite_raft_sim(void)
{
    uint64_t seed;
    log_level lvl = log_get_level();
    T_CASE("raft simulation");
    log_set_level(LOG_ERROR); /* torn-tail recovery warns on purpose */
    for (seed = 1; seed <= SIM_UNIT_SEEDS; seed++) {
        raftsim_opts o;
        raftsim_result r;
        o.seed = seed;
        o.steps = SIM_UNIT_STEPS;
        o.verbose = 0;
        o.store = 0;
        raftsim_run(&o, &r);
        T_ASSERT(r.ok);
        if (!r.ok) {
            fprintf(stderr, "  seed %llu: %s (replay: build/sim -s %llu -n 1 -t %d -v)\n",
                    (unsigned long long)seed, r.why, (unsigned long long)seed, SIM_UNIT_STEPS);
            break;
        }
    }
    T_CASE("raft simulation: regression seeds");
    for (seed = 0; seed < sizeof regression_seeds / sizeof regression_seeds[0]; seed++) {
        raftsim_opts o;
        raftsim_result r;
        o.seed = regression_seeds[seed];
        o.steps = REGRESSION_STEPS;
        o.verbose = 0;
        o.store = 0;
        raftsim_run(&o, &r);
        T_ASSERT(r.ok);
        if (!r.ok)
            fprintf(stderr, "  seed %llu: %s (replay: build/sim -s %llu -n 1 -t %d -v)\n",
                    (unsigned long long)o.seed, r.why, (unsigned long long)o.seed, REGRESSION_STEPS);
    }
    T_CASE("raft simulation: replicated SQLite store");
    for (seed = 1; seed <= SIM_STORE_SEEDS; seed++) {
        raftsim_opts o;
        raftsim_result r;
        o.seed = seed;
        o.steps = SIM_STORE_STEPS;
        o.verbose = 0;
        o.store = 1;
        raftsim_run(&o, &r);
        T_ASSERT(r.ok);
        if (!r.ok) {
            fprintf(stderr, "  seed %llu: %s (replay: build/sim -S -s %llu -n 1 -t %d -v)\n",
                    (unsigned long long)seed, r.why, (unsigned long long)seed, SIM_STORE_STEPS);
            break;
        }
    }
    log_set_level(lvl);
}
