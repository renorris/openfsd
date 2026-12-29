#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Builds one adapter for a .NET client on macOS, for Apple silicon and Intel in the same files:
#
#   adapters/coreclr/build.sh --id ID --native DIR --glue PROJECT.csproj --out OUTDIR
#       [--version V] [--also FILE.c]... [--assemblies DIR] [--lib libopenfsd_adapter.dylib]
#
# puts exactly the files to ship into OUTDIR:
#   openfsd-ID                  the launcher
#   libopenfsd_host.dylib       what the client's runtime loads (coreclr.h)
#   Openfsd.Adapter.ID.dll      the glue
#   libopenfsd_adapter.dylib    the adapter library (src/adapter/)
#   licenses/                   openfsd's licence and those of the third-party code in them
#
#   --native   the client's own C files: product.c (oan_product_info: in the launcher) and the others, which define
#              ocr_client_patches and what else the glue calls: in the library
#   --glue     its C# project, which imports $(OpenfsdCoreclr)/Glue.props
#   --also     another C file for the library, with headers beside it: what the client's adapter for Windows has too
#   --assemblies  where the glue finds the client's assemblies, or declarations of them: $(ClientAssemblies)
#   --lib      another adapter library, for tests
#
# On a Mac the system's compiler does it, elsewhere zig and apple-codesign: ZIG and RCODESIGN say how to call them, as for
# tools/macos/build.sh, and tools/macos/tools.sh gets them. Needs make, python3 and the .NET SDK 10.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
id= native= glue= out= version= lib= cflags= work= assemblies= driver=
also=()
while [ $# -gt 0 ]; do
    case $1 in
    --id) id=$2 ;;
    --native) native=$2 ;;
    --glue) glue=$2 ;;
    --out) out=$2 ;;
    --version) version=$2 ;;
    --lib) lib=$2 ;;
    --also) also+=("$(cd "$(dirname "$2")" && pwd)/$(basename "$2")") ;;
    --assemblies) assemblies=$(cd "$2" && pwd) ;;
    --work) work=$2 ;;     # tests: where it builds, so that several can at once
    --cflags) cflags=$2 ;; # tests: for the client's own C files
    --driver) driver=$(cd "$(dirname "$2")" && pwd)/$(basename "$2") ;; # tests: one more C# file, and OPENFSD_DRIVER
    *) echo "build.sh: unknown option $1" >&2; exit 2 ;;
    esac
    shift 2
done
[ -n "$id" ] && [ -f "$native/product.c" ] && [ -f "$glue" ] && [ -n "$out" ] || {
    echo "usage: build.sh --id ID --native DIR --glue PROJECT --out OUTDIR (see the header)" >&2
    exit 2
}
. "$root/adapters/managed/dotnet.sh"
"$DOTNET" --list-sdks | grep -qE '^[1-9][0-9]+\.' || { echo "build.sh: needs the .NET SDK 10 or later: https://dot.net" >&2; exit 2; }
version=${version#v}
version=${version:-0.0.0-dev}
native=$(cd "$native" && pwd)
glue=$(cd "$(dirname "$glue")" && pwd)/$(basename "$glue")
mkdir -p "$out"
out=$(cd "$out" && pwd)
work=${work:-$root/build/coreclr/$id}
rm -rf "$work"
mkdir -p "$work"
cd "$root"

mac=0
[ "$(uname -s)" != Darwin ] || mac=1
min=-mmacosx-version-min=11.0
rcodesign=${RCODESIGN:-rcodesign}
sdk=15.5 # as tools/macos/build.sh has it
ld=() ar=ar
if [ $mac = 0 ]; then
    tools/macos/cc.sh "$work/cc"
    ar=$work/cc/ar
    ld=("-F$work/cc/sdk/Frameworks" "-L$work/cc/sdk/usr/lib" -s)
fi
jobs=${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 3)}

for arch in arm64 x86_64; do
    cc="cc -arch $arch $min"
    [ $mac = 1 ] || cc=$work/cc/cc-${arch/arm64/aarch64}
    b=build/adapter-macos/$arch
    parts=(coreclr-parts "$b/gen/text/stamp")
    text=() # the client's own texts; the tests' client has none
    [ "$id" = sample ] || text=("$b/gen/text/$id.o")
    [ -n "$lib" ] || parts+=("$b/libopenfsd_adapter.dylib")
    parts+=(${text[@]+"${text[@]}"})
    make -s -j"$jobs" BUILD="$b" CC="$cc" AR="$ar" UNAME_S=Darwin VERSION="v$version" CFLAGS="-fPIC -fvisibility=hidden -DOA_BUILD_DLL" \
        LDFLAGS="${ld[*]-}" "${parts[@]}"
    flags=(-std=c99 -O2 -Wall -Wextra -Wpedantic -Werror -fPIC -fvisibility=hidden -fstack-protector-strong
        "-ffile-prefix-map=$root=." -I. -Isrc "-I$b/gen" -Iadapters/coreclr "-I$native")
    mkdir -p "$work/$arch"
    mine=()
    for f in ${also[@]+"${also[@]}"}; do flags+=("-I$(dirname "$f")"); done
    for f in "$native"/*.c ${also[@]+"${also[@]}"}; do
        o=$work/$arch/$(basename "$f" .c).o
        $cc "${flags[@]}" $cflags -c -o "$o" "$f"
        [ "$(basename "$f")" = product.c ] || mine+=("$o")
    done
    strip=(-Wl,-dead_strip -Wl,-x ${ld[@]+"${ld[@]}"})
    $cc "${strip[@]}" -o "$work/$arch/openfsd-$id" "$b/adapters/coreclr/launch.o" "$work/$arch/product.o" "$b/libcoreclr.a" \
        -framework CoreFoundation
    # The client's part may call the adapter library, which is beside this one.
    with=()
    [ -n "$lib" ] || with=("$b/libopenfsd_adapter.dylib" -Wl,-rpath,@loader_path)
    $cc "${strip[@]}" -dynamiclib -install_name "@rpath/libopenfsd_host.dylib" -o "$work/$arch/libopenfsd_host.dylib" \
        "$b/adapters/coreclr/prof.o" "${mine[@]}" ${text[@]+"${text[@]}"} "$b/libcoreclr.a" ${with[@]+"${with[@]}"}
    [ -n "$lib" ] || cp "$b/libopenfsd_adapter.dylib" "$work/$arch/"
done

# FILE: one of both, signed ad hoc: Apple silicon runs and loads only signed code
merge() {
    local f=$1
    if [ $mac = 1 ]; then
        lipo -create -output "$out/$f" "$work/arm64/$f" "$work/x86_64/$f"
        strip -x "$out/$f" 2>/dev/null
        codesign -f -s - --identifier "org.openfsd.adapter.${f%.dylib}" "$out/$f" 2>/dev/null
    else
        python3 -I tools/macos/macho.py sdk "$work/arm64/$f" "$sdk"
        python3 -I tools/macos/macho.py sdk "$work/x86_64/$f" "$sdk"
        "$rcodesign" macho-universal-create -o "$out/$f" "$work/arm64/$f" "$work/x86_64/$f"
        "$rcodesign" sign --binary-identifier "org.openfsd.adapter.${f%.dylib}" "$out/$f"
    fi
}
merge "openfsd-$id"
merge libopenfsd_host.dylib
if [ -n "$lib" ]; then cp "$lib" "$out/libopenfsd_adapter.dylib"; else merge libopenfsd_adapter.dylib; fi
chmod 0755 "$out/openfsd-$id"

texts=(build/gen/text/cs/adapters.cs)
[ "$id" = sample ] || texts+=("build/gen/text/cs/$id.cs") # the tests' client has none
make -s "${texts[@]}"
glue_dir=$(dirname "$glue")
"$DOTNET" build "$glue" -c Release -nologo -v:quiet -p:AdapterId="$id" -p:OpenfsdCoreclr="$here" -p:Version="$version" -p:ClientAssemblies="$assemblies" -p:TestDriver="$driver" \
    -p:BaseIntermediateOutputPath="$work/obj/" -p:MSBuildProjectExtensionsPath="$work/obj/" -p:OutputPath="$work/glue/" \
    -p:DebugType=none -p:DebugSymbols=false "-p:PathMap=$glue_dir=/glue%2C$root=/openfsd"
cp "$work/glue/Openfsd.Adapter.$id.dll" "$out/"

mkdir -p "$out/licenses"
cp LICENSE "$out/licenses/openfsd.txt"
cp third_party/monocypher/LICENCE.md "$out/licenses/monocypher.txt"
cp third_party/opus/COPYING "$out/licenses/opus.txt"
cp third_party/miniaudio/LICENSE "$out/licenses/miniaudio.txt"
