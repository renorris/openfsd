#!/bin/bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The voice window's logic on this computer, under ASan and UBSan: adapters/native/tests/voice.sh [OUT]
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
nat=$here/.. src=$here/../../../src gen=$here/../../../build/gen
make -s -C "$here/../../.." build/gen/text/stamp # the words of locale/
words=("$src/core/text.c" "$gen"/text/{langs,adapters}.c)
out=${1:-$(mktemp -d)}
[ -n "${1:-}" ] || trap 'rm -rf "$out"' EXIT
mkdir -p "$out"
build() { # NAME SOURCES...
    local name=$1
    shift
    "${CC:-cc}" -std=c99 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Werror -Wpedantic \
        -I"$nat" -I"$src" -I"$gen" -o "$out/$name" "$@" "$nat/voicelist.c" "$nat/voiceview.c" "$nat/voicewav.c" "${words[@]}" -lm
    "$out/$name"
}
build voice-test "$here/voice_test.c"
build voicecore-test "$here/voicecore_test.c" "$nat/voicecore.c"

# and with the real adapter library, when it was built (make adapter-lib): never connected, without a sanitizer
lib=$here/../../../build/adapter/libopenfsd_adapter.a
if [ -f "$lib" ]; then
    # no test ever opens this computer's devices: a library that does not know this variable is not run
    export OPENFSD_VOICE_TEST=1
    LC_ALL=C grep -qa OPENFSD_VOICE_TEST "$lib" || { echo "$lib is too old: make adapter-lib" >&2; exit 1; }
    frameworks=()
    [ "$(uname)" != Darwin ] || frameworks=(-framework CoreAudio -framework AudioToolbox -framework CoreFoundation -framework ApplicationServices)
    "${CC:-cc}" -std=c99 -g -O1 -Wall -Wextra -Werror -Wpedantic -I"$nat" -I"$src" -I"$gen" -o "$out/voicelib-test" "$here/voicelib_test.c" \
        "$nat/voicecore.c" "$nat/voicelist.c" "$nat/voiceview.c" "$nat/voicewav.c" "${words[@]}" "$lib" ${frameworks[@]+"${frameworks[@]}"} -lpthread -ldl -lm
    mkdir -p "$out/state"
    "$out/voicelib-test" "$out/state"
fi
