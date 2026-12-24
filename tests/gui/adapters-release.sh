#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The adapter channel's publishing scripts (tools/adapters-release.sh,
# adapters-publish.sh, adapter-check.py) with made-up packages, a key of its
# own and a directory in place of the release. No network, nothing published.
#   make build/release-sign && tests/gui/adapters-release.sh
set -euo pipefail
here=$(cd "$(dirname "$0")/../.." && pwd)
cd "$here"
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
# the real Harmony, where NuGet keeps it once adapters/managed was built
harmony=${NUGET_PACKAGES:-$HOME/.nuget/packages}/lib.harmony/2.3.3/lib/net472/0Harmony.dll
export HOME=$t/home/someone OPENFSD_ADAPTERS_PRIVATE=$t/made-up-private-parts ADAPTERS_RELEASE_DIRTY=1
mkdir -p "$HOME" "$t/release" "$t/clients"
fails=0 checks=0
ok() { checks=$((checks + 1)); if "${@:2}" >"$t/log" 2>&1; then :; else echo "FAIL $1"; sed 's/^/    /' "$t/log"; fails=$((fails + 1)); fi; }
# refused NAME WORDS COMMAND...: fails, and says WORDS
refused() {
    checks=$((checks + 1))
    if "${@:3}" >"$t/log" 2>&1; then echo "FAIL $1: accepted"; fails=$((fails + 1))
    elif ! grep -qF -- "$2" "$t/log"; then echo "FAIL $1: does not say \"$2\""; sed 's/^/    /' "$t/log"; fails=$((fails + 1)); fi
}

# a program with nothing in it but its headers: pe FILE [symbols|section|pdb]
cat >"$t/pe.py" <<'PY'
import struct, sys
kind = sys.argv[2] if len(sys.argv) > 2 else ""
b = bytearray(1024)
b[0:2] = b"MZ"
struct.pack_into("<I", b, 0x3C, 0x80)
b[0x80:0x84] = b"PE\0\0"
struct.pack_into("<HHIIIHH", b, 0x84, 0x14C, 1, 0, 512 if kind == "symbols" else 0, 3 if kind == "symbols" else 0, 224, 0x102)
struct.pack_into("<H", b, 0x98, 0x10B)
if kind == "pdb":
    struct.pack_into("<II", b, 0x98 + 96 + 48, 0x1000, 28)
    struct.pack_into("<I", b, 512 + 12, 2)
b[0x178:0x180] = b".debug_i" if kind == "section" else b".text\0\0\0"
struct.pack_into("<IIII", b, 0x180, 512, 0x1000, 512, 512)
b[600:600 + len(sys.argv[1].encode())] = b"\0" * len(sys.argv[1].encode())
open(sys.argv[1], "wb").write(b)
PY

# package ID: a package.sh that ships what $t/ship.ID says, one "NAME KIND" a line
package() {
    mkdir -p "$OPENFSD_ADAPTERS_PRIVATE/$1"
    echo "1.0  1.1" >"$OPENFSD_ADAPTERS_PRIVATE/$1/supports"
    cat >"$OPENFSD_ADAPTERS_PRIVATE/$1/package.sh" <<SH
#!/bin/bash
set -e
while read -r name kind; do
    mkdir -p "\$1/\$(dirname "\$name")"
    case \$kind in
    text) echo "text \$2" >"\$1/\$name" ;;
    harmony) cp "$harmony" "\$1/\$name" ;;
    harmony+) cp "$harmony" "\$1/\$name"; printf '\1' | dd of="\$1/\$name" bs=1 seek=4096 conv=notrunc 2>/dev/null ;;
    home) python3 "$t/pe.py" "\$1/\$name"; printf %s "$HOME/src" >>"\$1/\$name" ;;
    has:*) python3 "$t/pe.py" "\$1/\$name"; printf %s "\${kind#has:}" >>"\$1/\$name" ;;
    wide:*) python3 "$t/pe.py" "\$1/\$name"; printf %s "\${kind#wide:}" | iconv -f UTF-8 -t UTF-16LE >>"\$1/\$name" ;;
    *) python3 "$t/pe.py" "\$1/\$name" \$kind; printf %s "\$2" >>"\$1/\$name" ;;
    esac
done <"$t/ship.$1"
SH
    chmod +x "$OPENFSD_ADAPTERS_PRIVATE/$1/package.sh"
}
ship() { printf '%s\n' "${@:2}" >"$t/ship.$1"; }
build() { tools/adapters-release.sh --out "$t/out" "$@"; }

echo "adapters-release: what a package may hold"
package vrc
package vpilot
ship vrc "openfsd-vrc.exe" "openfsd-vrc.dll" "openfsd_adapter.dll" "LICENSE.txt text"
ok "a good package" build vrc=1.0.0
ok "its zip" test -s "$t/out/openfsd-adapter-vrc-1.0.0-windows-x86_64.zip"
cp "$t/out/openfsd-adapter-vrc-1.0.0-windows-x86_64.zip" "$t/first.zip"
ok "again" build vrc=1.0.0
ok "the same files make the same zip" cmp "$t/first.zip" "$t/out/openfsd-adapter-vrc-1.0.0-windows-x86_64.zip"
ok "what it works with" grep -qx "supports vrc windows-x86_64 1.0 1.1" "$t/out/adapters.lines"
ok "and nothing about how to tell them" bash -c "! grep -q '^builds ' '$t/out/adapters.lines'"
echo "1.0=#4096  1.1=0.7.2" >"$OPENFSD_ADAPTERS_PRIVATE/vrc/builds"
ok "a client whose file has another version, or none" build vrc=1.0.0
ok "how each is told" grep -qx "builds vrc windows-x86_64 1.0=#4096 1.1=0.7.2" "$t/out/adapters.lines"
for b in "1.0" "1.0=" "=1" "1.0=a/b" "1.0=1=2"; do
    echo "$b" >"$OPENFSD_ADAPTERS_PRIVATE/vrc/builds"
    refused "builds that say '$b'" "not VERSION=WHAT" build vrc=1.0.0
done
echo "1.2=#1" >"$OPENFSD_ADAPTERS_PRIVATE/vrc/builds"
refused "one it does not work with" "is not in" build vrc=1.0.0
rm "$OPENFSD_ADAPTERS_PRIVATE/vrc/builds"
bad() { ship vrc "openfsd-vrc.exe" "$2"; refused "$1" "$3" build vrc=1.0.1; }
bad "a symbol file" "openfsd-vrc.pdb text" "debug symbols"
bad "a program with its symbol table" "openfsd-vrc.dll symbols" "symbol table"
bad "a program with debug sections" "openfsd-vrc.dll section" "debug sections"
bad "a program that names its symbol file" "openfsd-vrc.dll pdb" "symbol file"
bad "a client's own program" "VRC.exe" "client's own"
bad "another client's library" "lib/vPilot.Core.dll" "client's own"
bad "notes" "NOTES.md text" "not a file an adapter ships"
bad "a test program" "TestSim.exe" "not a file an adapter ships"
bad "the build computer's directories" "openfsd-vrc.dll home" "home directory"
for form in has wide; do # as ASCII and as UTF-16
    bad "another computer's directories ($form)" "openfsd-vrc.dll $form:/home/runner/work/x.c" "home directory"
    bad "a Windows computer's directories ($form)" "openfsd-vrc.dll $form:C:\\\\Users\\\\someone\\\\x.cs" "home directory"
    bad "the private directory's name ($form)" "openfsd-vrc.dll $form:/src/made-up-private-parts/vrc/x.c" "private directory"
    bad "a test build ($form)" "openfsd-vrc.dll $form:never publish this file" "a test build"
done
ship vrc "openfsd-vrc.exe" "licenses/openfsd.txt text" "licenses/Harmony.txt text" "licenses/monocypher.txt text" \
    "LICENSE-MinHook.txt text" "LICENSE-Monocypher.txt text"
ok "every licence text the builds add" build vrc=1.0.1
bad "a made-up Harmony" "0Harmony.dll" "not the Harmony that adapters/managed pins"
if [ -f "$harmony" ]; then
    ship vrc "openfsd-vrc.exe" "0Harmony.dll harmony"
    ok "the real Harmony" build vrc=1.0.1
    bad "the real Harmony with one byte changed" "0Harmony.dll harmony+" "put its SHA-256 into HARMONY"
    bad "Harmony under another name" "openfsd-vrc.dll harmony" "symbol file"
elif [ -n "${NEED_HARMONY:-}" ]; then
    echo "FAIL no $harmony: build adapters/managed first"; fails=$((fails + 1))
else
    echo "adapters-release: SKIPPED the real Harmony, not on this computer (adapters/managed/build.sh gets it)"
fi
bad "text in a program's clothes" "openfsd-vrc.dll text" "not a Windows program"
ship vrc "openfsd-vrc.dll"
refused "no program to start" "openfsd-vrc.exe: missing" build vrc=1.0.1
ship vrc "openfsd-vrc.exe" "helper.dll"
echo helper.dll >"$OPENFSD_ADAPTERS_PRIVATE/vrc/ships"
ok "a file that ID/ships names" build vrc=1.0.1
rm "$OPENFSD_ADAPTERS_PRIVATE/vrc/ships"
ship vrc "openfsd-vrc.exe" "openfsd-extra.dll"
"$OPENFSD_ADAPTERS_PRIVATE/vrc/package.sh" "$t/same" 9.0
cp "$t/same/openfsd-extra.dll" "$t/clients/something.bin"
export OPENFSD_CLIENT_FILES=$t/clients
refused "a client's file under another name" "the same file as one of a client's own" build vrc=9.0
unset OPENFSD_CLIENT_FILES
refused "a client nobody knows" "not a client" build other=1.0.0
refused "no version" "give ID=VERSION" build vrc
refused "a version that is a path" "give ID=VERSION" build vrc=../1
refused "a checkout with changes" "has changes" env ADAPTERS_RELEASE_DIRTY= bash -c \
    'touch tests/gui/.adapters-release-test; trap "rm -f tests/gui/.adapters-release-test" EXIT; tools/adapters-release.sh vrc=1.0.0'

echo "adapters-publish: the list"
eval "$(build/release-sign keygen | awk '$1 == "secret" { print "sec=" $2 } $1 == "public" { print "pub=" $2 }')"
export OPENFSD_RELEASE_SIGNING_KEY=$sec CLIENT_VERIFY_KEY=$pub ADAPTERS_FROM=$t/release
list=openfsd-adapters.manifest
ship vrc "openfsd-vrc.exe" "LICENSE.txt text"
ship vpilot "OpenfsdVpilot.exe" "openfsd_adapter.dll" "licenses/Harmony.txt text"
# message FILE: the lines as the tag's message has them
message() { { echo "openfsd client adapters, list N"; echo; cat "$t/out/adapters.lines"; echo "-----BEGIN SSH SIGNATURE-----"; } >"$1"; }
publish() { rm -rf "$t/new"; tools/adapters-publish.sh "$1" "$2" "$t/new"; }
goes_out() { cp "$t/new/$list" "$t/new/$list.sig" "$t/release/"; }
echo "1.1=0.7.2" >"$OPENFSD_ADAPTERS_PRIVATE/vpilot/builds"
ok "two adapters" build vrc=1.0.0 vpilot=1.0.0
message "$t/m1"
refused "zips that are not uploaded" "upload it first" publish 1 "$t/m1"
cp "$t"/out/*-1.0.0-*.zip "$t/release/"
refused "a second list without a first" "cannot download" publish 2 "$t/m1"
ok "the first list" publish 1 "$t/m1"
goes_out
ok "it has a serial" grep -qx "serial 1" "$t/release/$list"
ok "and two adapters" test "$(grep -c '^adapter ' "$t/release/$list")" = 2
refused "the first list again" "there is a list already" publish 1 "$t/m1"

ok "a fix of one" build --needs v2.1.0 vrc=1.0.1
message "$t/m2"
cp "$t"/out/*-vrc-1.0.1-*.zip "$t/release/"
refused "a serial that skips" "the next is 2" publish 3 "$t/m2"
ok "the next list" publish 2 "$t/m2"
goes_out
ok "has the fix" grep -q "^adapter vrc windows-x86_64 1.0.1 " "$t/release/$list"
ok "only once" test "$(grep -c '^adapter vrc ' "$t/release/$list")" = 1
ok "with what it needs" grep -qx "needs vrc windows-x86_64 v2.1.0" "$t/release/$list"
ok "and still the other" grep -q "^adapter vpilot windows-x86_64 1.0.0 " "$t/release/$list"
ok "with how its client's version is told" grep -qx "builds vpilot windows-x86_64 1.1=0.7.2" "$t/release/$list"

ship vrc "openfsd-vrc.exe" "LICENSE.txt text" "NOTICE.txt text"
ok "the same version built from something else" build vrc=1.0.1
message "$t/m3"
refused "other bytes under a published version" "give it a new version" publish 3 "$t/m3"
ok "one more" build vrc=1.0.2
message "$t/m3"
cp "$t/first.zip" "$t/release/openfsd-adapter-vrc-1.0.2-windows-x86_64.zip"
refused "a zip that is not the one the lines name" "is not the file the lines name" publish 3 "$t/m3"
sed 's/openfsd-adapter-vrc-1.0.2/openfsd-adapter-vrc-1.0.1/' "$t/m3" >"$t/m3b"
refused "a file name of another version" "should be" publish 3 "$t/m3b"
sed 's/^adapter vrc windows-x86_64 1.0.2 /&..\//' "$t/m3" >"$t/m3c"
refused "a path as a file name" "do not make a list" publish 3 "$t/m3c"
echo "no lines" >"$t/m4"
refused "a message without lines" "no adapter lines" publish 3 "$t/m4"
cp "$t/release/$list" "$t/kept"
sed -i.bak 's/^serial 2/serial 8/' "$t/release/$list"
refused "a published list somebody changed" "signature does not hold" publish 9 "$t/m2"
cp "$t/kept" "$t/release/$list"
ok "take one off" build --remove vpilot
message "$t/m5"
ok "a list without it" publish 3 "$t/m5"
ok "is gone" bash -c "! grep -q vpilot '$t/new/$list'"
other=$(build/release-sign keygen | awk '$1 == "secret" { print $2 }')
refused "another key" "another key" env OPENFSD_RELEASE_SIGNING_KEY="$other" tools/adapters-publish.sh 3 "$t/m5" "$t/new2"

echo "adapters-release: $checks checks, $fails failures"
[ "$fails" = 0 ]
