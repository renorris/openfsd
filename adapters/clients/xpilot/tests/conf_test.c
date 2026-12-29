/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The settings copy: what is taken over, what never is, and files that are odd or broken. Invented values only.
 *   conf_test */
#include <stdio.h>
#include <string.h>

#include "../native/conf.h"
#include "core/json.h"

static int bad;
#define OK(c) do { if (!(c)) { printf("FAILED line %d: %s\n", __LINE__, #c); bad++; } } while (0)
static char out[CONF_MAX + 8192];
static int run(const char *in, size_t n)
{
    static json_tok t[4096];
    buf b;
    int r, k;
    buf_init(&b, CONF_MAX + 4096);
    r = conf_make(in, n, 16, "Test \"Pilot\" Caf\xc3\xa9", &b);
    OK(!b.err && b.len < sizeof out);
    memcpy(out, b.p, b.len);
    out[b.len] = 0;
    OK(json_parse(slice_make(out, b.len), t, 4096) > 0 && t[0].kind == JSON_OBJECT); /* always complete */
    k = json_get(t, 0, "VatsimId");
    OK(k > 0 && t[k].raw.n == 2 && memcmp(t[k].raw.p, "16", 2) == 0);
    OK(json_get(t, 0, "MicrophoneCalibrated") > 0 && json_get(t, 0, "SilenceModelInstall") > 0); /* no first-run questions */
    OK(json_get(t, 0, "VatsimPassword") < 0 && json_get(t, 0, "ServerName") < 0 && json_get(t, 0, "CachedServers") < 0);
    OK(strstr(out, "SECRET") == NULL && strstr(out, "7654321") == NULL && strstr(out, "Invented") == NULL);
    buf_free(&b);
    return r;
}
#define ACCOUNT "\"VatsimId\":\"7654321\",\"VatsimPassword\":\"SECRETxyz==\",\"Name\":\"Invented Person\",\"ServerName\":\"AUTOMATIC\"," \
                "\"CachedServers\":[{\"Name\":\"SECRET-1\",\"Address\":\"SECRET\"}],"
#define REST "\"Com1Volume\":37,\"InputDevice\":\"Mikrofon (Ger\xc3\xa4t) \xe2\x80\x93 \xf0\x9f\x8e\xa4\",\"VisualMachines\":[\"10.1.1.1\",\"b\"]," \
             "\"RecentConnection\":{\"Callsign\":\"INV123\",\"TypeCode\":\"B738\"},\"SpeakerDevice\":\"a\\\\b \\\"q\\\" \\u00e9\""
/* the xPilot for macOS has another form for its file: it takes over what it names, and nothing is added */
static int pick(const char *in, size_t n)
{
    static const char *const keep[] = {"Com1Volume", "Missing", "VisualMachines", "SpeakerDevice"};
    buf b;
    int r;
    buf_init(&b, CONF_MAX);
    r = conf_pick(in, n, keep, sizeof keep / sizeof keep[0], &b);
    OK(!b.err && b.len < sizeof out && (r || b.len == 0));
    if (b.len > 0)
        memcpy(out, b.p, b.len);
    out[b.len] = 0;
    OK(strstr(out, "SECRET") == NULL && strstr(out, "7654321") == NULL && strstr(out, "Invented") == NULL);
    buf_free(&b);
    return r;
}
int main(void)
{
    static const char good[] = "{" ACCOUNT REST "}", bom[] = "\xef\xbb\xbf{" ACCOUNT REST "}\r\n";
    static const char utf16[] = "\xff\xfe{\0\"\0A\0\"\0:\0" "1\0}\0";
    static char big[CONF_MAX + 1], nul[600];
    size_t i, cuts = 0;
    int k;
    for (k = 0; k < 2; k++) {
        OK(run(k ? bom : good, k ? sizeof bom - 1 : sizeof good - 1) == 1);
        OK(strstr(out, "\"Com1Volume\":37") && strstr(out, "Ger\xc3\xa4t) \xe2\x80\x93 \xf0\x9f\x8e\xa4\"") && strstr(out, "[\"10.1.1.1\",\"b\"]"));
        OK(strstr(out, "{\"Callsign\":\"INV123\",\"TypeCode\":\"B738\"}") && strstr(out, "\"a\\\\b \\\"q\\\" \\u00e9\""));
    }
    OK(run(NULL, 0) == 0 && strstr(out, "WindowConfig"));
    OK(run("", 0) == 0 && strstr(out, "WindowConfig"));
    OK(run("\xef\xbb\xbf", 3) == 0);
    OK(run("[]", 2) == 0);
    OK(run("null", 4) == 0);
    OK(run(utf16, sizeof utf16 - 1) == 0);
    OK(run(nul, sizeof nul) == 0); /* what a power cut leaves */
    memset(big, ' ', sizeof big);
    OK(run(big, sizeof big) == 0);
    for (i = 1; i < sizeof good - 1; i++) /* cut off anywhere */
        cuts += run(good, i) == 0;
    OK(cuts == sizeof good - 2);
    for (i = 0; i < sizeof good - 1; i++) { /* one byte damaged: either read or not, never a broken result */
        char c[sizeof good];
        memcpy(c, good, sizeof good);
        c[i] = (char)(c[i] ^ 0x15);
        (void)run(c, sizeof good - 1);
    }
    OK(pick(good, sizeof good - 1) == 1);
    OK(strcmp(out, "{\"Com1Volume\":37,\"VisualMachines\":[\"10.1.1.1\",\"b\"],\"SpeakerDevice\":\"a\\\\b \\\"q\\\" \\u00e9\"}\n") == 0);
    OK(pick(bom, sizeof bom - 1) == 1);
    OK(pick("{}", 2) == 1 && strcmp(out, "{}\n") == 0);
    OK(pick(NULL, 0) == 0 && pick("", 0) == 0 && pick("[]", 2) == 0 && pick(big, sizeof big) == 0);
    for (i = 1; i < sizeof good - 1; i++)
        OK(pick(good, i) == 0);
    puts(bad ? "conf_test FAILED" : "conf_test ok");
    return bad != 0;
}
