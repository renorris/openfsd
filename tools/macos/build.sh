#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The macOS client, for Apple silicon and Intel in one program, built on Linux
# (or any system) without Apple's SDK:
#
#   tools/macos/build.sh VERSION BINARY      then tools/client-dist.sh macos VERSION BINARY OUTDIR
#   tools/macos/build.sh --compile           only: do the server, the tests and the client still build for macOS?
#
# The compiler is zig's clang, which brings macOS' C library headers from
# Apple's open source releases. The frameworks are our own declarations and
# stubs of what the client uses (include/, stubs.txt); tools/macos/check.sh
# compares them with Apple's, on a Mac.
#
# Needs python3, make, a C compiler for this computer, and
#   ZIG        how to call zig                      (default: python3 -m ziglang)
#   RCODESIGN  how to call apple-codesign's program (default: rcodesign)
# tools/macos/tools.sh gets both, in the versions this was tried with.
set -euo pipefail
usage="usage: tools/macos/build.sh VERSION BINARY | --compile"
version=${1:?$usage} out=${2-} also=
if [ "$version" = --compile ]; then version=v0.0.0 also="openfsd unit-tests"; else : "${out:?$usage}"; fi
cd "$(dirname "$0")/../.."
here=$PWD
zig=${ZIG:-python3 -m ziglang} rcodesign=${RCODESIGN:-rcodesign}
b=build/macos
sdk=15.5 # the SDK that include/ was compared with, and what the client was tried with
if [ "$(cat "$b/version" 2>/dev/null)" != "$version" ]; then rm -rf "$b"; fi # make does not see that the version changed
mkdir -p "$b"
echo "$version" >"$b/version"
python3 -I tools/macos/stubs.py "$b/sdk"
jobs=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)
bins=()
for arch in aarch64 x86_64; do
    cc=$here/$b/cc-$arch
    cat >"$cc" <<CC
#!/bin/sh
exec $zig cc -target $arch-macos.11.0 -UNDEBUG -fstack-protector-strong -isystem "$here/tools/macos/include" "\$@"
CC
    chmod +x "$cc"
    make -j"$jobs" BUILD="$b/$arch" CC="$cc" GUI_OS=macos VERSION="$version" CLIENT_BIN="$b/$arch/openfsd-client" \
        BIN="$b/$arch/openfsd" LDFLAGS="-F$here/$b/sdk/Frameworks -L$here/$b/sdk/usr/lib" \
        "$b/$arch/openfsd-client" ${also:+"$b/$arch/openfsd" "$b/$arch/unit-tests"}
    python3 -I tools/macos/macho.py sdk "$b/$arch/openfsd-client" "$sdk"
    bins+=("$b/$arch/openfsd-client")
done
if [ -n "$also" ]; then
    echo "macos: the server, the tests and the client build for arm64 and x86_64"
    exit 0
fi
$rcodesign macho-universal-create -o "$out" "${bins[@]}"
chmod 0755 "$out"
$rcodesign sign --binary-identifier org.openfsd.client "$out" # ad hoc: Apple silicon runs only signed code
python3 -I tools/macos/macho.py check "$out" "$version"
