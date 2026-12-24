#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# tools/dist.sh BIN VERSION OUT: the Linux server bundle (make dist).
#
# openfsd-linux-ARCH.tar.gz holds openfsd/{openfsd, install.sh, openfsd.service,
# legacy-export.sh, LICENSE, VERSION}. install.sh (openfsdctl) installs it;
# the release workflow publishes it with SHA256SUMS.
set -eu
bin=$1 version=$2 out=$3
[ -x "$bin" ] || { echo "dist: no $bin (run make first)" >&2; exit 1; }
here=$(cd "$(dirname "$0")/.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/openfsd"
cp "$bin" "$tmp/openfsd/openfsd"
# the bundled openfsdctl knows the version it shipped with
sed "s/@VERSION@/$version/" "$here/install.sh" >"$tmp/openfsd/install.sh"
cp "$here/deploy/openfsd.service" "$here/tools/legacy-export.sh" "$here/LICENSE" "$tmp/openfsd/"
chmod 0755 "$tmp/openfsd/openfsd" "$tmp/openfsd/install.sh" "$tmp/openfsd/legacy-export.sh"
chmod 0644 "$tmp/openfsd/openfsd.service" "$tmp/openfsd/LICENSE"
printf '%s\n' "$version" >"$tmp/openfsd/VERSION"
mkdir -p "$(dirname "$out")"
# reproducible: fixed order, owner and times
(cd "$tmp" && find openfsd -type f | LC_ALL=C sort >list &&
    tar --owner=0 --group=0 --numeric-owner --mtime=@0 -cf - -T list 2>/dev/null ||
    tar -cf - -T list) | gzip -n9 >"$out"
echo "$out"
