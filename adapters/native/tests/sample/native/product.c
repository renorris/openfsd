/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sample client as a product: what a client's private part has in its
 * product.c. The hashes come from the build (adapters/native/tests/build.sh). */
#include "client.h"

#include "sample_gen.h"

static const oan_file files[] = {{"sample-lib.dll", SAMPLE_LIB_SHA256}};

/* The same program with a few bytes changed at its end, as other builds: their targets are wrong on purpose. */
static const oan_build builds[] = {
    {"1.0", SAMPLE_SHA256, 1, files, 1},
    {"1.1", SAMPLE_MISSING_SHA256, 2, NULL, 0},
    {"1.2", SAMPLE_TWICE_SHA256, 4, NULL, 0},
    {"1.3", SAMPLE_BYTES_SHA256, 8, NULL, 0},
};

static const oan_find find[] = {
    {OAN_FIND_REG, OAN_ROOT_HKCU, "Software\\openfsd-sample-client", "Dir"},
    {OAN_FIND_DIR, OAN_ROOT_LOCALAPPDATA, "openfsd-sample-client", NULL},
};
static const char *const args[] = {"--from-product", "a value with \"quotes\""};
static const char *const refused[] = {"-server"};

const oan_product oan_product_info = {
    OAN_ABI, "sample", "Sample Client", "sample.exe",
    find, sizeof find / sizeof find[0],
    builds, sizeof builds / sizeof builds[0],
    args, sizeof args / sizeof args[0],
    refused, sizeof refused / sizeof refused[0],
    5000,
};
