#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The sweatbox's windows of the client adapters (docs/adapters.md), the native one and the one for .NET
# clients, can only be tried on Windows. This builds everything for that and puts it in DIR:
#
#   tests/adapter/sweatbox-pack.sh DIR [--no-server]
#
# Copy DIR to a Windows computer, and run there, on a desktop, as an ordinary user:
#
#   powershell -ExecutionPolicy Bypass -File DIR\sweatbox.ps1
#
# It runs no ATC client: sample programs of our own stand for them, once with a stand-in for the adapter
# library and once with the real one and a server on 127.0.0.1. With --no-server only the first is packed, which
# is much smaller. Needs mingw-w64 and the .NET SDK here.
set -euo pipefail
here=$(cd "$(dirname "$0")/../.." && pwd)
dir=${1:?usage: tests/adapter/sweatbox-pack.sh DIR [--no-server]}
server=1
[ "${2:-}" != --no-server ] || server=0
[ ! -e "$dir" ] || [ -e "$dir/sweatbox.ps1" ] || { echo "sweatbox-pack.sh: $dir is there and not from an earlier run" >&2; exit 1; }
rm -rf "$dir"
mkdir -p "$dir/files" "$dir/net"
dir=$(cd "$dir" && pwd)
cd "$here"
unset OPENFSD_ADAPTERS_DIR
[ $server = 0 ] || make -s -j3 windows adapter-windows
adapters/native/tests/build.sh
adapters/managed/ci.sh
for arch in x86 x64; do
    native=build/adapters-native/tests/$arch net=build/managed/ci lib=build/adapter-win64
    [ $arch = x64 ] || lib=build/adapter-win32
    mkdir -p "$dir/native/$arch" "$dir/managed/$arch"
    cp -R $native/adapter $native/client* $native/run.exe "$dir/native/$arch/"
    rm -rf "$dir/native/$arch/clients"
    cp -R $net/client $native/run.exe "$dir/managed/$arch/"
    cp -R $net/$arch "$dir/managed/$arch/adapter"
    cp $net/sweatbox-drive-$arch.dll "$dir/managed/$arch/adapter/sweatbox-drive.dll"
    cp $native/adapter/openfsd_adapter.dll "$dir/managed/$arch/adapter/"
    if [ $server = 1 ]; then
        cp -R $native/adapter-real "$dir/native/$arch/"
        cp -R "$dir/managed/$arch/adapter" "$dir/managed/$arch/adapter-real"
        cp $lib/openfsd_adapter.dll "$dir/managed/$arch/adapter-real/"
    fi
    cp -R $net/$arch $net/tests-$arch "$dir/net/" # the other tests of the .NET part, for -All
done
cp -R build/managed/ci/{client,plugins,layout.tsv,run-windows.ps1} "$dir/net/"
cp tests/adapter/sweatbox.ps1 "$dir/"
cp tests/fixtures/sweatbox/EIDW.a?? "$dir/files/"
[ $server = 0 ] || cp openfsd.exe "$dir/"
echo "$dir is ready: copy it to a Windows computer and run sweatbox.ps1 there"
