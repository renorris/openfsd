#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Builds the tests of the native adapter part for Windows, x86 and x64:
#
#   adapters/native/tests/build.sh [x86|x64]
#
# makes build/adapters-native/tests/ARCH/ with run.exe, the sample client in
# client/ (and in other builds beside it), and its adapter in adapter/, made by
# adapters/native/build.sh the way a real one is. Copy the directory to a
# Windows computer and start run.exe there, on the desktop of a user who is
# signed in: in a session without one (over SSH) windows are never really shown
# and Windows does some things in another order. It needs no network. When the
# adapter library is built (make adapter-windows), adapter-real/ is the same
# adapter with it, for run.exe server.
set -eu
root=$(cd "$(dirname "$0")/../../.." && pwd)
here=$root/adapters/native/tests
for arch in ${1:-x86 x64}; do
    case $arch in
    x86) triple=i686-w64-mingw32 ;;
    x64) triple=x86_64-w64-mingw32 ;;
    *) echo "x86 or x64" >&2; exit 1 ;;
    esac
    out=$root/build/adapters-native/tests/$arch
    nat=$root/build/adapters-native/$arch
    make -s -C "$root" "adapters-native-$arch" # the words, for what is built before the adapter
    rm -rf "$out"
    mkdir -p "$out/client" "$out/clients/sample/native"
    $triple-g++ -std=c++17 -O2 -Wall -Wextra -shared -static -o "$out/client/sample-lib.dll" "$here/sample/lib.cpp" \
        -Wl,--out-implib,"$out/libsample.a"
    $triple-windres -o "$out/sample-res.o" "$here/sample/client.rc"
    $triple-g++ -std=c++17 -O2 -Wall -Wextra -static -mwindows -Wl,--export-all-symbols,--dynamicbase \
        -I"$root/src" -I"$nat/gen" -I"$root/adapters/native" \
        -o "$out/client/sample.exe" "$here/sample/client.cpp" "$here/sample/drive.cpp" "$out/sample-res.o" "$out/libsample.a" -lgdi32 -ldbghelp
    n=2
    for v in missing twice bytes; do # other builds: a byte more at the end
        mkdir "$out/client-$v"
        cp "$out/client/sample-lib.dll" "$out/client-$v/"
        { cat "$out/client/sample.exe"; printf %s $n; } > "$out/client-$v/sample.exe"
        n=$((n * 2))
    done
    mkdir "$out/client-other" "$out/client-otherlib"
    { cat "$out/client/sample.exe"; printf x; } > "$out/client-other/sample.exe"
    cp "$out/client/sample.exe" "$out/client-otherlib/"
    { cat "$out/client/sample-lib.dll"; printf x; } > "$out/client-otherlib/sample-lib.dll"

    p=$out/clients/sample/native
    cp "$here"/sample/native/*.c "$p/"
    python3 "$here/gen.py" $triple-nm "$out/client" > "$p/sample_gen.h"
    echo "ARCH=$arch" > "$p/adapter.conf"
    echo "CFLAGS=-Werror" >> "$p/adapter.conf"
    OPENFSD_ADAPTERS_DIR=$out/clients "$root/adapters/native/build.sh" --stub --test-faults sample "$out/adapter" test
    lib=$root/build/adapter-win32
    [ "$arch" = x86 ] || lib=$root/build/adapter-win64
    if [ -f "$lib/openfsd_adapter.dll" ]; then
        OPENFSD_ADAPTERS_DIR=$out/clients "$root/adapters/native/build.sh" --test-faults sample "$out/adapter-real" test
    fi
    $triple-gcc -std=c99 -O2 -Wall -Wextra -Werror -static -I"$root/src" -I"$nat/gen" -I"$root/adapters/native" -o "$out/run.exe" \
        "$here/run.c" "$nat/liblaunch.a" -ladvapi32 -lshell32 -lole32 -luuid -lbcrypt
    words="$nat/src/core/text.o $nat/gen/text/langs.o $nat/gen/text/adapters.o"
    # the fault guard by itself, with a library that faults
    [ "$arch" = x64 ] || flags='-msse2 -mfpmath=sse -mstackrealign'
    # shellcheck disable=SC2086 # flags are words
    $triple-gcc -std=c99 -O2 -Wall -Wextra -Werror ${flags:-} -shared -static -o "$out/guard-lib.dll" "$here/guard_lib.c" \
        -Wl,--out-implib,"$out/libguard.a"
    # shellcheck disable=SC2086
    $triple-gcc -std=c99 -O2 -Wall -Wextra -Werror ${flags:-} -static -I"$root/src" -I"$nat/gen" -I"$root/adapters/native" -o "$out/guard-test.exe" \
        "$here/guard_test.c" "$root/adapters/native/guard.c" "$root/adapters/native/winutil.c" $words "$out/libguard.a"
    # the log's own thread by itself
    # shellcheck disable=SC2086
    $triple-gcc -std=c99 -O2 -Wall -Wextra -Werror ${flags:-} -static -I"$root/src" -I"$nat/gen" -I"$root/adapters/native" -o "$out/log-test.exe" \
        "$here/log_test.c" "$root/adapters/native/winutil.c"
    flags=''
done
