#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Build one .NET client's adapter: the shared launcher under the client's name, the glue, Harmony and
# the network library, side by side in OUTDIR (exactly the files to ship).
#
#   adapters/managed/build.sh --id ID --glue PROJECT.csproj --arch x86|x64 --out OUTDIR
#       [--program NAME] [--version V] [--lib openfsd_adapter.dll] [--test-module PROJECT.csproj]... [--symbols]
#
#   --id        the adapter's id; the glue becomes Openfsd.Adapter.ID.dll
#   --program   the launcher's name without .exe (openfsd-ID)
#   --arch      the client's bitness: x86 or x64
#   --lib       the network library (built here with make when it is not given)
#   --test-module  also build this test module into OUTDIR/test; never for a package
#   --symbols   build and keep the .pdb files; never for a package
#
# The glue project (adapters/clients/ID/glue/) imports $(OpenfsdManaged)/Glue.props and nothing else of this
# directory. Everything built goes to build/managed/ID here. Needs the .NET SDK 8 or later,
# and mingw-w64 when it has to build the library.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
id= glue= arch= out= program= version= lib= symbols=0
tests=()
while [ $# -gt 0 ]; do
    case $1 in
    --id) id=$2; shift 2 ;;
    --glue) glue=$2; shift 2 ;;
    --arch) arch=$2; shift 2 ;;
    --out) out=$2; shift 2 ;;
    --program) program=$2; shift 2 ;;
    --version) version=$2; shift 2 ;;
    --lib) lib=$2; shift 2 ;;
    --test-module) tests+=("$2"); shift 2 ;;
    --symbols) symbols=1; shift ;;
    *) echo "build.sh: unknown option $1" >&2; exit 2 ;;
    esac
done
[ -n "$id" ] && [ -n "$glue" ] && [ -n "$out" ] || { echo "usage: build.sh --id ID --glue PROJECT --arch x86|x64 --out OUTDIR (see the header)" >&2; exit 2; }
[ -f "$glue" ] || { echo "build.sh: no $glue" >&2; exit 2; }
case $arch in
x86) bits=32 ;;
x64) bits=64 ;;
*) echo "build.sh: --arch x86 or x64" >&2; exit 2 ;;
esac
program=${program:-openfsd-$id}
version=${version#v}
version=${version:-0.0.0-dev}
. "$here/dotnet.sh"

if [ -z "$lib" ]; then
    lib=$root/build/adapter-win$bits/openfsd_adapter.dll
    make -C "$root" -j"${JOBS:-3}" VERSION="v$version" adapter-windows
fi
[ -f "$lib" ] || { echo "build.sh: no $lib" >&2; exit 1; }

# FILE: stop unless it is a Windows program or library of this bitness
check_bits() {
    local at machine want=014c
    [ "$arch" = x64 ] && want=8664
    at=$(od -An -tu4 -j60 -N4 "$1" | tr -d ' ')
    machine=$(od -An -tx1 -j$((at + 4)) -N2 "$1" | awk '{print $2 $1}')
    [ "$machine" = $want ] || { echo "build.sh: $1 is not for $arch (machine $machine)" >&2; exit 1; }
}
check_bits "$lib"

work=$root/build/managed/$id
rm -rf "$work"
mkdir -p "$work" "$out"
work=$(cd "$work" && pwd)
out=$(cd "$out" && pwd)

# No program names a directory of the computer it was built on, neither for its symbols nor otherwise.
glue_dir=$(cd "$(dirname "$glue")" && pwd)
debug=(-p:DebugType=none -p:DebugSymbols=false)
[ "$symbols" = 0 ] || debug=(-p:DebugType=portable -p:DebugSymbols=true)
debug+=("-p:PathMap=$glue_dir=/glue%2C$root=/openfsd")

make -s -C "$root" "build/gen/text/cs/adapters.cs" "build/gen/text/cs/$id.cs" # the words of locale/; PSEUDO=1: also in the made-up language
bash "$here/harmony/build.sh"
"$DOTNET" restore "$here/src/Openfsd.Adapters.Launcher/Openfsd.Adapters.Launcher.csproj" --locked-mode -v:quiet
"$DOTNET" build "$here/src/Openfsd.Adapters.Launcher/Openfsd.Adapters.Launcher.csproj" -c Release --no-restore --no-incremental -nologo -v:quiet \
    "${debug[@]}" -p:AdapterId="$id" -p:AdapterProgram="$program" -p:AdapterRid="win7-$arch" -p:Version="$version"
launcher=$here/src/Openfsd.Adapters.Launcher/bin/Release/$program-win7-$arch

# PROJECT DIR: build a project that imports Glue.props, wherever it lies
glue_build() {
    "$DOTNET" build "$1" -c Release -nologo -v:quiet \
        "${debug[@]}" -p:AdapterId="$id" -p:OpenfsdManaged="$here" -p:OpenfsdLib="$launcher" -p:Version="$version" \
        -p:ImportDirectoryBuildProps=false \
        -p:BaseIntermediateOutputPath="$2/obj/" -p:MSBuildProjectExtensionsPath="$2/obj/" -p:OutputPath="$2/bin/"
}
glue_build "$glue" "$work/glue"
[ -f "$work/glue/bin/Openfsd.Adapter.$id.dll" ] || { echo "build.sh: $glue did not build Openfsd.Adapter.$id.dll" >&2; exit 1; }

check_bits "$launcher/$program.exe"
cp "$launcher/$program.exe" "$launcher/$program.exe.config" "$launcher/Openfsd.Adapters.dll" "$launcher/Openfsd.Harmony.dll" "$out/"
cp "$work"/glue/bin/*.dll "$out/"
cp "$lib" "$out/openfsd_adapter.dll"
if [ "$symbols" = 1 ]; then
    cp "$launcher"/*.pdb "$work"/glue/bin/*.pdb "$out/"
fi
mkdir -p "$out/licenses"
cp "$root/LICENSE" "$out/licenses/openfsd.txt"
cp "$here/licenses/"*.txt "$out/licenses/"
cp "$root/third_party/monocypher/LICENCE.md" "$out/licenses/monocypher.txt"
cp "$root/third_party/opus/COPYING" "$out/licenses/opus.txt"
cp "$root/third_party/miniaudio/LICENSE" "$out/licenses/miniaudio.txt"
n=0
for t in ${tests[@]+"${tests[@]}"}; do
    n=$((n + 1))
    glue_build "$t" "$work/test$n"
    mkdir -p "$out/test"
    cp "$work/test$n"/bin/*.dll "$out/test/"
done

# DIR: stop if a .NET file built here names the home directory, as text of one or two bytes per character.
# The network library is made elsewhere and is not this script's to check.
no_home() {
    python3 - "$1" "$HOME" <<'PY'
import os, sys
top, home = sys.argv[1:]
bad = []
for d, _, files in os.walk(top):
    for f in files:
        if f.endswith((".exe", ".dll")) and f != "openfsd_adapter.dll":
            with open(os.path.join(d, f), "rb") as o:
                b = o.read()
            if home.encode() in b or home.encode("utf-16-le") in b:
                bad.append(os.path.join(d, f))
for f in bad:
    print("build.sh: a path of this computer is in " + f, file=sys.stderr)
sys.exit(bool(bad))
PY
}
no_home "$out"
echo "$program.exe ($arch, $version) in $out"
