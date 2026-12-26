#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# What can be tested of the clients' own parts without the clients and without Windows: their pure files here,
# and that the test builds and stand-ins still compile. The packages themselves are built and checked by
# tools/adapters-build.sh. Needs a C compiler, mingw-w64 and the .NET SDK 8 or later. The tests run side by
# side; what each said is in build/adapters-clients/.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
cd "$root"
unset OPENFSD_ADAPTERS_DIR
. adapters/managed/dotnet.sh
out=$root/build/adapters-clients
rm -rf "$out"
mkdir -p "$out"
cc=${CC:-cc}
inc=(-Isrc -Ibuild/gen -Iadapters/native)
san=(-g -O1 -fsanitize=address,undefined)
core=(src/core/json.c src/core/buf.c src/core/slice.c)
make -s build/gen/text/stamp build/gen/text/cs/{adapters,vatsys}.cs # the words of locale/

names=() pids=()
run() { # NAME COMMAND...
    ("${@:2}") >"$out/$1.log" 2>&1 &
    names+=("$1") pids+=($!)
}
# a project of tests, built apart from its sources, and run
dotnet_test() { # DIR PROJECT
    "$DOTNET" build "$2" -c Release -nologo -v:quiet -p:OpenfsdManaged="$root/adapters/managed" \
        -p:BaseIntermediateOutputPath="$1/obj/" -p:MSBuildProjectExtensionsPath="$1/obj/" -p:OutputPath="$1/bin/" &&
        "$DOTNET" "$1/bin/$(basename "$2" .csproj).dll"
}
c_test() { # NAME SOURCE...
    "$cc" -std=gnu99 -Wall "${san[@]}" "${inc[@]}" -o "$out/$1" "${@:2}" -lm && "$out/$1"
}

run euroscope bash "$here/euroscope/tests/text_test.sh" adapters/native src build/gen
run vrc bash "$here/vrc/tests/host_test.sh" adapters/native src build/gen
run euroscope-radio bash "$here/euroscope/tests/run.sh" adapters/native src build/gen
run swift c_test swift-pure "$here"/swift/{tests/test_pure.c,native/sw_pure.c}
run swift-voice bash "$here/swift/tests/voice/test.sh" adapters/native src build/gen
run xpilot-conf c_test xpilot-conf "$here"/xpilot/{tests/conf_test.c,native/conf.c} "${core[@]}"
for t in follow ground start; do
    run xpilot-$t c_test xpilot-$t "$here"/xpilot/{tests/${t}_test.c,native/follow.c,native/ground.c,tests/standin/plugmodel.c}
done
run xpilot-words c_test xpilot-words "$here"/xpilot/{tests/words_test.c,native/edits.c} src/core/{buf,slice,text}.c \
    build/gen/text/{langs,xpilot,adapters}.c
run xpilot-talk c_test xpilot-talk "$here"/xpilot/{tests/talk_test.c,native/talk.c} src/core/text.c build/gen/text/{langs,xpilot}.c
run gates python3 "$root/adapters/managed/tests/gates.py" "$here/vpilot/glue" "$here/vatsys/glue"
run vatsys dotnet_test "$out/vatsys" "$here/vatsys/tests/mapping/mapping.csproj"
run vpilot dotnet_test "$out/vpilot" "$here/vpilot/tests/ground/ground.csproj"
run xpilot-standin bash "$here/xpilot/tests/standin/build.sh" "$out/xpsim.exe"

bad=0
wait_all() {
    local i
    for i in "${!pids[@]}"; do
        if wait "${pids[$i]}"; then
            echo "ok    ${names[$i]}: $(tail -n 1 "$out/${names[$i]}.log")"
        else
            echo "FAIL  ${names[$i]}"
            tail -n 40 "$out/${names[$i]}.log" | sed 's/^/      /'
            bad=1
        fi
    done
    names=() pids=()
}
wait_all
[ "$bad" = 0 ] || exit 1

# These share the generic part's build directories: one after the other.
make -s adapter-windows
for t in "vrc-fault vrc/tests/fault_build.sh" "swift-fault swift/tests/fault/build.sh $root" \
    "swift-types swift/tests/typetest/build.sh $root" "swift-sim swift/tests/sim/build.sh $root" \
    "vatsys-module vatsys/tests/build.sh" "vpilot-sim vpilot/tests/build.sh"; do
    read -r name script arg <<<"$t"
    run "$name" bash "$here/$script" ${arg:+"$arg"} "$out/$name"
    wait_all
done
[ "$bad" = 0 ] || exit 1
echo "adapters/clients: ok"
