/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* TEST ONLY: the sample client. run.sh gives its hash. */
#include "adapters/native/client.h"
#include "sample-hash.h"

static const oan_build BUILDS[] = {{"1.0", SAMPLE_SHA256, 1u, NULL, 0}};
static const char *const ARGS[] = {"--with-openfsd"};
const oan_product oan_product_info = {
    OAN_ABI, "sample", "Sample Client", "Contents/MacOS/SampleClient", NULL, 0, BUILDS, 1, ARGS, 1, NULL, 0, 0, NULL, NULL, NULL
};
