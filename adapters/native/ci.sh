#!/bin/bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# What CI runs for the native adapter part, without any client's own part:
# builds it for Windows x86 and x64 with mingw-w64, makes an adapter for the
# tests' own sample client with build.sh, and runs the unit tests of the pure
# half here. The tests on Windows itself (tests/run.c) need Windows.
set -euo pipefail
cd "$(dirname "$0")/../.."
unset OPENFSD_ADAPTERS_DIR
export OPENFSD_VOICE_TEST=1 # nothing here opens the devices of the computer it runs on
adapters/native/tests/build.sh
for arch in x86 x64; do
    for f in openfsd-sample.exe openfsd-sample.dll openfsd_adapter.dll LICENSE.txt LICENSE-MinHook.txt LICENSE-Monocypher.txt \
        LICENSE-Opus.txt LICENSE-miniaudio.txt; do
        test -s "build/adapters-native/tests/$arch/adapter/$f"
    done
    test "$(find "build/adapters-native/tests/$arch/adapter" -type f | wc -l)" -eq 8
done
make build/unit-tests
./build/unit-tests adapter_native
# the voice window: its logic here, by itself and with the real library; and that its demo for Windows builds
make -j4 adapter-lib
adapters/native/tests/voice.sh
adapters/native/tests/voicedemo.sh >/dev/null
