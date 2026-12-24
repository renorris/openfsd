#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# make ctl-check: install.sh (openfsdctl) against this tree.
#
# The installer and console drive the server through its settings, its HTTP
# API, its log lines and its CLI. When one of those changes, this fails until
# install.sh follows (AGENTS.md). It also lints the script and unit-tests its
# pure helpers. Needs bash 4+; shellcheck when installed.
set -u
cd "$(dirname "$0")/../.." || exit 2
S=install.sh
fails=0
fail() { printf 'ctl-check: FAIL: %s\n' "$*" >&2; fails=$((fails + 1)); }
ok() { :; }

# ---- the script parses and lints --------------------------------------------
bash -n "$S" || fail "bash -n $S"
if command -v shellcheck >/dev/null 2>&1; then
    shellcheck -S warning -s bash "$S" || fail "shellcheck $S"
else
    echo "ctl-check: shellcheck not installed: lint skipped" >&2
fi

# ---- settings catalog <-> the server's environment variables ------------------
# Variables of the server (not of the client, link or GUI, nor debugging aids).
server_vars=$(grep -rhoE '"OPENFSD_[A-Z0-9_]+"' src --include=*.c \
    --exclude-dir=client --exclude-dir=link --exclude-dir=gui | tr -d '"' | sort -u |
    grep -vxE 'OPENFSD_KEYLOG|OPENFSD_VERSION')
catalog_vars=$(sed -n '/^OPENFSD_[A-Z0-9_]*|/s/|.*//p' "$S" | sort -u)
for v in $server_vars; do
    grep -qx "$v" <<<"$catalog_vars" || fail "the server reads $v but the settings catalog in $S does not list it"
done
for v in $catalog_vars; do
    grep -qx "$v" <<<"$server_vars" || fail "$S lists $v but the server does not read it"
done
# every OPENFSD_ variable the script sets is known
for v in $(grep -oE 'OPENFSD_[A-Z0-9_]+' "$S" | sort -u); do
    case $v in OPENFSD_REPO | OPENFSD_REF | OPENFSD_SSH_KEY | OPENFSD_NO_IP_LOOKUP | OPENFSD_ADMIN_PASSWORD | \
        OPENFSD_BUILD_FALLBACK | OPENFSD_CTL_CALLER | OPENFSD_VERSION) continue ;; esac
    grep -qx "$v" <<<"$server_vars" || fail "$S uses $v, which the server does not read"
done

# ---- HTTP API paths --------------------------------------------------------------
for p in $(grep -oE '/api/v1/[A-Za-z0-9_/{}$-]+' "$S" | sed -E 's/\$[A-Za-z_]+/{x}/g; s/\{[a-z]+\}/{x}/g' | sort -u); do
    pat=$(printf '%s' "$p" | sed 's/{x}/{[a-z_]*}/g')
    grep -qE "^  ${pat}:" docs/api/openapi.yaml || fail "$S calls $p, which docs/api/openapi.yaml does not define"
done
for p in /readyz /healthz; do grep -qE "^  $p:" docs/api/openapi.yaml || fail "openapi has no $p"; done

# ---- what the script reads from the server's output -------------------------------
need() { # FILE STRING WHAT
    grep -qF -- "$2" "$1" || fail "$3: '$2' is no longer in $1"
}
need src/main.c 'created administrator: CID 1, password %s' "the first-start password line"
need src/main.c '"v2 join link: %s"' "the join link line"
need src/web/pages.c 'id=\"join-link\"' "the join link on the overview page"
need src/main.c 'strcmp(argv[1], "migrate")' "openfsd migrate"
need src/main.c 'strcmp(argv[1], "backup")' "openfsd backup"
need src/main.c '"--check"' "openfsd backup --check"
need src/main.c 'strcmp(argv[1], "cluster")' "openfsd cluster"
for c in key seed status add remove transfer; do need src/app/cluster_cmd.c "  $c " "openfsd cluster $c"; done
need src/main.c '"--version"' "openfsd --version"
need src/main.c '"--compat"' "openfsd --compat"
need src/main.c 'OPENFSD_COMPAT, OPENFSD_COMPAT_MIN);' "openfsd --compat output"
need src/db/db.c 'is newer than this binary' "the log line of a database a newer release migrated"
for f in '\"level\":' '\"halted\":'; do grep -qF -- "$f" src/cluster/group.c || fail "cluster status and readyz field $f"; done
for f in '\"ready\"' '\"reasons\"' '\"sessions\"'; do grep -rqF -- "$f" src/web/ops.c src/v2srv || fail "readyz field $f"; done
grep -rqF -- '\"registered\"' src || fail "readyz roles.registered"
grep -rqF -- '\"writable\"' src/cluster/group.c || fail "readyz cluster.writable"
for f in '\"match\":' '\"last_ack_ms\":' '\"connected\":' '\"raft\":' '\"leader\":' '\"commit\":' '\"state\":'; do
    grep -qF -- "$f" src/cluster/group.c || fail "cluster status field $f"
done
for f in access_token refresh_token key_value_pairs total clients; do
    grep -rqF -- "\\\"$f\\\"" src/web || fail "API field $f"
done
need deploy/openfsd.service 'EnvironmentFile=-/etc/openfsd/openfsd.env' "the unit's environment file"
need deploy/openfsd.service 'StateDirectory=openfsd' "the unit's state directory"
need deploy/openfsd.service 'ExecStart=/usr/local/bin/openfsd' "the unit's binary path"
need tools/dist.sh 'openfsd-linux-' "the bundle name"
need .github/workflows/release.yml 'SHA256SUMS' "the release checksums"
need .github/workflows/release.yml 'min_upgrade_from:' "min_upgrade_from in the release notes"

# ---- unit tests of the pure helpers ----------------------------------------------------
# shellcheck disable=SC1090
OPENFSDCTL_SOURCE_ONLY=1 source "$S"
ctl_consts
t_eq() { [ "$1" = "$2" ] || fail "$3: got '$1', want '$2'"; }
t_eq "$(ver_cmp v1.2.3 v1.2.3)" 0 "ver_cmp equal"
t_eq "$(ver_cmp v1.2.3 v1.10.0)" -1 "ver_cmp minor"
t_eq "$(ver_cmp v2.0.0 v1.99.99)" 1 "ver_cmp major"
t_eq "$(ver_cmp v2.0.0-rc.1 v2.0.0)" -1 "ver_cmp prerelease"
t_eq "$(ver_cmp v2.0.0-rc.2 v2.0.0-rc.10)" -1 "ver_cmp prerelease numbers"
t_eq "$(ver_cmp v1.0-beta.9-385-ga5dec1d-dirty v1.0.0)" -1 "ver_cmp checkout below releases"
t_eq "$(ver_cmp dev v0.0.1)" -1 "ver_cmp dev"
# development builds (tools/dev-version.sh): between the releases around them
t_eq "$(ver_cmp v2.0.0-dev.9 v2.0.0-dev.10)" -1 "ver_cmp dev builds count up"
t_eq "$(ver_cmp v2.0.0-dev.99 v2.0.0-rc.1)" -1 "ver_cmp dev build below rc"
t_eq "$(ver_cmp v2.0.0-rc.1 v2.0.0-rc.1.dev.5)" -1 "ver_cmp dev build after an rc"
t_eq "$(ver_cmp v2.0.0-rc.1.dev.5 v2.0.0-rc.2)" -1 "ver_cmp dev build below the next rc"
t_eq "$(ver_cmp v2.0.0-rc.1.dev.5 v2.0.0)" -1 "ver_cmp dev build below the release"
t_eq "$(ver_cmp v2.0.0 v2.0.1-dev.6)" -1 "ver_cmp release below the dev build after it"
t_eq "$(ver_cmp v2.0.1-dev.6 v2.0.0)" 1 "ver_cmp dev build above the release before"
ver_is_dev v2.0.1-dev.6 || fail "ver_is_dev dev build"
ver_is_dev v2.0.0-rc.1.dev.6 || fail "ver_is_dev dev build after an rc"
! ver_is_dev v2.0.0-rc.1 || fail "ver_is_dev rc"
! ver_is_dev v2.0.0 || fail "ver_is_dev release"
dv() { sh tools/dev-version.sh "$@"; }
t_eq "$(dv 7 v1.0-beta.9)" v2.0.0-dev.7 "dev-version before any v2 tag"
t_eq "$(dv 8 v1.0-beta.9 v2.0.0-rc.1 v2.0.0-dev.7)" v2.0.0-rc.1.dev.8 "dev-version after an rc"
t_eq "$(dv 9 v2.0.0-rc.1 v2.0.0 v2.0.0-rc.1.dev.8)" v2.0.1-dev.9 "dev-version after a release"
t_eq "$(dv 10 v2.0.0 v2.1.0-rc.2 v2.1.0-rc.10 v2.0.1-dev.9)" v2.1.0-rc.10.dev.10 "dev-version highest rc"
t_eq "$(dv 11 v2.9.0 v2.10.0)" v2.10.1-dev.11 "dev-version numeric order"
# the container image's tags (tools/image-tags.sh): moving tags only move forward
it() { sh tools/image-tags.sh "$@" | paste -sd' ' -; }
t_eq "$(it v2.0.0-dev.16 v1.0-beta.9 v2.0.0-dev.15)" "2 dev" "image tags: a dev build while there is no other v2"
t_eq "$(it v2.0.0-rc.1 v2.0.0-dev.16)" "2.0.0-rc.1 2 beta dev" "image tags: the first candidate"
t_eq "$(it v2.0.0-rc.1.dev.20 v2.0.0-rc.1)" "dev" "image tags: a dev build after a candidate"
t_eq "$(it v2.0.0 v2.0.0-rc.1)" "2.0.0 2.0 2 latest beta dev" "image tags: the first release"
t_eq "$(it v2.1.0-rc.1 v2.0.0)" "2.1.0-rc.1 beta dev" "image tags: a candidate after a release"
t_eq "$(it v2.0.5 v2.1.0 v2.0.4)" "2.0.5 2.0" "image tags: a fix to an older line"
t_eq "$(it v2.1.10 v2.1.9)" "2.1.10 2.1 2 latest beta dev" "image tags: numeric order"
for v in fsd-latest web-latest v1 v2.0 ''; do
    sh tools/image-tags.sh "$v" v2.0.0 >/dev/null 2>&1 && fail "image-tags takes '$v' for a version"
done
# the compose file: the published image, the older release's service names and volume
need docker-compose.yml 'image: ghcr.io/renorris/openfsd:2' "the image docker compose runs"
for f in '  fsd:' '  fsdweb:' '  sqlite:' '- sqlite:/old:ro' 'condition: service_completed_successfully' '"migrate", "--once"'; do
    need docker-compose.yml "$f" "docker compose up in an older checkout upgrades it"
done
for f in '  fsd:' '  fsdweb:' '  sqlite:'; do
    need tests/fixtures/legacy/v1.0-docker-compose.yml "$f" "the older compose file"
done
grep -nE '(fsd|web)-latest' docker-compose.yml .github/workflows/release.yml && fail "the older servers' image tags are used"
ch_valid dev && ch_valid beta && ch_valid stable && ! ch_valid nightly || fail "ch_valid"
ver_is_release v2.1.0 || fail "ver_is_release v2.1.0"
ver_is_release v1.0-beta.9-385-ga5dec1d && fail "ver_is_release of a git describe"
t_eq "$(list_add "" a)" a "list_add empty"
t_eq "$(list_add a,b b)" a,b "list_add present"
t_eq "$(list_add a,b c)" a,b,c "list_add new"
t_eq "$(list_del a,b,c b)" a,c "list_del"
t_eq "$(list_del a a)" "" "list_del last"
tmp=$(mktemp)
printf '# comment\nOPENFSD_A=1\nOTHER=keep me\n' >"$tmp"
kv_set "$tmp" OPENFSD_A 2
kv_set "$tmp" OPENFSD_B 'has spaces "and" \back'
kv_set "$tmp" OPENFSD_C 'openfsd://h:6810#abc_-'
t_eq "$(kv_get "$tmp" OPENFSD_A)" 2 "kv replace"
t_eq "$(kv_get "$tmp" OPENFSD_B)" 'has spaces "and" \back' "kv quoting round trip"
t_eq "$(kv_get "$tmp" OPENFSD_C)" 'openfsd://h:6810#abc_-' "kv hash in value"
t_eq "$(kv_get "$tmp" OTHER)" 'keep me' "kv keeps unknown lines"
grep -q '^# comment$' "$tmp" || fail "kv keeps comments"
kv_unset "$tmp" OPENFSD_A
kv_get "$tmp" OPENFSD_A >/dev/null && fail "kv_unset"
# systemd reads what kv_set wrote the same way (when systemd-run is not at hand, check the quoting rule)
grep -q '^OPENFSD_C="openfsd://h:6810#abc_-"$' "$tmp" || fail "a value with # is quoted for systemd"
rm -f "$tmp"
validate OPENFSD_FSD_MAX_PER_IP 16 >/dev/null || fail "validate int"
validate OPENFSD_FSD_MAX_PER_IP x >/dev/null && fail "validate int rejects"
validate OPENFSD_P2P on >/dev/null || fail "validate onoff"
validate OPENFSD_HTTP_ADDR :8000 >/dev/null || fail "validate addr"
validate OPENFSD_HTTP_ADDR nope >/dev/null && fail "validate addr rejects"
validate OPENFSD_FSD_LEGACY :6809,127.0.0.1:6812 >/dev/null || fail "validate addrs"
validate OPENFSD_FSD_LEGACY :6809,nope >/dev/null && fail "validate addrs rejects"
validate OPENFSD_FSD_LEGACY off >/dev/null || fail "validate addrs off"
validate OPENFSD_BACKUP_INTERVAL 6h >/dev/null || fail "validate dur"
validate OPENFSD_RELAY_POLICY sometimes >/dev/null && fail "validate enum rejects"
t_eq "$(json_str 'a"b\c')" '"a\"b\\c"' "json_str"
t_eq "$(curlq 'x"y')" '"x\"y"' "curlq"

if [ "$fails" -gt 0 ]; then
    printf 'ctl-check: %d failure(s)\n' "$fails" >&2
    exit 1
fi
echo "ctl-check: ok"
