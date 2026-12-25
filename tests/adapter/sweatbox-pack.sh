#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The sweatbox's window of the client adapters (docs/adapters.md) can only be tried on Windows. This builds
# everything for that and puts it in DIR:
#
#   tests/adapter/sweatbox-pack.sh DIR
#
# Copy DIR to a Windows computer, and run there, on a desktop, as an ordinary user:
#
#   powershell -ExecutionPolicy Bypass -File DIR\sweatbox.ps1
#
# It runs no ATC client: sample programs of our own stand for them, once with a stand-in for the adapter
# library and once with the real one and a server on 127.0.0.1. Needs mingw-w64 here.
set -euo pipefail
here=$(cd "$(dirname "$0")/../.." && pwd)
dir=${1:?usage: tests/adapter/sweatbox-pack.sh DIR}
[ ! -e "$dir" ] || [ -e "$dir/sweatbox.ps1" ] || { echo "sweatbox-pack.sh: $dir is there and not from an earlier run" >&2; exit 1; }
rm -rf "$dir"
mkdir -p "$dir/files"
dir=$(cd "$dir" && pwd)
cd "$here"
unset OPENFSD_ADAPTERS_DIR
make -s -j3 windows adapter-windows
adapters/native/tests/build.sh
for arch in x86 x64; do
    mkdir -p "$dir/native/$arch"
    cp -R build/adapters-native/tests/$arch/{adapter,adapter-real,client,run.exe} "$dir/native/$arch/"
done
cp openfsd.exe tests/adapter/sweatbox.ps1 "$dir/"
cp tests/fixtures/sweatbox/EIDW.a?? "$dir/files/"
echo "$dir is ready: copy it to a Windows computer and run sweatbox.ps1 there"
