#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Install packages on a CI machine: tools/ci-apt.sh PACKAGE...
#
# A download that stalls is given up and tried again: a mirror that stopped
# answering once held a release for 13 minutes at a step that takes 25 seconds.
# Only the download has the time limit. What it already has stays, so a slow
# one gets further each time.
set -eu
[ $# -gt 0 ] || { echo "usage: tools/ci-apt.sh PACKAGE..." >&2; exit 2; }
root=
[ "$(id -u)" = 0 ] || root=sudo
limit=${CI_APT_LIMIT:-100}
try=1
until $root timeout -k 5 "$limit" sh -c 'o="-q -o Acquire::Retries=2 -o Acquire::http::Timeout=20 -o Acquire::https::Timeout=20"
        apt-get $o update && apt-get $o -y --download-only install "$@"' sh "$@"; do
    [ "$try" -lt 4 ] || { echo "ci-apt: no packages after $try tries" >&2; exit 1; }
    echo "ci-apt: try $try got stuck or failed, again" >&2
    try=$((try + 1))
    sleep "${CI_APT_PAUSE:-5}"
done
$root env DEBIAN_FRONTEND=noninteractive apt-get -q -y install "$@"
