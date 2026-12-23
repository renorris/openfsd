#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# License headers on source files, as the REUSE specification has them
# (https://reuse.software): two SPDX lines at the top of each file, after a
# #! line (and a Python coding line, or a Dockerfile parser directive).
#
#   tools/license-headers.sh --check   list tracked source files without one; exit 1 if any (make license-check)
#   tools/license-headers.sh --staged  the pre-commit hook (.githooks/pre-commit, `make hooks`): add the
#                                      header to each staged source file that lacks it, in the index and
#                                      in the working tree; the rest of a partly staged file stays unstaged
#   tools/license-headers.sh --all     the same for every tracked source file
#
# Source files: C, Objective-C and C#, JavaScript, CSS, shell, Python, PowerShell, Lua, NSIS, batch
# files, Makefiles and Dockerfiles. Not third_party/ (their own licences), not test fixtures (compared
# byte for byte) other than the scripts that write them.
set -eu

COPYRIGHT='2026 Reese Norris'
LICENSE_ID='MIT'

# the comment style of a path, or nothing if it gets no header
style() {
    case $1 in
    third_party/* | */bin/* | */obj/*) return 0 ;;
    tests/fixtures/*.py) ;;
    tests/fixtures/*) return 0 ;;
    esac
    case $1 in
    *.c | *.h | *.m | *.css) echo c ;;
    *.cs | *.js) echo slash ;;
    *.sh | *.py | *.ps1 | Makefile | */Makefile | *.mk | Dockerfile | */Dockerfile) echo hash ;;
    *.lua) echo dash ;;
    *.nsi) echo semi ;;
    *.bat | *.cmd) echo rem ;;
    esac
}

# stdin has a header?
has_header() {
    head -n 12 | grep -q 'SPDX-License-Identifier:'
}

# stdin -> stdout with the header added
add_header() {
    awk -v st="$1" -v cr="$COPYRIGHT" -v id="$LICENSE_ID" '
    function emit(eol) {
        if (st == "c")     { a = "/* "; z = " */" }
        if (st == "slash") { a = "// "; z = "" }
        if (st == "hash")  { a = "# ";  z = "" }
        if (st == "dash")  { a = "-- "; z = "" }
        if (st == "semi")  { a = "; ";  z = "" }
        if (st == "rem")   { a = "@REM "; z = "" }
        printf "%sSPDX-FileCopyrightText: %s%s%s\n", a, cr, z, eol
        printf "%sSPDX-License-Identifier: %s%s%s\n", a, id, z, eol
    }
    # lines that must stay first
    function keep(line, n) {
        if (n == 1 && line ~ /^#!/) return 1
        if (n <= 2 && line ~ /^#.*coding[:=]/) return 1
        if (line ~ /^# *(syntax|escape|check) *=/) return 1
        return 0
    }
    {
        eol = ($0 ~ /\r$/) ? "\r" : ""
        if (!done && keep($0, NR)) { print; next }
        if (!done) {
            emit(eol)
            if ($0 != "" && $0 != "\r") printf "%s\n", eol
            done = 1
        }
        print
    }
    END { if (!done) emit("") }'
}

# one file: in the index, and in the working tree when it lacks the header too
fix_path() {
    p=$1
    st=$(style "$p")
    [ -n "$st" ] || return 0
    if git cat-file -e ":$p" 2>/dev/null && ! git show ":$p" | has_header; then
        mode=$(git ls-files -s -- "$p" | awk '{print $1; exit}')
        sha=$(git show ":$p" | add_header "$st" | git hash-object -w --stdin)
        git update-index --cacheinfo "$mode,$sha,$p"
        echo "license-headers: added to $p"
    fi
    if [ -f "$p" ] && ! has_header <"$p"; then
        tmp="$p.license-headers.$$"
        add_header "$st" <"$p" >"$tmp"
        cat "$tmp" >"$p" # keep the file's mode
        rm -f "$tmp"
    fi
}

cd "$(git rev-parse --show-toplevel)"
case ${1:-} in
--check)
    bad=0
    for p in $(git ls-files); do
        [ -n "$(style "$p")" ] || continue
        if ! has_header <"$p"; then
            echo "license-headers: no SPDX header: $p"
            bad=1
        fi
    done
    [ $bad = 0 ] || { echo "license-headers: run tools/license-headers.sh --all (or make hooks, then commit)" >&2; exit 1; }
    ;;
--staged)
    git diff --cached --name-only --diff-filter=ACMR -z | tr '\0' '\n' | while IFS= read -r p; do fix_path "$p"; done
    ;;
--all)
    git ls-files | while IFS= read -r p; do fix_path "$p"; done
    ;;
*)
    echo "usage: tools/license-headers.sh --check | --staged | --all" >&2
    exit 2
    ;;
esac
