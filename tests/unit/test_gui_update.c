/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The client's updates, the pure half (src/gui/update.c). */
#include <stdio.h>
#include <string.h>

#include "crypto/aead.h"
#include "crypto/crypto.h"
#include "gui/settings.h"
#include "gui/update.h"
#include "harness.h"
#include "suites.h"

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
}

/* A trimmed GitHub release list: newest first by date, not by version. */
static const char releases[] =
    "[{\"tag_name\":\"v2.1.0-rc.1.dev.50\",\"prerelease\":true,\"draft\":false,\"assets\":["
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
    T_ASSERT(strstr(why, "no client for this computer") != NULL);
    T_EQ_INT(gup_manifest_read(slice_cstr(text), slice_cstr(sig), other_pub, "windows-x86_64", &m, why, sizeof why),
             -1);
    T_ASSERT(strstr(why, "signature") != NULL);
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
        T_ASSERT(strstr(why, "unknown kind") != NULL);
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
    test_versions();
    test_channels();
    test_pick();
    test_manifest();
}
