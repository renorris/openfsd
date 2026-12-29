#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The generic part of the adapters for .NET clients on macOS, with a sample client, on a Mac: builds the client as the
# real ones are (one file, cut down, signed with the hardened runtime), its adapter, and starts one with the other.
# No line of the client's own code may run in a replaced method, and what does not fit must not start at all.
#
#   adapters/coreclr/tests/run.sh          this Mac's kind of processor
#   ARCHS="arm64 x64" .../run.sh           both, the Intel one through Rosetta
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
[ "$(uname -s)" = Darwin ] || { echo "run.sh: needs macOS" >&2; exit 2; }
. "$root/adapters/managed/dotnet.sh"
own=arm64
[ "$(uname -m)" = arm64 ] || own=x64
t=$root/build/coreclr/test
rm -rf "$t"
mkdir -p "$t"
failed=0
bad() { echo "FAILED: $*" >&2; failed=1; }

"$DOTNET" build "$here/../tools/members/members.csproj" -c Release -nologo -v:quiet -p:BaseIntermediateOutputPath="$t/members-obj/" \
    -p:MSBuildProjectExtensionsPath="$t/members-obj/" -p:OutputPath="$t/members/" | grep -E 'error|warning' && exit 1

one() { # ARCH
    local a=$1 app exe out st log hash code pid i missing
    app="$t/$a/Sample Client.app"
    exe=$app/Contents/MacOS/SampleClient
    mkdir -p "$(dirname "$exe")" "$t/$a/native"
    "$DOTNET" publish "$here/client/client.csproj" -c Release -r "osx-$a" -nologo -v:quiet -o "$t/$a/pub" \
        -p:BaseIntermediateOutputPath="$t/$a/obj/" -p:MSBuildProjectExtensionsPath="$t/$a/obj/" -p:BaseOutputPath="$t/$a/bin/"
    cp "$t/$a/pub/SampleClient" "$exe"
    codesign -f -s - --options runtime --entitlements "$here/entitlements.plist" "$exe" 2>/dev/null
    hash=$(shasum -a 256 "$exe" | cut -d' ' -f1)
    cp "$here/sample/"*.c "$t/$a/native/"
    echo "#define SAMPLE_SHA256 \"$hash\"" >"$t/$a/native/sample-hash.h"
    export SampleClientDll
    SampleClientDll=$(find "$t/$a/obj" -name SampleClient.dll -path '*Release*' ! -path '*linked*' ! -path '*/ref*' | head -1)
    out=$t/$a/adapter
    bash "$root/adapters/coreclr/build.sh" --id sample --native "$t/$a/native" --glue "$here/sample/sample.csproj" --out "$out" --work "$t/$a/work" \
        ${ADAPTER_LIB:+--lib "$ADAPTER_LIB"}
    # one with a method that is not there
    bash "$root/adapters/coreclr/build.sh" --id sample --native "$t/$a/native" --glue "$here/sample/sample.csproj" --out "$t/$a/missing" \
        --work "$t/$a/work-missing" --cflags -DSAMPLE_MISSING >"$t/$a/missing.log" 2>&1 &
    missing=$!
    "$DOTNET" "$t/members/members.dll" "$out/Openfsd.Adapter.sample.dll" "$(find "$t/$a/obj" -type d -name linked | head -1)" ||
        bad "$a: the glue uses what the client does not have"
    st=$t/$a/state
    log=$st/client.log
    start() { # OPTIONS: the launcher's result in $code
        code=0
        printf 'geheim\n' | "$out/openfsd-sample" --join openfsd://net.example:6810/key --cid 1000001 --name "Pilot One" --network "Test Network" \
            --password-stdin --headless --no-dialogs --state "$st" --client "$app" "$@" 2>"$t/$a/err" || code=$?
    }

    echo "== $a: every replaced method"
    start -- hello
    [ $code = 0 ] || bad "$a: ended with $code: $(cat "$t/$a/err")"
    diff "$here/expected.txt" "$log" || bad "$a: the client's output"
    ! grep -q 'OWN CODE' "$log" || bad "$a: code of the client's ran"
    grep -q '"stopped":true,"error":""' "$st/status.json" || bad "$a: status.json: $(cat "$st/status.json")"
    ! grep -rq geheim "$st" || bad "$a: the password is on disk"

    echo "== $a: while it runs, and a second start"
    printf 'geheim\n' | "$out/openfsd-sample" --join openfsd://net.example:6810/key --cid 1000001 --password-stdin --state "$st" --client "$app" -- wait &
    pid=$!
    for i in $(seq 50); do grep -q 'client: main' "$log" 2>/dev/null && break; sleep 0.1; done
    sleep 1.2
    grep -q '"stopped":false,"error":""' "$st/status.json" || bad "$a: status.json while it runs: $(cat "$st/status.json")"
    ! ps -axwwE -o command | grep -v grep | grep -q geheim || bad "$a: the password can be seen with ps"
    start
    [ $code = 2 ] || bad "$a: a second start ended with $code"
    wait $pid || bad "$a: the first one was disturbed"

    echo "== $a: what must not start"
    rm -f "$log"
    start -- crash
    [ $code = 5 ] || bad "$a: a crash ended with $code"
    rm -f "$log"
    mv "$out/libopenfsd_host.dylib" "$out/away"
    start
    [ $code = 4 ] && [ ! -e "$log" ] || bad "$a: without its library: $code"
    echo garbage >"$out/libopenfsd_host.dylib"
    start
    [ $code = 4 ] && [ ! -e "$log" ] || bad "$a: with a broken library: $code"
    mv -f "$out/away" "$out/libopenfsd_host.dylib"
    mv "$out/Openfsd.Adapter.sample.dll" "$out/away"
    start
    [ $code != 0 ] && ! grep -q 'client: main' "$log" || bad "$a: without its glue: $code"
    mv "$out/away" "$out/Openfsd.Adapter.sample.dll"
    cp -R "$app" "$t/$a/Other.app"
    printf x >>"$t/$a/Other.app/Contents/MacOS/SampleClient"
    rm -f "$log"
    start --client "$t/$a/Other.app"
    [ $code = 3 ] && [ ! -e "$log" ] || bad "$a: another build: $code"
    # a method that is not there: the process ends before the client's first line
    wait $missing || { cat "$t/$a/missing.log"; bad "$a: the second build"; }
    out=$t/$a/missing
    start
    [ $code = 4 ] && [ ! -s "$log" ] && grep -q 'not there' "$t/$a/err" || bad "$a: a missing method: $code, $(cat "$t/$a/err")"
}
# What both have in common first, then all at once.
for a in arm64 x86_64; do
    make -s -C "$root" -j4 BUILD="build/adapter-macos/$a" CC="cc -arch $a -mmacosx-version-min=11.0" UNAME_S=Darwin VERSION=v0.0.0-dev \
        CFLAGS="-fPIC -fvisibility=hidden -DOA_BUILD_DLL" coreclr-parts "build/adapter-macos/$a/libopenfsd_adapter.dylib" &
done
make -s -C "$root" build/gen/text/cs/adapters.cs
wait
runs=()
for a in ${ARCHS:-$own}; do
    (one "$a"; exit $failed) >"$t/$a.log" 2>&1 &
    runs+=("$a:$!")
done
for r in "${runs[@]}"; do
    wait "${r#*:}" || failed=1
    grep -v '^$\|^Build succeeded\|0 Warning(s)\|0 Error(s)\|^Time Elapsed' "$t/${r%%:*}.log" || true
done
[ $failed = 0 ] && echo "coreclr: all of it passed"
exit $failed
