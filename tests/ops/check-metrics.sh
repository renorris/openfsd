#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Checks that every metric the alert rules and the Grafana dashboard use is
# served by a running openfsd. Starts nothing itself.
#
#   tests/ops/check-metrics.sh [--allow-missing PREFIX]... URL [FILE...]
#
# URL is a /metrics endpoint, e.g. http://127.0.0.1:8000/metrics. With
# OPENFSD_METRICS_TOKEN set, it is sent as the bearer token. FILE defaults to
# deploy/prometheus/openfsd-alerts.yml and deploy/grafana/openfsd.json.
# A name counts as served when the scrape has a sample of it, or of it with a
# histogram suffix (_bucket, _sum, _count). Names under an --allow-missing
# PREFIX may be absent (features that are off on this server: openfsd_cluster_,
# openfsd_backup, openfsd_v2_). Exit status: 0 all served, 1 some missing,
# 2 usage or scrape error.
set -u

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
allow=""
while [ $# -gt 0 ]; do
    case "$1" in
    --allow-missing)
        [ $# -ge 2 ] || { echo "usage: $0 [--allow-missing PREFIX]... URL [FILE...]" >&2; exit 2; }
        allow="$allow $2"
        shift 2
        ;;
    -h | --help)
        awk 'NR > 1 && /^#/ { sub(/^# ?/, ""); print; next } NR > 1 { exit }' "$0"
        exit 0
        ;;
    *) break ;;
    esac
done
[ $# -ge 1 ] || { echo "usage: $0 [--allow-missing PREFIX]... URL [FILE...]" >&2; exit 2; }
url=$1
shift
if [ $# -eq 0 ]; then
    set -- "$root/deploy/prometheus/openfsd-alerts.yml" "$root/deploy/grafana/openfsd.json"
fi

tmp=$(mktemp -d "${TMPDIR:-/tmp}/check-metrics.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT INT TERM

if [ -n "${OPENFSD_METRICS_TOKEN:-}" ]; then
    curl -fsS --max-time 10 -H "Authorization: Bearer $OPENFSD_METRICS_TOKEN" "$url" >"$tmp/scrape" || exit 2
else
    curl -fsS --max-time 10 "$url" >"$tmp/scrape" || exit 2
fi

# Served: the name of every sample line.
grep -v '^#' "$tmp/scrape" | sed -n 's/^\([a-zA-Z_:][a-zA-Z0-9_:]*\).*/\1/p' | sort -u >"$tmp/served"
[ -s "$tmp/served" ] || { echo "no samples at $url" >&2; exit 2; }

# Referenced: every openfsd_* name and process_start_time_seconds outside
# YAML comments.
cat "$@" | grep -v '^[[:space:]]*#' | grep -oE '(openfsd_[a-z0-9_]+|process_start_time_seconds)' | sort -u >"$tmp/used" || exit 2
[ -s "$tmp/used" ] || { echo "no metric names in $*" >&2; exit 2; }

missing=0
allowed=0
total=0
while read -r name; do
    total=$((total + 1))
    if grep -qx "$name" "$tmp/served" || grep -qx "${name}_bucket" "$tmp/served"; then
        continue
    fi
    ok=0
    for p in $allow; do
        case "$name" in "$p"*) ok=1 ;; esac
    done
    if [ $ok -eq 1 ]; then
        allowed=$((allowed + 1))
        echo "absent (allowed): $name"
    else
        missing=$((missing + 1))
        echo "MISSING: $name"
    fi
done <"$tmp/used"

echo "$total names referenced, $((total - missing - allowed)) served, $allowed absent but allowed, $missing missing"
[ $missing -eq 0 ]
