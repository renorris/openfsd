#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# How `make test` runs the unit tests: every suite in a process of its own, so
# that `make -j4 test` runs four at a time.
#
#   tests/unit/run.sh BUILD start          forget the last run
#   tests/unit/run.sh BUILD suite NAME     run one; its output is in BUILD/unit/NAME.log
#   tests/unit/run.sh BUILD total          the sum; fails when a suite failed or did not run
#
# A suite that fails prints all it said and lets the others run: `total` is what
# fails, so one run shows every failure. By hand: build/unit-tests NAME.
set -u
b=$1 what=$2 d=$1/unit
case $what in
start)
    rm -rf "$d"
    mkdir -p "$d"
    ;;
suite)
    s=$3
    t0=$(date +%s)
    "./$b/unit-tests" "$s" >"$d/$s.log" 2>&1
    rc=$?
    t=$(($(date +%s) - t0))
    # "N checks, M failures", the last thing a suite that got to its end says (Windows ends lines with CR LF)
    sum=$(tr -d '\r' <"$d/$s.log" | grep -aE '^[0-9]+ checks, [0-9]+ failures$' | tail -n 1)
    [ -n "$sum" ] || sum="no result"
    if [ "$rc" = 0 ] && [ "$sum" != "no result" ]; then
        echo "ok   $s: $sum, $t s"
        echo "ok $sum" >"$d/$s.result"
    else
        echo "---- $s"
        cat "$d/$s.log"
        echo "FAIL $s: $sum, exit code $rc, $t s"
        echo "FAIL $sum, exit code $rc" >"$d/$s.result"
    fi
    ;;
total)
    # the program's own list, so that no suite is left out without a word
    suites=$("./$b/unit-tests" --list | tr -d '\r')
    [ -n "$suites" ] || { echo "unit tests: no list of suites" >&2; exit 1; }
    n=0 checks=0 failures=0 bad=0
    for s in $suites; do
        n=$((n + 1))
        r=$(cat "$d/$s.result" 2>/dev/null) || r="FAIL did not run"
        case $r in
        *" checks, "*) c=${r#* } f=${r#*, }; checks=$((checks + ${c%% *})) failures=$((failures + ${f%% *})) ;;
        esac
        case $r in
        ok*) ;;
        *)
            bad=$((bad + 1))
            echo "FAIL $s: ${r#* }"
            [ ! -f "$d/$s.log" ] || tr -d '\r' <"$d/$s.log" | grep -a '^FAIL ' | head -n 20 | sed 's/^/     /'
            ;;
        esac
    done
    echo "$checks checks, $failures failures, $n suites, $bad failed"
    [ "$bad" = 0 ]
    ;;
*)
    echo "usage: tests/unit/run.sh BUILD start|suite NAME|total" >&2
    exit 2
    ;;
esac
