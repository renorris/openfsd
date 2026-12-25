#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The adapter with a simulator of our own under vPilot (sim/), for runs on a test computer that has none:
# tests/build.sh OUTDIR. As package.sh, whose settings it takes. Never for a package.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
VPILOT_TEST_MODULE=$here/sim/sim.csproj "$here/../package.sh" "$1" 0.0.1-test
