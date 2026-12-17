/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Register test suites here: one X(name) per tests/unit/test_<name>.c
 * (test_nas_engine.c also holds nas_tower and nas_server, on its engine
 * harness). */
#ifndef OPENFSD_TEST_SUITES_H
#define OPENFSD_TEST_SUITES_H

#include <stddef.h>
#include <stdint.h>

#define TEST_SUITES \
    X(slice)        \
    X(buf)          \
    X(codec)        \
    X(proto)        \
    X(crypto)       \
    X(aead)         \
    X(noise)        \
    X(keys)         \
    X(net)          \
    X(http)         \
    X(registry)     \
    X(fsd)          \
    X(fsd_flush)    \
    X(tiers)        \
    X(fsd_sec)      \
    X(fsd_plans)    \
    X(app)          \
    X(migrate)      \
    X(store)        \
    X(web)          \
    X(ops)          \
    X(v2_msg)       \
    X(v2_fsdmap)    \
    X(v2)           \
    X(transport)    \
    X(udp)          \
    X(v2_motion)    \
    X(v2_filter)    \
    X(v2_state)     \
    X(v2_replay)    \
    X(v2_fsdmotion) \
    X(raft)         \
    X(raft_sim)     \
    X(cluster)      \
    X(world)        \
    X(v2srv)        \
    X(link)         \
    X(nas)          \
    X(nas_engine)   \
    X(nas_server)   \
    X(nas_auto)     \
    X(nas_eram)     \
    X(nas_tower)    \
    X(nas_surface)  \
    X(roles)        \
    X(p2p)          \
    X(gui_model)    \
    X(gui_session)  \
    X(gui_update)

#define X(name) void suite_##name(void);
TEST_SUITES
#undef X

/* A tower cab JPEG with its EXIF GPS corners (test_nas_surface.c). */
size_t t_cab_jpeg(uint8_t *out, unsigned skip);

#endif
