#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Build and test the shared part of the .NET client adapters, without any client.
# Needs a C compiler, mingw-w64 and the .NET SDK 8 or later. What needs
# Windows (the launcher, the windows' helpers) is built here and run by tests/run-windows.ps1.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
. "$here/dotnet.sh"
out=$root/build/managed
mkdir -p "$out/ci"

echo "== struct layouts against adapter.h"
python3 "$here/abi/layout.py" --check

echo "== gates"
python3 "$here/tests/gates.py" "$here/voice" "$here/tests/SampleGlue"

echo "== our own copy of Harmony"
bash "$here/harmony/build.sh"

echo "== tests on this system"
proj=$here/tests/Openfsd.Adapters.Tests
"$DOTNET" build "$proj/Openfsd.Adapters.Tests.csproj" -c Release -nologo -v:quiet
# The runtime looks for the library by its Windows name, in the program's directory.
${CC:-cc} -std=c99 -Wall -Wextra -Werror -fPIC -shared -o "$proj/bin/net8.0/openfsd_adapter.dll" "$here/tests/fake/fake_oa.c"
"$DOTNET" "$proj/bin/net8.0/Openfsd.Adapters.Tests.dll" "$here/abi/layout.tsv"

echo "== the launcher, a glue and the Windows tests, x86 and x64"
"$DOTNET" build "$here/tests/SampleClient/SampleClient.csproj" -c Release -nologo -v:quiet
rm -rf "$out/ci/plugins"
for v in 2.0.4 2.2.2 2.3.6 2.4.3; do # a plug-in's own Harmony: older and newer than ours
    "$DOTNET" build "$here/tests/SamplePlugin/SamplePlugin.csproj" -c Release -nologo -v:quiet -p:PluginHarmony=$v \
        -p:BaseIntermediateOutputPath="$out/ci/obj-plugin-$v/" -p:MSBuildProjectExtensionsPath="$out/ci/obj-plugin-$v/" -p:OutputPath="$out/ci/plugins/$v/"
done
for arch in x86 x64; do
    cc=i686-w64-mingw32-gcc
    [ $arch = x64 ] && cc=x86_64-w64-mingw32-gcc
    $cc -std=c99 -Wall -Wextra -Werror -shared -static-libgcc -o "$out/ci/fake-$arch.dll" "$here/tests/fake/fake_oa.c"
    rm -rf "$out/ci/$arch"
    bash "$here/build.sh" --id sample --glue "$here/tests/SampleGlue/SampleGlue.csproj" --arch $arch --lib "$out/ci/fake-$arch.dll" --out "$out/ci/$arch"
    for f in openfsd-sample.exe openfsd-sample.exe.config Openfsd.Adapter.sample.dll Openfsd.Adapters.dll Openfsd.Harmony.dll openfsd_adapter.dll \
        licenses/openfsd.txt licenses/Harmony.txt licenses/monocypher.txt licenses/opus.txt licenses/miniaudio.txt; do
        [ -s "$out/ci/$arch/$f" ] || { echo "ci.sh: the $arch build has no $f" >&2; exit 1; }
    done
    # Who presses the buttons of the sweatbox's window; tests/adapter/sweatbox-pack.sh says how to run it.
    cxx=${cc%gcc}g++
    $cxx -std=c++17 -O2 -Wall -Wextra -shared -static -I"$root/src" -I"$root/adapters/native" -o "$out/ci/sweatbox-drive-$arch.dll" \
        "$root/adapters/native/tests/sample/drive.cpp" "$root/adapters/native/tests/sample/drive_lib.cpp" -lgdi32 -ldbghelp
    if find "$out/ci/$arch" -name '*.pdb' | grep .; then
        echo "ci.sh: symbols in the $arch build" >&2
        exit 1
    fi
    rm -rf "$out/ci/tests-$arch"
    "$DOTNET" build "$proj/Openfsd.Adapters.Tests.csproj" -c Release -nologo -v:quiet -p:AdapterTests=net472 -p:PlatformTarget=$arch \
        -p:BaseIntermediateOutputPath="$out/ci/obj-$arch/" -p:MSBuildProjectExtensionsPath="$out/ci/obj-$arch/" -p:OutputPath="$out/ci/tests-$arch/"
    cp "$out/ci/fake-$arch.dll" "$out/ci/tests-$arch/openfsd_adapter.dll"
done
cp "$here/abi/layout.tsv" "$here/tests/run-windows.ps1" "$out/ci/"
rm -rf "$out/ci/client"
cp -R "$here/tests/SampleClient/bin/Release" "$out/ci/client"
echo "adapters/managed: ok"
