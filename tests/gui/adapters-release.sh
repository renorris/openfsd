#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The adapters of a release: the scripts that build and check them
# (tools/adapters-build.sh, adapter-check.py) with made-up packages and a key
# of its own, and the openfsd client's code that installs them, from a release
# server on loopback. Nothing leaves this computer.
#   make build/release-sign build/clients-test && tests/gui/adapters-release.sh
# PART=windows, macos or client is one of its parts; without it all three run side by side.
set -euo pipefail
here=$(cd "$(dirname "$0")/../.." && pwd)
cd "$here"
if [ -z "${PART:-}" ]; then
    said=$(mktemp -d)
    trap 'rm -rf "$said"' EXIT
    pids=() bad=0
    for p in windows macos client; do
        PART=$p bash "$0" >"$said/$p" 2>&1 &
        pids+=("$p:$!")
    done
    for p in "${pids[@]}"; do
        wait "${p#*:}" || bad=1
        cat "$said/${p%%:*}"
    done
    exit $bad
fi
t=$(mktemp -d)
server=
trap '[ -z "$server" ] || kill "$server"; rm -rf "$t"' EXIT
# the adapters' own copy of Harmony, once adapters/managed was built
harmony=$here/build/managed/harmony/Openfsd.Harmony.dll
export HOME=$t/home/someone OPENFSD_ADAPTERS_DIR=$t/clients-made-up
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

# the same for macOS, for both processors: mach FILE [symbols|section|unsigned|arm|lib:NAME|path:NAME]
cat >"$t/mach.py" <<'PY'
import struct, sys
kind = sys.argv[2] if len(sys.argv) > 2 else ""
def named(cmd, head, name):
    body = head + name.encode() + b"\0"
    body += b"\0" * (-len(body) % 8)
    return struct.pack("<II", cmd, 8 + len(body)) + body
def one(cpu):
    cmds = [named(0x0C, struct.pack("<IIII", 24, 0, 0, 0), kind[4:] if kind[:4] == "lib:" else "/usr/lib/libSystem.B.dylib"),
            named(0x8000001C, struct.pack("<I", 12), kind[5:] if kind[:5] == "path:" else "@loader_path"),
            struct.pack("<IIIIII", 0x02, 24, 2048, 2, 2080, 0)]
    if kind != "unsigned":
        cmds.append(struct.pack("<IIII", 0x1D, 16, 2080, 0))
    if kind == "section":
        cmds.append(struct.pack("<II16s48x", 0x19, 72, b"__DWARF"))
    b = struct.pack("<IIIIIIII", 0xFEEDFACF, cpu, 0, 2, len(cmds), sum(map(len, cmds)), 0, 0) + b"".join(cmds)
    b += b"\0" * (2048 - len(b))
    return b + struct.pack("<IBBHQ", 0, 0x3C, 0, 0, 0) + struct.pack("<IBBHQ", 0, 0x66 if kind == "symbols" else 0x0F, 0, 0, 0) + b"\0" * 16
cpus = [0x0100000C] if kind == "arm" else [0x01000007, 0x0100000C]
parts = [one(c) for c in cpus]
head = struct.pack(">II", 0xCAFEBABE, len(cpus))
for i, (c, p) in enumerate(zip(cpus, parts)):
    head += struct.pack(">IIIII", c, 0, 4096 * (i + 1), len(p), 12)
out = head
for i, p in enumerate(parts):
    out += b"\0" * (4096 * (i + 1) - len(out)) + p
open(sys.argv[1], "wb").write(out)
PY

# package ID[/macos]: a package.sh that ships what $t/ship.ID says, one "NAME KIND" a line
package() {
    mkdir -p "$OPENFSD_ADAPTERS_DIR/$1"
    echo "1.0  1.1" >"$OPENFSD_ADAPTERS_DIR/$1/supports"
    cat >"$OPENFSD_ADAPTERS_DIR/$1/package.sh" <<SH
#!/bin/bash
set -e
while read -r name kind; do
    mkdir -p "\$1/\$(dirname "\$name")"
    case \$kind in
    licence) case \$name in # from the checkout it runs in
        *Harmony*) cp adapters/managed/licenses/Harmony.txt "\$1/\$name" ;;
        *MinHook*) cp third_party/minhook/LICENSE.txt "\$1/\$name" ;;
        *onocypher*) cp third_party/monocypher/LICENCE.md "\$1/\$name" ;;
        *pus*) cp third_party/opus/COPYING "\$1/\$name" ;;
        *miniaudio*) cp third_party/miniaudio/LICENSE "\$1/\$name" ;;
        *) cp LICENSE "\$1/\$name" ;;
        esac ;;
    text) echo "text \$2" >"\$1/\$name" ;;
    harmony) cp "$harmony" "\$1/\$name" ;;
    mach*) kind=\${kind#mach}; python3 "$t/mach.py" "\$1/\$name" \${kind#=} ;;
    home) python3 "$t/pe.py" "\$1/\$name"; printf %s "$HOME/src" >>"\$1/\$name" ;;
    has:*) python3 "$t/pe.py" "\$1/\$name"; printf %s "\${kind#has:}" >>"\$1/\$name" ;;
    wide:*) python3 "$t/pe.py" "\$1/\$name"; printf %s "\${kind#wide:}" | iconv -f UTF-8 -t UTF-16LE >>"\$1/\$name" ;;
    *) python3 "$t/pe.py" "\$1/\$name" \$kind; printf %s "\$2" >>"\$1/\$name" ;;
    esac
done <"$t/ship.${1%/macos}"
SH
    chmod +x "$OPENFSD_ADAPTERS_DIR/$1/package.sh"
}
ship() { printf '%s\n' "${@:2}" >"$t/ship.$1"; }
list=openfsd-adapters.manifest
release=v1.0.0 # the next build's
build() { rm -rf "$t/out"; tools/adapters-build.sh "$release" "$t/out" "$@"; }

package vrc
package vpilot
mine="LICENSE.txt licence"
inside=("LICENSE-Monocypher.txt licence" "LICENSE-Opus.txt licence" "LICENSE-miniaudio.txt licence") # the adapter library
dotnet=("licenses/openfsd.txt licence" "licenses/Harmony.txt licence" "licenses/monocypher.txt licence"
    "licenses/opus.txt licence" "licenses/miniaudio.txt licence")
both=("openfsd-xpilot mach" "libopenfsd_host.dylib mach" "libopenfsd_adapter.dylib mach" "Openfsd.Adapter.xpilot.dll"
    "licenses/openfsd.txt licence" "licenses/monocypher.txt licence" "licenses/opus.txt licence" "licenses/miniaudio.txt licence")

if [ "$PART" = windows ]; then
echo "adapters-build: what a package may hold"
ship vrc "openfsd-vrc.exe" "openfsd-vrc.dll" "openfsd_adapter.dll" "$mine" "${inside[@]}"
ok "a good package" build vrc
ok "its zip" test -s "$t/out/openfsd-adapter-vrc-windows-x86_64.zip"
cp "$t/out/openfsd-adapter-vrc-windows-x86_64.zip" "$t/first.zip"
ok "again" build vrc
ok "the same files make the same zip" cmp "$t/first.zip" "$t/out/openfsd-adapter-vrc-windows-x86_64.zip"
ok "what it works with" grep -qx "supports vrc windows-x86_64 1.0 1.1" "$t/out/$list"
ok "and nothing about how to tell them" bash -c "! grep -q '^builds ' '$t/out/$list'"
echo "1.0=#4096  1.1=0.7.2" >"$OPENFSD_ADAPTERS_DIR/vrc/builds"
ok "a client whose file has another version, or none" build vrc
ok "how each is told" grep -qx "builds vrc windows-x86_64 1.0=#4096 1.1=0.7.2" "$t/out/$list"
for b in "1.0" "1.0=" "=1" "1.0=a/b" "1.0=1=2"; do
    echo "$b" >"$OPENFSD_ADAPTERS_DIR/vrc/builds"
    refused "builds that say '$b'" "not VERSION=WHAT" build vrc
done
echo "1.2=#1" >"$OPENFSD_ADAPTERS_DIR/vrc/builds"
refused "one it does not work with" "is not in" build vrc
rm "$OPENFSD_ADAPTERS_DIR/vrc/builds"
bad() { ship vrc "openfsd-vrc.exe" "$2"; refused "$1" "$3" build vrc; }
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
    bad "a test build ($form)" "openfsd-vrc.dll $form:never publish this file" "a test build"
    bad "a WAV file for a microphone ($form)" "openfsd-vrc.test.dll $form:TEST BUILD, never publish this file: a WAV file" "a test build"
done
bad "a test module" "test/Openfsd.Vatsys.Test.dll" "a test module"
native=("$mine" "LICENSE-MinHook.txt licence" "${inside[@]}")
ship vrc "openfsd-vrc.exe" "${dotnet[@]}" "${native[@]}"
ok "every licence text the builds add" build vrc
hooks="openfsd-vrc.dll has:MH_ERROR_ALREADY_INITIALIZED" glue="Openfsd.Adapter.vrc.dll has:HarmonyLib"
# lacks WHOSE FILE...: a package without that licence text
lacks() { ship vrc "openfsd-vrc.exe" "${@:2}"; refused "no licence text of $1: ${*:2}" "the licence text of $1 is missing" build vrc; }
ship vrc "openfsd-vrc.exe" "$hooks" "openfsd_adapter.dll" "${native[@]}"
ok "a native package with its licence texts" build vrc
ship vrc "openfsd-vrc.exe" "$glue" "Openfsd.Harmony.dll" "openfsd_adapter.dll" "${dotnet[@]}"
ok "a .NET package with its licence texts" build vrc
lacks openfsd "openfsd-vrc.dll"
lacks openfsd "LICENSE.txt text"
lacks openfsd "licence.txt licence"
lacks MinHook "$hooks" "$mine" "licenses/Harmony.txt licence"
lacks Harmony "Openfsd.Harmony.dll" "$mine" "LICENSE-MinHook.txt licence"
lacks Harmony "$glue" "$mine"
lacks Harmony "$glue" "$mine" "licenses/Harmony.txt text"
lacks Monocypher "openfsd_adapter.dll" "${dotnet[@]:0:2}"
lacks Monocypher "openfsd_adapter.dll" "${native[@]:0:2}"
lacks Monocypher "openfsd-vrc.dll has:openfsd-adapter v1.0.1" "$mine"
lacks Opus "openfsd_adapter.dll" "${dotnet[@]:0:3}"
lacks Opus "openfsd_adapter.dll" "${native[@]:0:3}"
lacks Opus "openfsd-vrc.dll has:libopus 1.6.1" "$mine"
lacks miniaudio "openfsd_adapter.dll" "${dotnet[@]:0:4}"
lacks miniaudio "openfsd_adapter.dll" "${native[@]:0:4}"
bad "Harmony under its makers' name" "0Harmony.dll" "not a file an adapter ships"
if [ -f "$harmony" ]; then
    ship vrc "openfsd-vrc.exe" "Openfsd.Harmony.dll harmony" "$mine"
    refused "the adapters' own Harmony alone" "the licence text of Harmony is missing" build vrc
    ship vrc "openfsd-vrc.exe" "Openfsd.Harmony.dll harmony" "${dotnet[@]}"
    ok "the adapters' own Harmony" build vrc
elif [ -n "${NEED_HARMONY:-}" ]; then
    echo "FAIL no $harmony: build adapters/managed first"; fails=$((fails + 1))
else
    echo "adapters-release: SKIPPED the adapters' own Harmony, not on this computer (adapters/managed/build.sh gets it)"
fi
bad "text in a program's clothes" "openfsd-vrc.dll text" "not a Windows program"
ship vrc "openfsd-vrc.dll"
refused "no program to start" "openfsd-vrc.exe: missing" build vrc
ship vrc "openfsd-vrc.exe" "helper.dll" "$mine"
echo helper.dll >"$OPENFSD_ADAPTERS_DIR/vrc/ships"
ok "a file that ID/ships names" build vrc
rm "$OPENFSD_ADAPTERS_DIR/vrc/ships"
ship vrc "openfsd-vrc.exe" "openfsd-extra.dll"
"$OPENFSD_ADAPTERS_DIR/vrc/package.sh" "$t/same" "${release#v}"
cp "$t/same/openfsd-extra.dll" "$t/clients/something.bin"
export OPENFSD_CLIENT_FILES=$t/clients
refused "a client's file under another name" "the same file as one of a client's own" build vrc
unset OPENFSD_CLIENT_FILES
unset OPENFSD_CLIENT_FILES
ship vrc "openfsd-vrc.exe" "$mine"
refused "a client nobody knows" "not a client" build other
for v in 1.0.0 v1.0 dev ../v1.0.0 "v1.0.0 "; do
    release=$v
    refused "the version '$v'" "not a release's version" build vrc
done
release=v1.0.0
ok "a build" build vrc
refused "another build over it" "is not empty" tools/adapters-build.sh v1.0.0 "$t/out" vrc

fi

if [ "$PART" = macos ]; then
echo "adapters-build: what a package for macOS may hold"
package xpilot/macos
ship xpilot "${both[@]}"
ok "a good package" build xpilot
ok "its zip" test -s "$t/out/openfsd-adapter-xpilot-macos.zip"
ok "what it works with" grep -qx "supports xpilot macos 1.0 1.1" "$t/out/$list"
modes() { python3 -I -c 'import sys, zipfile
print(*(i.filename for i in zipfile.ZipFile(sys.argv[1]).infolist() if i.external_attr >> 16 & 0o111))' "$1"; }
ok "what can be started in it" test "$(modes "$t/out/openfsd-adapter-xpilot-macos.zip")" = "libopenfsd_adapter.dylib libopenfsd_host.dylib openfsd-xpilot"
badm() { ship xpilot "$2" "${both[@]:1}"; refused "$1" "$3" build xpilot/macos; }
badm "a program with a debugger's symbols" "openfsd-xpilot mach=symbols" "debugger's symbols"
badm "a program with debug sections" "openfsd-xpilot mach=section" "debug sections"
badm "a program nobody signed" "openfsd-xpilot mach=unsigned" "not signed"
badm "a program for one processor" "openfsd-xpilot mach=arm" "for arm64 only"
badm "a program that needs a library of its build's" "openfsd-xpilot mach=lib:/opt/homebrew/lib/libssl.dylib" "it needs /opt/homebrew/lib/libssl.dylib"
badm "a program that looks elsewhere for its libraries" "openfsd-xpilot mach=path:/opt/lib" "it needs /opt/lib"
badm "text in a program's clothes" "openfsd-xpilot text" "not a macOS program"
badm "a program for Windows" "openfsd-xpilot.exe" "not a file an adapter ships"
badm "no program to start" "licenses/openfsd.txt licence" "openfsd-xpilot: missing"
ship xpilot "openfsd-xpilot mach" "libopenfsd_adapter.dylib mach" "licenses/openfsd.txt licence"
refused "no licence text of what is inside" "the licence text of Opus is missing" build xpilot/macos
refused "one that is not there" "no xpilot/package.sh" build xpilot/windows
ship xpilot "openfsd-xpilot.exe" "$mine" # both kinds: each gets what is wrong for the other
package xpilot
ok "for Windows alone" build xpilot/windows
ship xpilot "${both[@]}"
refused "both of them" "not a file an adapter ships" build xpilot
fi

if [ "$PART" = client ]; then
echo "adapters-build: the signed list"
ship vrc "openfsd-vrc.exe" "$mine"
eval "$(build/release-sign keygen | awk '$1 == "secret" { print "sec=" $2 } $1 == "public" { print "pub=" $2 }')"
ok "no key, no signature" test ! -e "$t/out/$list.sig"
export CLIENT_VERIFY_KEY=$pub
other=$(build/release-sign keygen | awk '$1 == "secret" { print $2 }')
refused "another key than the client's" "another key" env OPENFSD_RELEASE_SIGNING_KEY="$other" tools/adapters-build.sh v1.0.0 "$t/o" vrc
www=$t/www/download
mkdir -p "$www"
# put VERSION [ID...]: that release, on the server
put() { release=$1; OPENFSD_RELEASE_SIGNING_KEY=$sec build "${@:2}" && rm -rf "${www:?}/$1" && mv "$t/out" "$www/$1"; }
ship vpilot "OpenfsdVpilot.exe" "openfsd_adapter.dll" "${dotnet[@]}"
echo "1.1=0.7.2" >"$OPENFSD_ADAPTERS_DIR/vpilot/builds"
ok "a release" put v1.0.0
ok "is signed" build/release-sign verify "$www/v1.0.0/$list" "$www/v1.0.0/$list.sig" "$pub"
ok "has every adapter there is" test "$(cd "$www/v1.0.0" && echo *)" = \
    "openfsd-adapter-vpilot-windows-x86_64.zip openfsd-adapter-vrc-windows-x86_64.zip $list $list.sig"
ok "says which release it is" grep -qx "version v1.0.0" "$www/v1.0.0/$list"
ok "as each adapter does" test "$(grep -c '^adapter v[a-z]* windows-x86_64 1.0.0 ' "$www/v1.0.0/$list")" = 2
ok "a release candidate" put v1.1.0-rc.1 vrc vpilot
ok "a development build" put v1.1.0-rc.1.dev.7 vrc vpilot
one="adapter vrc windows-x86_64 1.0.0 a.zip $(printf '%064d' 1) 5"
# lines WORDS TEXT: what release-sign must refuse
lines() { printf '%b\n' "$2" >"$t/lines"; refused "a list of: $2" "$1" build/release-sign adapters v1.0.0 "$t/lines"; }
lines "no adapter" ""
lines "on the list twice" "$one\n$one"
lines "comes after its adapter line" "supports vrc windows-x86_64 1.0\n$one"
lines "not a line of an adapter list" "$one\nneeds vrc windows-x86_64 v2.1.0"
lines "not an adapter line" "adapter vrc windows-x86_64 1.0.0 ../a.zip $(printf '%064d' 1) 5"

echo "the client: the adapters of its own release"
if [ -x build/clients-test ]; then
    python3 -I -u - "$t/www" "$t/port" >"$t/served" 2>&1 <<'PY' &
import functools, http.server, os, sys
s = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(http.server.SimpleHTTPRequestHandler, directory=sys.argv[1]))
open(sys.argv[2] + ".new", "w").write(str(s.server_address[1]))
os.rename(sys.argv[2] + ".new", sys.argv[2])
s.serve_forever()
PY
    server=$!
    for _ in $(seq 100); do [ ! -s "$t/port" ] || break; sleep 0.1; done
    export OPENFSD_CLIENT_UPDATE_URL=http://127.0.0.1:$(cat "$t/port") OPENFSD_CLIENT_UPDATE_KEY=$pub
    export OPENFSD_CLIENT_WINE=/bin/sh OPENFSD_CLIENT_ADAPTERS=$t/adapters
    mkdir "$t/cfg"
    # install VERSION [ID]: as a client of that release
    install() { build/clients-test --install "$t/cfg" "${2:-vpilot}" "$1"; }
    # ours KEY: a reason of the client's own (locale/en.toml)
    ours() { python3 "$here/tests/locale/texts.py" "gui.adapters.$1" || echo "no text $1"; }
    says() { checks=$((checks + 1)); install "${@:3}" >"$t/log" 2>&1 || true; grep -qF -- "$2" "$t/log" || { echo "FAIL $1: does not say \"$2\""; sed 's/^/    /' "$t/log"; fails=$((fails + 1)); }; }
    here() { [ "$(cat "$t/adapters/$1/current")" = "$2" ] && [ -s "$t/adapters/$1/$2/$3" ]; }
    says "the first press" "installed 1.0.0, works with 1.0 1.1" v1.0.0
    ok "it is there" here vpilot 1.0.0 OpenfsdVpilot.exe
    says "after the client's update" "installed 1.1.0-rc.1, works with" v1.1.0-rc.1
    ok "the update's is there" here vpilot 1.1.0-rc.1 OpenfsdVpilot.exe
    says "an older client, installed again" "installed 1.0.0, works with" v1.0.0
    says "a client built from source" "$(ours from_source)" dev vrc
    says "a release without adapters" "$(ours release_has_none)" v0.9.0 vrc
    says "one that is not on the list" "installed 1.0.0" v1.0.0 vrc
    cp -R "$www/v1.0.0" "$www/v1.2.0"
    says "the list of another release" "$(ours list_damaged)" v1.2.0
    ok "a release to damage" put v1.3.0
    printf x | dd of="$www/v1.3.0/openfsd-adapter-vpilot-windows-x86_64.zip" bs=1 seek=300 conv=notrunc 2>/dev/null
    says "a package that was changed" "$(ours damaged)" v1.3.0
    sed -i.bak 's/ 1.3.0 / 1.4.0 /' "$www/v1.3.0/$list"
    rm -r "$t/cfg/update" # the good one, kept from before
    says "a list that was changed" "$(ours list_damaged)" v1.3.0 vrc
    ok "nothing of these was installed" here vpilot 1.0.0 OpenfsdVpilot.exe
    if [ "$(uname -s)" = Darwin ]; then # what this computer runs itself
        package xpilot/macos
        ship xpilot "${both[@]}"
        ok "a release with an adapter for macOS" put v1.5.0
        wine=$OPENFSD_CLIENT_WINE
        unset OPENFSD_CLIENT_WINE
        says "an adapter for macOS" "installed 1.5.0, works with 1.0 1.1" v1.5.0 xpilot
        ok "it is there" here xpilot 1.5.0 openfsd-xpilot
        ok "it can be started" test -x "$t/adapters/xpilot/1.5.0/openfsd-xpilot"
        ok "nothing else is a program" test ! -x "$t/adapters/xpilot/1.5.0/Openfsd.Adapter.xpilot.dll"
        says "one that is for Windows only" "$(ours none_here)" v1.5.0 vrc
        export OPENFSD_CLIENT_WINE=$wine
    fi
    kill "$server"; wait "$server" 2>/dev/null || true; server=
    says "no network" "$(ours unreachable)" v1.1.0-rc.1.dev.7 vrc
else
    echo "FAIL no build/clients-test"; fails=$((fails + 1))
fi

fi

echo "adapters-release: $PART: $checks checks, $fails failures"
[ "$fails" = 0 ]
