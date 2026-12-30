/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Register test suites here: one X(name) per tests/unit/test_<name>.c. */
#ifndef OPENFSD_TEST_SUITES_H
#define OPENFSD_TEST_SUITES_H

#define TEST_SUITES \
    X(slice)        \
    X(buf)          \
    X(text)         \
    X(proto)        \
    X(crypto)       \
    X(aead)         \
    X(noise)        \
    X(keys)         \
    X(net)          \
    X(ipbudget)     \
    X(clock)        \
    X(threads)      \
    X(http)         \
    X(registry)     \
    X(fsd)          \
    X(fsd_flush)    \
    X(tiers)        \
    X(fsd_sec)      \
    X(fsd_plans)    \
    X(app)          \
    X(winds)            \
    X(airports)         \
    X(metar)        \
    X(migrate)      \
    X(pwguard)      \
    X(store)        \
    X(web)          \
    X(ops)          \
    X(v2_msg)       \
    X(v2_fsdmap)    \
    X(v2_sweatbox)  \
    X(sbx_cmd)      \
    X(sbx_files)    \
    X(sbx_native)   \
    X(sbx_members)  \
    X(sbx_aptdat)   \
    X(sbx_aptpack)  \
    X(sbx_nav)      \
    X(sbx_navimport) \
    X(sbx_navwork)  \
    X(v2)           \
    X(transport)    \
    X(udp)          \
    X(srv)          \
    X(v2_motion)    \
    X(v2_filter)    \
    X(v2_state)     \
    X(v2_replay)    \
    X(v2_fsdmotion) \
    X(v2_acconfig) \
    X(raft)         \
    X(raft_sim)     \
    X(cluster)      \
    X(world)        \
    X(world_grid)   \
    X(world_scope)  \
    X(v2srv)        \
    X(v2srv_fsd)    \
    X(v2srv_voice)  \
    X(client_voice) \
    X(sbx_server)   \
    X(sbx_chat)     \
    X(sbx_crowd)    \
    X(sbx_navserver) \
    X(sbx_airports) \
    X(handoff)      \
    X(roles)        \
    X(roles_voice)  \
    X(ctl_voice)    \
    X(p2p)          \
    X(nat)          \
    X(portmap)      \
    X(gui_model)    \
    X(gui_geo)      \
    X(gui_mapstat)  \
    X(gui_session)  \
    X(gui_scope)    \
    X(gui_update)   \
    X(gui_lang)     \
    X(gui_clients)  \
    X(gui_input)    \
    X(gui_sbxview)  \
    X(gui_sbxctl)   \
    X(gui_sbxadd)   \
    X(gui_sbxplace) \
    X(gui_sbxact)   \
    X(gui_sbxroute) \
    X(gui_sbxgo)    \
    X(gui_sbxnav)   \
    X(gui_sbxfiled) \
    X(gui_sbxclear) \
    X(gui_filelist) \
    X(gui_zip)      \
    X(gui_sbxterm) \
    X(gui_aptedit)  \
    X(gui_airedit)  \
    X(gui_icon)     \
    X(opus)         \
    X(v2_voice)     \
    X(radiofx)      \
    X(radio)        \
    X(hf)           \
    X(router)       \
    X(voice)        \
    X(audio)        \
    X(aead_many)    \
    X(voice_conf)   \
    X(gui_voice)    \
    X(codec)        \
    X(adapter)          \
    X(adapter_voice)    \
    X(adapter_start)    \
    X(adapter_sweatbox) \
    X(sbx_sim)          \
    X(sbx_obey)          \
    X(sbx_taxi)          \
    X(sbx_wind)          \
    X(sbx_windsim)       \
    X(sbx_blown)         \
    X(sbx_waits)         \
    X(sbx_holds)         \
    X(sbx_top)           \
    X(sbx_fields)        \
    X(sbx_several)       \
    X(sbx_clearance)     \
    X(sbx_push)          \
    X(sbx_yield)         \
    X(sbx_number)        \
    X(sbx_fly)          \
    X(sbx_fms)          \
    X(sbx_fmsfly)       \
    X(sbx_fmstell)      \
    X(sbx_fmssave)      \
    X(sbx_nav_cmd)      \
    X(sbx_words1)       \
    X(sbx_words2)       \
    X(sbx_words3)       \
    X(sbx_fmsjoin)      \
    X(sbx_along)        \
    X(sbx_return)       \
    X(sbx_phrase)       \
    X(sbx_told)         \
    X(sbx_law)          \
    X(sbx_steady)       \
    X(sbx_life)        \
    X(sbx_due)         \
    X(sbx_motion)      \
    X(adapter_window)   \
    X(adapter_il)       \
    X(adapter_native)

#define X(name) void suite_##name(void);
TEST_SUITES
#undef X

int metar_fake_curl(int argc, char **argv); /* test_metar.c */
int winds_fake_curl(int argc, char **argv); /* test_winds.c */
int airports_fake_curl(int argc, char **argv); /* test_airports.c */

#endif
