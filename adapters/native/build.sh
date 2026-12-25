#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Builds one native client adapter for Windows with mingw-w64:
#
#   adapters/native/build.sh [--stub] [--test-faults] ID [OUTDIR [VERSION]]
#
# puts exactly the files to ship into OUTDIR (dist/adapters/ID), without debug symbols:
#   openfsd-ID.exe        the launcher
#   openfsd-ID.dll        the adapter, loaded into the client
#   openfsd_adapter.dll   the adapter library (src/adapter/)
#   LICENSE*.txt          openfsd's licence and those of the third-party code in them
#
# The client's own part is adapters/clients/ID/native/ (OPENFSD_ADAPTERS_DIR: another directory than
# adapters/clients, for tests):
#   adapter.conf   ARCH=x86|x64, and optionally LIBS=... and CFLAGS=... (one KEY=VALUE per line)
#   product.c      defines oan_product_info: goes into the launcher and the DLL
#   *.c *.cpp      everything else, oan_client_glue among it: the DLL only
# See adapters/native/client.h. The DLL with its symbols stays in build/adapters-native/.
#
# The adapter library comes from build/adapter-win32/ (x86) or build/adapter-win64/ (x64), with its
# import library beside it. --stub takes the tests' stand-in (adapters/native/tests/stub.c), which
# joins no network. --test-faults adds adapters/native/tests/fault.c, which makes the adapter fail when
# OPENFSD_TEST_FAULT says so; without it, nothing of that is in the files. Neither is for a package
# anyone gets: both leave the words "never publish this file" in what they make.
set -eu

die() { echo "adapters/native/build.sh: $*" >&2; exit 1; }

root=$(cd "$(dirname "$0")/../.." && pwd)
stub=0 faults=0
while :; do
    case ${1:-} in
    --stub) stub=1 ;;
    --test-faults) faults=1 ;;
    *) break ;;
    esac
    shift
done
[ $# -ge 1 ] && [ $# -le 3 ] ||
    die "usage: adapters/native/build.sh [--stub] [--test-faults] ID [OUTDIR [VERSION]]"
id=$1 out=${2:-$root/dist/adapters/$1}
version=${3:-$(git -C "$root" describe --tags --always --dirty 2>/dev/null || echo dev)}
case $id in '' | *[!a-z0-9]*) die "a client id is a-z and 0-9" ;; esac
src=${OPENFSD_ADAPTERS_DIR:-$root/adapters/clients}/$id/native
[ -f "$src/product.c" ] || die "no $src/product.c"
[ -f "$src/adapter.conf" ] || die "no $src/adapter.conf"

conf() { sed -n "s/^$1=//p" "$src/adapter.conf" | tr -d '\r' | tail -n 1; }
arch=$(conf ARCH)
case $arch in
x86) triple=i686-w64-mingw32 lib=$root/build/adapter-win32 archflags='-msse2 -mfpmath=sse -mstackrealign' ;;
x64) triple=x86_64-w64-mingw32 lib=$root/build/adapter-win64 archflags='' ;;
*) die "$src/adapter.conf: ARCH=x86 or ARCH=x64" ;;
esac
[ $stub = 0 ] || lib=$root/build/adapters-native/$arch/stub
mkdir -p "$out"
out=$(cd "$out" && pwd)

make -C "$root" adapters-native-"$arch" VERSION="$version" >&2
[ $stub = 0 ] || make -C "$root" adapters-native-stub-"$arch" >&2
[ -f "$lib/openfsd_adapter.dll" ] || die "no $lib/openfsd_adapter.dll: build the adapter library first (or --stub for tests)"
implib=$lib/libopenfsd_adapter.dll.a
[ -f "$implib" ] || die "no import library $implib"

nat=$root/build/adapters-native/$arch
obj=$nat/client-$id
rm -rf "$obj"
mkdir -p "$obj"
# Neither where this checkout is nor where the client's part is shows in what is built; the last match
# wins, and the client's part is below the checkout.
maps="-ffile-prefix-map=$root=. -ffile-prefix-map=$src=$id"
cflags="-O2 -g $maps -Wall -Wextra $archflags -I$root/src -I$root/adapters/native -DOA_USE_DLL $(conf CFLAGS)"
objs=''
if [ $faults = 1 ]; then # it stands before the glue, which gets another name
    # shellcheck disable=SC2086
    $triple-gcc -std=c99 $cflags -c -o "$obj/test-fault.o" "$root/adapters/native/tests/fault.c"
    objs=$obj/test-fault.o
    cflags="$cflags -Doan_client_glue=oan_client_glue_tested"
fi
for f in "$src"/*.c "$src"/*.cpp; do
    [ -f "$f" ] || continue
    o=$obj/$(basename "$f").o
    case $f in
    *.cpp) cc="$triple-g++ -std=c++17" ;;
    *) cc="$triple-gcc -std=c99" ;;
    esac
    # shellcheck disable=SC2086 # flags are words
    $cc $cflags -c -o "$o" "$f"
    [ "$f" = "$src/product.c" ] || objs="$objs $o"
done
[ -n "${objs#"$obj/test-fault.o"}" ] || die "no glue in $src"

# Static runtimes: Windows has no libgcc, libstdc++ or winpthread DLLs.
# shellcheck disable=SC2086
$triple-g++ -shared -static -static-libgcc -static-libstdc++ -Wl,--kill-at -o "$obj/openfsd-$id.dll" \
    $objs "$obj/product.c.o" "$nat/sweatbox-res.o" "$nat/libhost.a" "$implib" $(conf LIBS) -luser32 -lgdi32 -lcomctl32 -ladvapi32
$triple-gcc -static -static-libgcc -mwindows -municode -o "$obj/openfsd-$id.exe" \
    "$nat/adapters/native/launch.o" "$nat/launch-res.o" "$obj/product.c.o" "$nat/liblaunch.a" \
    -lshell32 -ladvapi32 -luser32 -lole32 -luuid -lbcrypt
# not strip: some versions leave a string table for the one long section name
strip() { $triple-objcopy --strip-all --long-section-names=disable "$1" "$2"; }
strip "$obj/openfsd-$id.dll" "$out/openfsd-$id.dll"
strip "$obj/openfsd-$id.exe" "$out/openfsd-$id.exe"
strip "$lib/openfsd_adapter.dll" "$out/openfsd_adapter.dll" # the stand-in has symbols
cp "$root/LICENSE" "$out/LICENSE.txt"
cp "$root/third_party/minhook/LICENSE.txt" "$out/LICENSE-MinHook.txt"
cp "$root/third_party/monocypher/LICENCE.md" "$out/LICENSE-Monocypher.txt"
echo "$out: openfsd-$id $version ($arch$([ $stub = 0 ] || echo ', STUB adapter library')$([ $faults = 0 ] || echo ', TEST BUILD with forced faults'))"
