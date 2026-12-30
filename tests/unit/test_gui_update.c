/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The client's updates, the pure half (src/gui/update.c). */
#include <stdio.h>
#include <string.h>

#include "crypto/aead.h"
#include "crypto/crypto.h"
#include "gui/adapters.h"
#include "gui/model.h"
#include "gui/settings.h"
#include "gui/unzip.h"
#include "gui/update.h"
#include "harness.h"
#include "suites.h"
#include "text/gui.h"

static void test_versions(void)
{
    /* the same order openfsdctl uses (tests/ctl/check.sh) */
    static const char *const up[] = {
        "v1.9.9",           "v2.0.0-dev.9",      "v2.0.0-dev.10", "v2.0.0-rc.1", "v2.0.0-rc.1.dev.5",
        "v2.0.0-rc.2",      "v2.0.0-rc.10",      "v2.0.0",        "v2.0.1-dev.6", "v2.0.1",
        "v2.1.0-alpha",     "v2.1.0-alpha.1",    "v2.1.0-beta",   "v2.1.0",       "v2.10.0",
    };
    size_t i, j;
    T_CASE("gui update: version order");
    for (i = 0; i < sizeof up / sizeof up[0]; i++) {
        T_ASSERT(gup_is_version(up[i]));
        for (j = 0; j < sizeof up / sizeof up[0]; j++) {
            int want = i < j ? -1 : i > j ? 1 : 0;
            if (gup_ver_cmp(up[i], up[j]) != want)
                t_fail(__FILE__, __LINE__, "%s vs %s: %d, want %d", up[i], up[j], gup_ver_cmp(up[i], up[j]), want);
        }
    }
    T_EQ_INT(gup_ver_cmp("2.0.0", "v2.0.0"), 0);
    T_CASE("gui update: what is not a version");
    T_ASSERT(!gup_is_version("dev"));
    T_ASSERT(!gup_is_version("v1.0-beta.9"));
    T_ASSERT(!gup_is_version("v2.0.0-dev.12-3-gabc1234"));
    T_ASSERT(!gup_is_version("v2.0.0-dev.12-3-gabc1234-dirty"));
    T_ASSERT(!gup_is_version("v2.0"));
    T_ASSERT(!gup_is_version("v2.0.0.1"));
    T_ASSERT(!gup_is_version("v02.0.0"));
    T_ASSERT(!gup_is_version("v2.0.0-"));
    T_ASSERT(!gup_is_version("v2.0.0-rc..1"));
    T_ASSERT(!gup_is_version(""));
    T_ASSERT(!gup_is_version(NULL));
    /* a checkout's build sorts below every release, so it is never "newer" */
    T_EQ_INT(gup_ver_cmp("v2.0.0-dev.12-3-gabc1234", "v0.0.1"), -1);
    T_EQ_INT(gup_ver_cmp("dev", "nope"), 0);
    T_CASE("gui update: development builds");
    T_ASSERT(gup_is_dev("v2.0.0-dev.12"));
    T_ASSERT(gup_is_dev("v2.0.0-rc.1.dev.12"));
    T_ASSERT(!gup_is_dev("v2.0.0-rc.1"));
    T_ASSERT(!gup_is_dev("v2.0.0"));
    T_ASSERT(!gup_is_dev("v2.0.0-xdev.1"));
    T_ASSERT(!gup_is_dev("v2.0.0-dev"));
}

static void test_channels(void)
{
    T_CASE("gui update: channels");
    T_EQ_INT(gup_channel_parse("stable"), GUP_STABLE);
    T_EQ_INT(gup_channel_parse("beta"), GUP_BETA);
    T_EQ_INT(gup_channel_parse("dev"), GUP_DEV);
    T_EQ_INT(gup_channel_parse("nightly"), -1);
    T_EQ_STR(gup_channel_name(GUP_DEV), "dev");
    T_ASSERT(gup_on_channel(GUP_STABLE, "v2.0.0", 0));
    T_ASSERT(!gup_on_channel(GUP_STABLE, "v2.0.0-rc.1", 1));
    T_ASSERT(gup_on_channel(GUP_BETA, "v2.0.0-rc.1", 1));
    T_ASSERT(!gup_on_channel(GUP_BETA, "v2.0.0-dev.3", 1));
    T_ASSERT(gup_on_channel(GUP_DEV, "v2.0.0-dev.3", 1));
    T_ASSERT(gup_on_channel(GUP_DEV, "v2.0.0", 0));
    T_ASSERT(!gup_on_channel(GUP_DEV, "v1.0-beta.9", 1)); /* not a version */
    T_ASSERT(!gup_on_channel(GUP_DEV, "terrain-1", 1));
    T_ASSERT(!gup_on_channel(GUP_STABLE, "terrain-1", 0));
    T_ASSERT(!gup_on_channel(GUP_DEV, "airports-1", 1));
    T_ASSERT(!gup_on_channel(GUP_STABLE, "airports-1", 0));
}

/* A trimmed GitHub release list: newest first by date, not by version. */
static const char releases[] =
    "[{\"tag_name\":\"terrain-1\",\"prerelease\":true,\"draft\":false,\"assets\":[" /* data for servers */
    "{\"name\":\"openfsd-terrain.bin.gz\"}]},"
    "{\"tag_name\":\"v2.1.0-rc.1.dev.50\",\"prerelease\":true,\"draft\":false,\"assets\":["
    "{\"name\":\"openfsd-client-linux-x86_64.manifest\"},{\"name\":\"openfsd-client-linux-x86_64.manifest.sig\"}]},"
    "{\"tag_name\":\"v2.1.0-rc.1\",\"prerelease\":true,\"draft\":false,\"assets\":["
    "{\"name\":\"openfsd-client-linux-x86_64.manifest\"},{\"name\":\"openfsd-client-linux-x86_64.manifest.sig\"}]},"
    "{\"tag_name\":\"v2.0.2\",\"prerelease\":false,\"draft\":true,\"assets\":["
    "{\"name\":\"openfsd-client-linux-x86_64.manifest\"},{\"name\":\"openfsd-client-linux-x86_64.manifest.sig\"}]},"
    "{\"tag_name\":\"v2.0.1\",\"prerelease\":false,\"draft\":false,\"assets\":["
    "{\"name\":\"openfsd-linux-x86_64.tar.gz\"}]},"
    "{\"tag_name\":\"v2.1.0-rc.1.dev.60\",\"prerelease\":true,\"draft\":false,\"assets\":["
    "{\"name\":\"openfsd-client-linux-x86_64.manifest\"}]},"
    "{\"tag_name\":\"v2.0.0\",\"prerelease\":false,\"draft\":false,\"author\":{\"login\":\"x\"},\"assets\":["
    "{\"name\":\"openfsd-client-linux-x86_64.manifest\",\"size\":300},{\"name\":\"openfsd-client-linux-x86_64.manifest.sig\"}]},"
    "{\"tag_name\":\"v1.0-beta.9\",\"prerelease\":true,\"draft\":false,\"assets\":["
    "{\"name\":\"openfsd-client-linux-x86_64.manifest\"},{\"name\":\"openfsd-client-linux-x86_64.manifest.sig\"}]}]";

static void test_pick(void)
{
    char tag[GUP_VERSION_MAX];
    slice j = slice_cstr(releases);
    T_CASE("gui update: the release to move to");
    /* stable: v2.0.2 is a draft, v2.0.1 has no clients */
    T_EQ_INT(gup_pick(j, GUP_STABLE, "v1.9.0", NULL, "linux-x86_64", tag), 1);
    T_EQ_STR(tag, "v2.0.0");
    T_EQ_INT(gup_pick(j, GUP_STABLE, "v2.0.0", NULL, "linux-x86_64", tag), 0);
    T_EQ_INT(gup_pick(j, GUP_BETA, "v2.0.0", NULL, "linux-x86_64", tag), 1);
    T_EQ_STR(tag, "v2.1.0-rc.1");
    /* dev: the highest version, not the first listed; rc.1.dev.60 lacks its signature */
    T_EQ_INT(gup_pick(j, GUP_DEV, "v2.0.0", NULL, "linux-x86_64", tag), 1);
    T_EQ_STR(tag, "v2.1.0-rc.1.dev.50");
    T_EQ_INT(gup_pick(j, GUP_DEV, "v2.0.0", "v2.1.0-rc.1.dev.50", "linux-x86_64", tag), 1);
    T_EQ_STR(tag, "v2.1.0-rc.1");
    /* a checkout's build: everything is newer, but it is the caller's job not to ask */
    T_EQ_INT(gup_pick(j, GUP_STABLE, "v2.0.0-dev.12-3-gabc1234", NULL, "linux-x86_64", tag), 1);
    T_EQ_INT(gup_pick(slice_cstr("{\"message\":\"API rate limit exceeded\"}"), GUP_STABLE, "v1.0.0", NULL,
                      "linux-x86_64", tag),
             -1);
    T_EQ_INT(gup_pick(slice_cstr("[1,2"), GUP_STABLE, "v1.0.0", NULL, "linux-x86_64", tag), -1);
    T_EQ_INT(gup_pick(slice_cstr("[]"), GUP_STABLE, "v1.0.0", NULL, "linux-x86_64", tag), 0);
    /* another platform's manifest is not this one's */
    T_EQ_INT(gup_pick(j, GUP_DEV, "v1.0.0", NULL, "macos", tag), 0);
    T_EQ_INT(gup_pick(j, GUP_DEV, "v1.0.0", NULL, "../x", tag), -1);
    {
        char m[GUP_NAME_MAX], g[GUP_NAME_MAX];
        T_EQ_INT(gup_manifest_names("windows-x86_64", m, g), 0);
        T_EQ_STR(m, "openfsd-client-windows-x86_64.manifest");
        T_EQ_STR(g, "openfsd-client-windows-x86_64.manifest.sig");
        T_EQ_INT(gup_manifest_names("", m, g), -1);
        T_EQ_INT(gup_manifest_names("Mac OS", m, g), -1);
    }
}

static void sign_b64(const uint8_t secret[64], const char *msg, char *out, size_t cap)
{
    uint8_t sig[64];
    size_t n;
    ed25519_sign(sig, secret, (const uint8_t *)msg, strlen(msg));
    n = base64_encode(sig, sizeof sig, out, 0);
    T_ASSERT(n < cap);
    out[n] = '\0';
}

static void test_manifest(void)
{
    static const char text[] =
        "openfsd-client-manifest 1\n"
        "version v2.1.0\n"
        "asset macos-universal openfsd-client-macos.zip "
        "0000000000000000000000000000000000000000000000000000000000000001 1200\n"
        "asset windows-x86_64 openfsd-client-windows-x86_64.exe "
        "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789 3456789\n";
    uint8_t seed[32], pub[32], secret[64], other_pub[32], other_secret[64];
    char sig[128], bad[128], why[128];
    char tampered[sizeof text];
    gup_manifest m;
    memset(seed, 7, sizeof seed);
    ed25519_keypair(pub, secret, seed);
    memset(seed, 8, sizeof seed);
    ed25519_keypair(other_pub, other_secret, seed);
    sign_b64(secret, text, sig, sizeof sig);

    T_CASE("gui update: a signed manifest");
    T_EQ_INT(gup_manifest_read(slice_cstr(text), slice_cstr(sig), pub, "windows-x86_64", &m, why, sizeof why), 0);
    T_EQ_STR(m.version, "v2.1.0");
    T_EQ_STR(m.name, "openfsd-client-windows-x86_64.exe");
    T_EQ_INT((long long)m.size, 3456789);
    T_EQ_INT(m.sha256[0], 0xab);
    T_EQ_INT(m.sha256[31], 0x89);
    {
        char nl[160];
        snprintf(nl, sizeof nl, "%s\n", sig); /* the .sig file ends in a newline */
        T_EQ_INT(gup_manifest_read(slice_cstr(text), slice_cstr(nl), pub, "macos-universal", &m, why, sizeof why), 0);
        T_EQ_STR(m.name, "openfsd-client-macos.zip");
    }

    T_CASE("gui update: what a manifest must not get past");
    T_EQ_INT(gup_manifest_read(slice_cstr(text), slice_cstr(sig), pub, "linux-x86_64", &m, why, sizeof why), -1);
    T_EQ_STR(why, TE(gui_log_manifest_no_client));
    T_EQ_INT(gup_manifest_read(slice_cstr(text), slice_cstr(sig), other_pub, "windows-x86_64", &m, why, sizeof why),
             -1);
    T_EQ_STR(why, TE(gui_log_manifest_signature));
    memcpy(tampered, text, sizeof text);
    tampered[strlen("openfsd-client-manifest 1\nversion v2.1.")] = '9'; /* v2.1.9 */
    T_EQ_INT(gup_manifest_read(slice_cstr(tampered), slice_cstr(sig), pub, "windows-x86_64", &m, why, sizeof why), -1);
    T_EQ_INT(gup_manifest_read(slice_cstr(text), slice_cstr("not base64!"), pub, "windows-x86_64", &m, why, sizeof why),
             -1);
    sign_b64(other_secret, text, bad, sizeof bad);
    T_EQ_INT(gup_manifest_read(slice_cstr(text), slice_cstr(bad), pub, "windows-x86_64", &m, why, sizeof why), -1);
    {
        /* well signed, but a name that could leave the download folder */
        static const char evil[] = "openfsd-client-manifest 1\nversion v2.1.0\n"
                                   "asset linux-x86_64 ../../.bashrc "
                                   "0000000000000000000000000000000000000000000000000000000000000001 10\n";
        sign_b64(secret, evil, bad, sizeof bad);
        T_EQ_INT(gup_manifest_read(slice_cstr(evil), slice_cstr(bad), pub, "linux-x86_64", &m, why, sizeof why), -1);
    }
    {
        static const char nover[] = "openfsd-client-manifest 1\nversion dev\n";
        sign_b64(secret, nover, bad, sizeof bad);
        T_EQ_INT(gup_manifest_read(slice_cstr(nover), slice_cstr(bad), pub, "linux-x86_64", &m, why, sizeof why), -1);
    }
    {
        static const char kind[] = "openfsd-client-manifest 2\nversion v2.1.0\n";
        sign_b64(secret, kind, bad, sizeof bad);
        T_EQ_INT(gup_manifest_read(slice_cstr(kind), slice_cstr(bad), pub, "linux-x86_64", &m, why, sizeof why), -1);
        T_EQ_STR(why, TE(gui_log_manifest_kind));
    }
}

/* the launcher's saved networks (settings.c) */
static void test_networks(void)
{
    static const char *const link1 = "openfsd://fsd.example.net:6810#qPnKiWkKfxvWZkcwaHbsYGzhBabVM___Udy7B-QixnE";
    static const char *const link2 = "openfsd://[2001:db8::1]:6810#qPnKiWkKfxvWZkcwaHbsYGzhBabVM___Udy7B-QixnE";
    static char text[GSET_MAX];
    gset a, b;
    gset_net n;
    char acct[80];
    T_CASE("gui launcher: a network from a join link");
    gset_net_init(&n, link1);
    T_EQ_STR(n.title, "fsd.example.net");
    T_EQ_STR(n.link, link1);
    T_EQ_INT(n.p2p, V2_P2P_OFF);
    gset_net_init(&n, link2);
    T_EQ_STR(n.title, "2001:db8::1");
    gset_net_init(&n, "not a link");
    T_EQ_STR(n.title, T(gui_settings_new_network));
    gset_net_init(&n, NULL);
    T_EQ_STR(n.title, T(gui_settings_new_network));
    T_EQ_INT(gset_secret_account(&n, acct), -1); /* no link, no CID */
    gset_net_init(&n, link1);
    n.cid = 1234567;
    T_EQ_INT(gset_secret_account(&n, acct), 0);
    T_ASSERT(strlen(acct) == 64 + 1 + 7 && strcmp(acct + 64, ":1234567") == 0);

    T_CASE("gui launcher: a file from before the launcher becomes network 1");
    gset_defaults(&a);
    {
        char old[600];
        gm_str t;
        gm_str_init(&t, old, sizeof old);
        gm_str_puts(&t, "link ");
        gm_str_puts(&t, link1);
        gm_str_puts(&t, "\ncid 1003\nlabel OBS1\nname Jane Doe\np2p group\np2p-group FLYIN\n");
        T_EQ_INT(gset_parse(&a, old, t.n), 0);
    }
    gset_migrate(&a);
    T_EQ_INT((long long)a.nnet, 1);
    T_EQ_INT(a.sel, 0);
    T_EQ_STR(a.net[0].title, "fsd.example.net");
    T_EQ_INT((long long)a.net[0].cid, 1003);
    T_EQ_STR(a.net[0].label, "OBS1");
    T_EQ_STR(a.net[0].real_name, "Jane Doe");
    T_EQ_INT(a.net[0].p2p, V2_P2P_GROUP);
    T_EQ_STR(a.net[0].p2p_group, "FLYIN");
    T_EQ_INT(a.net[0].remember, 0);
    gset_defaults(&b);
    gset_migrate(&b); /* nothing saved: no network */
    T_EQ_INT((long long)b.nnet, 0);
    T_EQ_INT(b.sel, -1);

    T_CASE("gui launcher: networks round trip; the selected one is also in the old lines");
    gset_net_init(&n, link2);
    memcpy(n.title, "Test network", sizeof "Test network");
    n.cid = 1004;
    n.remember = 1;
    n.saved = 1;
    T_EQ_INT(gset_net_add(&a, &n), 1);
    gset_net_select(&a, 1);
    T_ASSERT(gset_format(&a, text, sizeof text) > 0);
    T_ASSERT(strstr(text, "net 2 title Test network\n") != NULL);
    T_ASSERT(strstr(text, "net 2 remember on\nnet 2 saved on\n") != NULL);
    T_ASSERT(strstr(text, "net 1 saved") == NULL);
    T_ASSERT(strstr(text, "net 1 remember off\n") != NULL);
    T_ASSERT(strstr(text, "net-selected 2\n") != NULL);
    T_ASSERT(strstr(text, "\ncid 1004\n") != NULL); /* the old lines: the selected network */
    T_ASSERT(strstr(text, "password") == NULL || strstr(text, "No password") != NULL);
    gset_defaults(&b);
    T_EQ_INT(gset_parse(&b, text, strlen(text)), 0);
    gset_migrate(&b);
    T_EQ_INT((long long)b.nnet, 2);
    T_EQ_INT(b.sel, 1);
    T_ASSERT(memcmp(&b.net[0], &a.net[0], sizeof a.net[0]) == 0);
    T_ASSERT(memcmp(&b.net[1], &a.net[1], sizeof a.net[1]) == 0);
    T_EQ_INT((long long)b.cid, 1004);

    T_CASE("gui launcher: removing a network keeps the selection");
    gset_net_select(&b, 0);
    gset_net_remove(&b, 1);
    T_EQ_INT((long long)b.nnet, 1);
    T_EQ_INT(b.sel, 0);
    T_EQ_INT((long long)b.cid, 1003);
    gset_net_remove(&b, 0);
    T_EQ_INT((long long)b.nnet, 0);
    T_EQ_INT(b.sel, -1);
    gset_net_remove(&b, 5); /* nothing there */
    {
        int i;
        gset_defaults(&b);
        for (i = 0; i < (int)GSET_NETS; i++)
            T_EQ_INT(gset_net_add(&b, &n), i);
        T_EQ_INT(gset_net_add(&b, &n), -1); /* full */
        T_ASSERT(gset_format(&b, text, sizeof text) > 0); /* fits */
    }

    T_CASE("gui launcher: network lines that are skipped");
    gset_defaults(&b);
    {
        static const char bad[] = "net 0 title Zero\nnet 17 title Seventeen\nnet x title X\n"
                                  "net 2 cid 0\nnet 2 link has space\nnet 2 remember maybe\nnet-selected 99\n";
        T_EQ_INT(gset_parse(&b, bad, sizeof bad - 1), 0);
    }
    gset_migrate(&b);
    T_EQ_INT((long long)b.nnet, 2); /* net 2's lines made two (1 a blank) */
    T_EQ_INT((long long)b.net[1].cid, 0);
    T_EQ_STR(b.net[1].link, "");
    T_EQ_INT(b.net[1].remember, 0);
    T_EQ_INT(b.sel, 0);
}

/* adapter lines: only this platform's count; a bad or repeated one spoils the manifest */
static void test_manifest_adapters(void)
{
    static const char text[] =
        "openfsd-client-manifest 1\n"
        "version v2.1.0\n"
        "asset windows-x86_64 openfsd-client-windows-x86_64.exe "
        "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789 3456789\n"
        "adapter vpilot windows-x86_64 openfsd-adapter-vpilot-windows-x86_64.zip "
        "1111111111111111111111111111111111111111111111111111111111111111 4144919\n"
        "adapter other linux-x86_64 openfsd-adapter-other-linux-x86_64.zip "
        "2222222222222222222222222222222222222222222222222222222222222222 10\n"
        "someday a line this client does not know\n";
    uint8_t seed[32], pub[32], secret[64];
    char sig[128], why[128];
    gup_manifest m;
    const gup_adapter *a;
    memset(seed, 9, sizeof seed);
    ed25519_keypair(pub, secret, seed);

    T_CASE("gui update: a manifest's adapters");
    sign_b64(secret, text, sig, sizeof sig);
    T_EQ_INT(gup_manifest_read(slice_cstr(text), slice_cstr(sig), pub, "windows-x86_64", &m, why, sizeof why), 0);
    T_EQ_INT((long long)m.nadapters, 1);
    a = gup_manifest_adapter(&m, "vpilot");
    T_ASSERT(a != NULL);
    if (a != NULL) {
        T_EQ_STR(a->file.name, "openfsd-adapter-vpilot-windows-x86_64.zip");
        T_EQ_INT((long long)a->file.size, 4144919);
        T_EQ_INT(a->file.sha256[0], 0x11);
    }
    T_ASSERT(gup_manifest_adapter(&m, "other") == NULL); /* another platform's */
    T_ASSERT(gup_manifest_adapter(&m, "nope") == NULL);
    T_ASSERT(gup_adapter_id_ok("vpilot"));
    T_ASSERT(!gup_adapter_id_ok(""));
    T_ASSERT(!gup_adapter_id_ok("../x"));
    T_ASSERT(!gup_adapter_id_ok("VPilot"));
    T_ASSERT(!gup_adapter_id_ok("abcdefghijklmnopq"));

    T_CASE("gui update: adapter lines a manifest must not get past");
    {
        static const char twice[] =
            "openfsd-client-manifest 1\nversion v2.1.0\n"
            "asset linux-x86_64 openfsd-client-linux-x86_64 "
            "0000000000000000000000000000000000000000000000000000000000000001 10\n"
            "adapter a linux-x86_64 a.zip 0000000000000000000000000000000000000000000000000000000000000001 10\n"
            "adapter a linux-x86_64 b.zip 0000000000000000000000000000000000000000000000000000000000000001 10\n";
        static const char evil[] =
            "openfsd-client-manifest 1\nversion v2.1.0\n"
            "asset linux-x86_64 openfsd-client-linux-x86_64 "
            "0000000000000000000000000000000000000000000000000000000000000001 10\n"
            "adapter a linux-x86_64 ../a.zip 0000000000000000000000000000000000000000000000000000000000000001 10\n";
        static const char badid[] =
            "openfsd-client-manifest 1\nversion v2.1.0\n"
            "asset linux-x86_64 openfsd-client-linux-x86_64 "
            "0000000000000000000000000000000000000000000000000000000000000001 10\n"
            "adapter A/b linux-x86_64 a.zip 0000000000000000000000000000000000000000000000000000000000000001 10\n";
        static const char short_[] =
            "openfsd-client-manifest 1\nversion v2.1.0\n"
            "asset linux-x86_64 openfsd-client-linux-x86_64 "
            "0000000000000000000000000000000000000000000000000000000000000001 10\n"
            "adapter a linux-x86_64 a.zip 00 10\n";
        sign_b64(secret, twice, sig, sizeof sig);
        T_EQ_INT(gup_manifest_read(slice_cstr(twice), slice_cstr(sig), pub, "linux-x86_64", &m, why, sizeof why), -1);
        sign_b64(secret, evil, sig, sizeof sig);
        T_EQ_INT(gup_manifest_read(slice_cstr(evil), slice_cstr(sig), pub, "linux-x86_64", &m, why, sizeof why), -1);
        sign_b64(secret, badid, sig, sizeof sig);
        T_EQ_INT(gup_manifest_read(slice_cstr(badid), slice_cstr(sig), pub, "linux-x86_64", &m, why, sizeof why), -1);
        sign_b64(secret, short_, sig, sizeof sig);
        T_EQ_INT(gup_manifest_read(slice_cstr(short_), slice_cstr(sig), pub, "linux-x86_64", &m, why, sizeof why),
                 -1);
    }
}

/* a stored zip entry, as tools/client-dist.sh (python's zipfile) writes them */
static size_t zip_entry(uint8_t *z, size_t at, const char *name, const char *data, uint16_t flags, uint16_t method)
{
    size_t nl = strlen(name), dl = strlen(data);
    uint32_t crc = guz_crc32((const uint8_t *)data, dl);
    uint8_t *h = z + at;
    memset(h, 0, 30);
    h[0] = 0x50, h[1] = 0x4b, h[2] = 0x03, h[3] = 0x04;
    h[4] = 20;
    h[6] = (uint8_t)flags, h[7] = (uint8_t)(flags >> 8);
    h[8] = (uint8_t)method;
    h[14] = (uint8_t)crc, h[15] = (uint8_t)(crc >> 8), h[16] = (uint8_t)(crc >> 16), h[17] = (uint8_t)(crc >> 24);
    h[18] = h[22] = (uint8_t)dl;
    h[19] = h[23] = (uint8_t)(dl >> 8);
    h[26] = (uint8_t)nl;
    memcpy(h + 30, name, nl);
    memcpy(h + 30 + nl, data, dl);
    return at + 30 + nl + dl;
}

static size_t zip_end(uint8_t *z, size_t at)
{
    memset(z + at, 0, 22);
    z[at] = 0x50, z[at + 1] = 0x4b, z[at + 2] = 0x05, z[at + 3] = 0x06;
    return at + 22;
}

/* 1 if guz_next reads every entry and stops cleanly; -1 at the first refusal */
static int zip_walk(const uint8_t *z, size_t n, int *entries)
{
    size_t off = 0;
    guz_entry e;
    text_ref why = NULL;
    int r;
    *entries = 0;
    while ((r = guz_next(z, n, &off, &e, &why)) == 1)
        (*entries)++;
    return r == 0 ? 1 : -1;
}

static void test_unzip(void)
{
    static uint8_t z[4096];
    size_t n, off = 0;
    guz_entry e;
    text_ref why = NULL;
    int entries;

    T_CASE("gui update: CRC-32");
    T_EQ_INT((long long)guz_crc32((const uint8_t *)"123456789", 9), 0xcbf43926ll);
    T_EQ_INT((long long)guz_crc32((const uint8_t *)"", 0), 0);

    T_CASE("gui update: a stored zip, entry by entry");
    n = zip_entry(z, 0, "OpenfsdVpilot.exe", "MZ program", 0, 0);
    n = zip_entry(z, n, "driver/", "", 0, 0);
    n = zip_entry(z, n, "driver/a.dll", "dll bytes", 0x0800, 0); /* UTF-8 names flag: fine */
    n = zip_end(z, n);
    T_EQ_INT(guz_next(z, n, &off, &e, &why), 1);
    T_EQ_STR(e.name, "OpenfsdVpilot.exe");
    T_EQ_INT((long long)e.size, 10);
    T_ASSERT(memcmp(e.data, "MZ program", 10) == 0);
    T_EQ_INT(e.dir, 0);
    T_EQ_INT(guz_next(z, n, &off, &e, &why), 1);
    T_EQ_STR(e.name, "driver/");
    T_EQ_INT(e.dir, 1);
    T_EQ_INT(guz_next(z, n, &off, &e, &why), 1);
    T_EQ_STR(e.name, "driver/a.dll");
    T_EQ_INT(guz_next(z, n, &off, &e, &why), 0);

    T_CASE("gui update: zip entries the client refuses");
    {
        static const char *const bad[] = {"../evil.dll", "a/../../evil", "/etc/passwd", "C:x", "a\\b", "a//b",
                                          "./a", "a/./b", "..", "con?", "a\001b"};
        size_t i;
        for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            n = zip_end(z, zip_entry(z, 0, bad[i], "x", 0, 0));
            T_EQ_INT(zip_walk(z, n, &entries), -1);
        }
    }
    n = zip_end(z, zip_entry(z, 0, "a.dll", "x", 0x0001, 0)); /* encrypted */
    T_EQ_INT(zip_walk(z, n, &entries), -1);
    n = zip_end(z, zip_entry(z, 0, "a.dll", "x", 0x0008, 0)); /* data descriptor */
    T_EQ_INT(zip_walk(z, n, &entries), -1);
    n = zip_end(z, zip_entry(z, 0, "a.dll", "x", 0, 8)); /* deflated */
    T_EQ_INT(zip_walk(z, n, &entries), -1);
    n = zip_end(z, zip_entry(z, 0, "a.dll", "abc", 0, 0));
    z[30 + 5] ^= 1; /* the data, not its CRC */
    T_EQ_INT(zip_walk(z, n, &entries), -1);
    n = zip_entry(z, 0, "a.dll", "abcdef", 0, 0);
    T_EQ_INT(zip_walk(z, n - 2, &entries), -1); /* cut short */
    T_EQ_INT(zip_walk(z, 0, &entries), -1);
    T_EQ_INT(zip_walk((const uint8_t *)"not a zip at all", 16, &entries), -1);
    n = zip_end(z, zip_entry(z, 0, "dir/", "x", 0, 0)); /* a directory with data */
    T_EQ_INT(zip_walk(z, n, &entries), -1);
    n = zip_end(z, 0); /* empty: fine */
    T_EQ_INT(zip_walk(z, n, &entries), 1);
    T_EQ_INT(entries, 0);
}

/* the list of a release's adapters */
static void test_list(void)
{
#define H1 "1111111111111111111111111111111111111111111111111111111111111111"
#define H2 "2222222222222222222222222222222222222222222222222222222222222222"
    static const char text[] =
        "openfsd-adapters-manifest 1\n"
        "version v2.1.0\n"
        "adapter vpilot windows-x86_64 1.0.3 openfsd-adapter-vpilot-1.0.3-windows-x86_64.zip " H1 " 4144919\n"
        "supports vpilot windows-x86_64 3.12.1 3.12.2\n"
        "builds vpilot windows-x86_64 3.12.1=0.4.77.1  3.12.2=#5300000\n"
        "someday vpilot windows-x86_64 what this client does not know\n"
        "adapter vrc windows-x86_64 0.9.0 openfsd-adapter-vrc-0.9.0-windows-x86_64.zip " H2 " 99\n"
        "adapter xpilot macos 1.2.0 openfsd-adapter-xpilot-1.2.0-macos.zip " H2 " 10\n";
    static const char *const bad[] = {
        "",
        "openfsd-client-manifest 1\nversion v2.1.0\n",
        "openfsd-adapters-manifest 2\nversion v2.1.0\n",
        "openfsd-adapters-manifest 1\n",
        "openfsd-adapters-manifest 1\nserial 7\n", /* from before the adapters were in the releases */
        "openfsd-adapters-manifest 1\nversion\n",
        "openfsd-adapters-manifest 1\nversion newest\n",
        "openfsd-adapters-manifest 1\nversion v2.1.0\nadapter a linux-x86_64 1.0.0 ../a.zip " H1 " 10\n",
        "openfsd-adapters-manifest 1\nversion v2.1.0\nadapter a linux-x86_64 ../1 a.zip " H1 " 10\n",
        "openfsd-adapters-manifest 1\nversion v2.1.0\nadapter a linux-x86_64 1.0.0 a.zip 00 10\n",
        "openfsd-adapters-manifest 1\nversion v2.1.0\nadapter A/b linux-x86_64 1.0.0 a.zip " H1 " 10\n",
        "openfsd-adapters-manifest 1\nversion v2.1.0\nadapter a linux-x86_64 1.0.0 a.zip " H1 " 10\n"
        "adapter a linux-x86_64 1.0.1 b.zip " H1 " 10\n",
        "openfsd-adapters-manifest 1\nversion v2.1.0\nsupports a linux-x86_64 1.0\n",
        "openfsd-adapters-manifest 1\nversion v2.1.0\nadapter a linux-x86_64 1.0.0 a.zip " H1 " 10\n"
        "supports a linux-x86_64 1.0\x1b[2J\n",
        "openfsd-adapters-manifest 1\nversion v2.1.0\nbuilds a linux-x86_64 1.0=#1\n",
        "openfsd-adapters-manifest 1\nversion v2.1.0\nadapter a linux-x86_64 1.0.0 a.zip " H1 " 10\n"
        "builds a linux-x86_64 1.0\n",
        "openfsd-adapters-manifest 1\nversion v2.1.0\nadapter a linux-x86_64 1.0.0 a.zip " H1 " 10\n"
        "builds a linux-x86_64 1.0=\n",
        "openfsd-adapters-manifest 1\nversion v2.1.0\nadapter a linux-x86_64 1.0.0 a.zip " H1 " 10\n"
        "builds a linux-x86_64 =#1\n",
        "openfsd-adapters-manifest 1\nversion v2.1.0\nadapter a linux-x86_64 1.0.0 a.zip " H1 " 10\n"
        "builds a linux-x86_64 1.0=#\n",
        "openfsd-adapters-manifest 1\nversion v2.1.0\nadapter a linux-x86_64 1.0.0 a.zip " H1 " 10\n"
        "builds a linux-x86_64 1.0=1=2\n",
    };
#undef H1
#undef H2
    uint8_t seed[32], pub[32], secret[64], other_pub[32], other_secret[64];
    char sig[128], why[128];
    gup_list l;
    gup_manifest m;
    const gup_listed *a;
    size_t i;
    memset(seed, 9, sizeof seed);
    ed25519_keypair(pub, secret, seed);
    memset(seed, 10, sizeof seed);
    ed25519_keypair(other_pub, other_secret, seed);

    T_CASE("gui update: the list of a release's adapters");
    sign_b64(secret, text, sig, sizeof sig);
    T_EQ_INT(gup_list_read(slice_cstr(text), slice_cstr(sig), pub, "windows-x86_64", &l, why, sizeof why), 0);
    T_EQ_STR(l.version, "v2.1.0");
    T_EQ_INT((long long)l.n, 2);
    a = gup_list_find(&l, "vpilot");
    T_ASSERT(a != NULL);
    if (a != NULL) {
        T_EQ_STR(a->version, "1.0.3");
        T_EQ_STR(a->supports, "3.12.1 3.12.2");
        T_EQ_STR(a->builds, "3.12.1=0.4.77.1 3.12.2=#5300000");
        T_EQ_STR(a->file.name, "openfsd-adapter-vpilot-1.0.3-windows-x86_64.zip");
        T_EQ_INT((long long)a->file.size, 4144919);
    }
    a = gup_list_find(&l, "vrc");
    T_ASSERT(a != NULL && a->supports[0] == '\0' && a->builds[0] == '\0');
    T_ASSERT(gup_list_find(&l, "xpilot") == NULL); /* another platform's */
    T_EQ_INT(gup_list_read(slice_cstr(text), slice_cstr(sig), pub, "linux-x86_64", &l, why, sizeof why), 0);
    T_EQ_INT((long long)l.n, 0); /* none for this platform is an answer */

    T_CASE("gui update: the list and the client's manifest do not pass for each other");
    T_EQ_INT(gup_manifest_read(slice_cstr(text), slice_cstr(sig), pub, "windows-x86_64", &m, why, sizeof why), -1);

    T_CASE("gui update: a list that must not be believed");
    T_EQ_INT(gup_list_read(slice_cstr(text), slice_cstr(sig), other_pub, "windows-x86_64", &l, why, sizeof why), -1);
    T_EQ_INT((long long)l.n, 0);
    {
        char changed[sizeof text];
        memcpy(changed, text, sizeof text);
        changed[strcspn(changed, "v") + 9u] ^= 1; /* the version: v3.1.0 */
        T_EQ_INT(gup_list_read(slice_cstr(changed), slice_cstr(sig), pub, "windows-x86_64", &l, why, sizeof why), -1);
    }
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        sign_b64(secret, bad[i], sig, sizeof sig);
        if (gup_list_read(slice_cstr(bad[i]), slice_cstr(sig), pub, "linux-x86_64", &l, why, sizeof why) != -1 || l.n != 0)
            t_fail(__FILE__, __LINE__, "bad list %d was read", (int)i);
        t_checks++;
    }
}

/* the update settings survive client.conf (settings.c) */
static void test_settings(void)
{
    gset a, b;
    char text[4096];
    T_CASE("gui update: settings");
    gset_defaults(&a);
    T_ASSERT(a.updates == 1 && a.update_channel == -1 && a.update_skip[0] == '\0');
    T_ASSERT(gset_format(&a, text, sizeof text) > 0);
    T_ASSERT(strstr(text, "update") == NULL); /* defaults are not written */
    a.updates = 0;
    a.update_channel = GUP_BETA;
    memcpy(a.update_skip, "v2.1.0-rc.2", sizeof "v2.1.0-rc.2");
    T_ASSERT(gset_format(&a, text, sizeof text) > 0);
    T_ASSERT(strstr(text, "updates off\n") != NULL);
    T_ASSERT(strstr(text, "update-channel beta\n") != NULL);
    T_ASSERT(strstr(text, "update-skip v2.1.0-rc.2\n") != NULL);
    gset_defaults(&b);
    T_ASSERT(gset_parse(&b, text, strlen(text)) == 0);
    T_ASSERT(b.updates == 0 && b.update_channel == GUP_BETA && strcmp(b.update_skip, "v2.1.0-rc.2") == 0);
    /* nonsense keeps the defaults */
    gset_defaults(&b);
    {
        static const char bad[] = "updates maybe\nupdate-channel nightly\nupdate-skip ../../x\n";
        T_ASSERT(gset_parse(&b, bad, sizeof bad - 1) == 0);
    }
    T_ASSERT(b.updates == 1 && b.update_channel == -1 && b.update_skip[0] == '\0');
}

void suite_gui_update(void)
{
    test_settings();
    test_networks();
    test_versions();
    test_channels();
    test_pick();
    test_manifest();
    test_manifest_adapters();
    test_unzip();
    test_list();
}
