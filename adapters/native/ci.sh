#!/bin/bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# What CI runs for the native adapter part, without any client's private part:
# builds it for Windows x86 and x64 with mingw-w64, makes an adapter for the
# tests' own sample client with build.sh, and runs the unit tests of the pure
# half here. The tests on Windows itself (tests/run.c) need Windows.
set -euo pipefail
cd "$(dirname "$0")/../.."
unset OPENFSD_ADAPTERS_PRIVATE
adapters/native/tests/build.sh
for arch in x86 x64; do
    for f in openfsd-sample.exe openfsd-sample.dll openfsd_adapter.dll LICENSE.txt LICENSE-MinHook.txt LICENSE-Monocypher.txt; do
        test -s "build/adapters-native/tests/$arch/adapter/$f"
    done
    test "$(find "build/adapters-native/tests/$arch/adapter" -type f | wc -l)" -eq 6
done
make build/unit-tests
./build/unit-tests adapter_native
