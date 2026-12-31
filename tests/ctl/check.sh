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
# A signal that was ignored when bash started cannot be trapped, and the tests of a lost connection do that: CI's runner
# ignores SIGPIPE, so begin again without that (GNU env; not on macOS, where nothing ignores it)
if [ -n "$(trap -p PIPE)" ] && env --default-signal=PIPE true 2>/dev/null; then exec env --default-signal=PIPE bash "$0" "$@"; fi
cd "$(dirname "$0")/../.." || exit 2
S=install.sh
fails=0
fail() { printf 'ctl-check: FAIL: %s\n' "$*" >&2; fails=$((fails + 1)); }
ok() { :; }
# As CI's runner and systemd's services have it: a program whose reader has gone is not ended, it says "Broken pipe".
# Ignored here too, so that this finds the same on every machine.
trap '' PIPE

# A part in ( ) below ends without a word where set -u meets a variable nobody has set and 2>/dev/null is in force. So its
# last line is "exit 0", and any other status means that the rest of its tests was left out.

# ---- the script parses and lints --------------------------------------------
bash -n "$S" || fail "bash -n $S"
# (the lint and the moves below run beside the rest: "together", at the end)
together=$(mktemp -d) || exit 2
if command -v shellcheck >/dev/null 2>&1; then
    shellcheck -S warning -s bash "$S" deploy/dns/route53 >"$together/lint" 2>&1 &
    lint=$!
else
    lint=''
    echo "ctl-check: shellcheck not installed: lint skipped" >&2
fi
# the second of two functions of one name silently takes the place of the first
for f in $(grep -oE '^[A-Za-z0-9_]+\(\) *\{' "$S" | tr -d '(){ ' | sort | uniq -d); do fail "the function $f is defined twice"; done
# grep -q ends at the first match, and with pipefail the pipe then fails although the line was there. A function that
# prints line by line is read to its end first (<<<"$(...)"): where SIGPIPE is ignored it says "Broken pipe" otherwise
grep -nE '[^|]\| *(as_root )?grep -[a-zA-Z]*q' "$S" tests/upgrade/*.sh && fail "a pipe into grep -q: use grep -q ... < <(...), or <<<\"\$(...)\" for a function that prints line by line"

# Whoever reads about plaintext FSD, the old port, here also reads that it is unsupported (AGENTS.md)
grep -nE '[Cc]lassic|[Pp]laintext FSD|port 6809|port \$\(fsd_port_list' "$S" | grep -vE '^[0-9]+: *#' | grep -vi 'unsupported' && fail "plaintext FSD without \"officially unsupported\" on the same line"
# ... also where a part of the line stands alone: a setting's label in the console and in its history, and what it expects
while IFS= read -r l; do fail "a text about plaintext FSD without \"officially unsupported\": $l"; done < <(
    # shellcheck disable=SC1090
    OPENFSDCTL_SOURCE_ONLY=1 . "./$S"; text_load
    catalog | cut -d'|' -f4 | grep -E '[Cc]lassic|[Pp]laintext|6809' | grep -vi 'officially unsupported'
    validate OPENFSD_FSD_LEGACY nonsense | grep -vi 'officially unsupported')
grep -nE '[Cc]lassic|[Pp]laintext FSD|6809' README.md docs/install.md | grep -vi 'officially unsupported' && fail "plaintext FSD in the docs without \"officially unsupported\" on the same line"
grep -niE '(classic|plaintext|old port|6809).*\(?recommended' "$S" && fail "plaintext FSD is recommended"

# ---- settings catalog <-> the server's environment variables ------------------
# Variables of the server (not of the client, the adapters or the GUI, nor debugging aids).
server_vars=$(grep -rhoE '"OPENFSD_[A-Z0-9_]+"' src --include=*.c \
    --exclude-dir=client --exclude-dir=link --exclude-dir=gui --exclude-dir=adapter | tr -d '"' | sort -u |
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
        OPENFSD_BUILD_FALLBACK | OPENFSD_CTL_CALLER | OPENFSD_VERSION | OPENFSD_TEST_AT) continue ;; esac
    grep -qx "$v" <<<"$server_vars" || fail "$S uses $v, which the server does not read"
done

# ---- HTTP API paths --------------------------------------------------------------
for p in $(grep -oE '/api/v1/[A-Za-z0-9_/{}$.-]+' "$S" | sed -E 's/\$[A-Za-z_]+/{x}/g; s/\{[a-z]+\}/{x}/g' | sort -u); do
    pat=$(printf '%s' "$p" | sed 's/{x}/{[a-z_]*}/g')
    grep -qE "^  ${pat}:" docs/api/openapi.yaml || fail "$S calls $p, which docs/api/openapi.yaml does not define"
done
for p in /readyz /healthz; do grep -qE "^  $p:" docs/api/openapi.yaml || fail "openapi has no $p"; done

# ---- what the script reads from the server's output -------------------------------
need() { # FILE STRING WHAT
    grep -qF -- "$2" "$1" || fail "$3: '$2' is no longer in $1"
}
# A line of the log: its text in the locale (marked "openfsdctl reads this line" there), and its key in the code.
line() { # FILE SECTION KEY TEXT WHAT
    grep -qxF -- "$3 = \"$4\"" < <(awk -v s="[$2]" '/^\[/ { on = $0 == s } on' locale/en.toml) ||
        fail "$5: '$4' is no longer $3 of [$2] in locale/en.toml"
    need "$1" "TE(${2//./_}_$3)" "$5"
}
line src/main.c server.log created_administrator \
    'created administrator: CID 1, password {password} (change it under Account)' "the first-start password line"
line src/main.c server.log join_link 'v2 join link: {link}' "the join link line"
line src/main.c server.log starting 'openfsd {version} starting' "the first line of a start"
line src/main.c server.log no_log_file 'openfsd: cannot open log file {file}' "the line in place of a log"
for k in 'no_leader_yet none yet' 'group_not_reachable not reachable'; do
    line src/main.c server.log "${k%% *}" "cluster: waiting for a leader with a majority (${k#* })" \
        "a start that waits"
done
need src/main.c 'strcmp(argv[1], "migrate")' "openfsd migrate"
need src/main.c 'strcmp(argv[1], "backup")' "openfsd backup"
need src/main.c '"--check"' "openfsd backup --check"
need src/main.c 'strcmp(argv[1], "cluster")' "openfsd cluster"
for c in key seed status add remove transfer; do need src/app/cluster_cmd.c "strcmp(cmd, \"$c\")" "openfsd cluster $c"; done
need src/main.c '"--version"' "openfsd --version"
need src/main.c '"--compat"' "openfsd --compat"
need src/main.c 'OPENFSD_COMPAT, OPENFSD_COMPAT_MIN);' "openfsd --compat output"
line src/db/db.c server.db.log too_new 'db: schema version {version:d} is newer than this binary ({known:d})' \
    "the log line of a database a newer release migrated"
line src/store/pg.c server.store.postgres.log too_new \
    'store: postgres: schema version {version:d} is newer than this binary ({known:d})' "the same with PostgreSQL"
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
need src/web/ops.c '"/metrics/live"' "what the performance page reads"
need src/web/ops.c 'buf_puts(b, "tick_parts");' "the ticks in the live metrics"
for m in $(grep -oE '\bopenfsd_(v2|fsd|loop|store|worker|http|cluster|ready|overloaded)[a-z0-9_]*' "$S" | sed 's/_count$//;s/_sum$//' | sort -u); do
    grep -rqF --include='*.c' -- "\"$m\"" src || fail "install.sh reads the metric $m, which the server does not have"
done
need deploy/openfsd.service 'EnvironmentFile=-/etc/openfsd/openfsd.env' "the unit's environment file"
need deploy/openfsd.service 'StateDirectory=openfsd' "the unit's state directory"
need deploy/openfsd.service 'ExecStart=/usr/local/bin/openfsd' "the unit's binary path"
need tools/dist.sh 'openfsd-linux-' "the bundle name"
need src/app/dnsname.c '"dns-" ROUTE53' "the program of --dns route53 in the bundle"
need src/app/dnsname.c '"/usr/local/share/openfsd/" SHIPPED' "where the program of --dns route53 is installed"
need .github/workflows/release.yml 'SHA256SUMS' "the release checksums"
need .github/workflows/release.yml 'min_upgrade_from:' "min_upgrade_from in the release notes"

# ---- unit tests of the pure helpers ----------------------------------------------------
# shellcheck disable=SC1090
OPENFSDCTL_SOURCE_ONLY=1 source "$S"
# only the tests of the terrain fetch any: the others must not ask GitHub
terrain_step() { :; }
terrain_due() { :; }
terrain_soon() { :; }
ctl_consts
# no test becomes root on the machine it runs on, also where sudo asks for no password
sudo() { echo "a test wanted to be root: sudo $*" >&2; return 1; }
export -f sudo
t_eq() { [ "$1" = "$2" ] || fail "$3: got '$1', want '$2'"; }
# texts: forms for numbers, arguments, and a translation that needs them in another order
# shellcheck disable=SC2034 # read by name
(
    fails=0
    T_t_made='%s has CID %s: 100%%.' T_t_n_one='%s server' T_t_n_other='%s servers'
    t_eq "$(tf T_t_made "Aoife" 1001)" "Aoife has CID 1001: 100%." "a text with arguments"
    t_eq "$(tn T_t_n 1 1), $(tn T_t_n 3 3)" "1 server, 3 servers" "a text with a number"
    T_t_made='CID %s: %s' T_t_made_o='2 1'
    t_eq "$(tf T_t_made "Aoife * M" 1001)" "CID 1001: Aoife * M" "a text with its arguments in another order"
    T_t_opt='--cluster-addr is for %s'
    t_eq "$(tf T_t_opt "a group" 2>&1)" "--cluster-addr is for a group" "a text that begins with an option"
    exit $fails
) || fails=$((fails + $?))
t_eq "$(ver_cmp v1.2.3 v1.2.3)" 0 "ver_cmp equal"
t_eq "$(ver_cmp v1.2.3 v1.10.0)" -1 "ver_cmp minor"
t_eq "$(ver_cmp v2.0.0 v1.99.99)" 1 "ver_cmp major"
t_eq "$(ver_cmp v2.0.0-rc.1 v2.0.0)" -1 "ver_cmp prerelease"
t_eq "$(ver_cmp v2.0.0-rc.2 v2.0.0-rc.10)" -1 "ver_cmp prerelease numbers"
t_eq "$(ver_cmp v1.0-beta.9-385-ga5dec1d-dirty v1.0.0)" -1 "ver_cmp checkout below releases"
t_eq "$(ver_cmp dev v0.0.1)" -1 "ver_cmp dev"
# which release the one-line command installs: never nothing while there is one of any kind (rel_newest)
rels() { # TAG[:pre]...
    local t
    for t in "$@"; do printf '{"tag_name":"%s","prerelease":%s,"draft":false,"published_at":"","body":"","assets":[{"name":"openfsd-linux-x86_64.tar.gz"}]}\n' "${t%:pre}" "$([ "${t%:pre}" = "$t" ] && echo false || echo true)"; done | jq -s -c .
}
# shellcheck disable=SC2034 # used by the functions of install.sh
first_install() (
    ARCH=x86_64 RUN=$(mktemp -d) I_BUNDLE='' I_SOURCE='' I_VERSION='' I_CHANNEL='' QUIET=1
    REL_JSON_CACHE=$(rels "$@")
    as_root() { case $1 in bash) echo "${3##* }" ;; esac; } # the folder it would download to
    conf_or() { echo "$2"; }
    ins_get_bundle && basename "$(cat "$RUN/bundle")"
    rm -rf "$RUN"
)
t_eq "$(first_install v2.0.0-dev.9:pre v2.0.0-dev.15:pre v2.0.0-dev.10:pre)" v2.0.0-dev.15 "one-line command, only development builds"
t_eq "$(first_install v2.0.0-dev.99:pre v2.0.0-rc.1:pre v2.0.0-rc.1.dev.3:pre)" v2.0.0-rc.1 "one-line command, a release candidate"
t_eq "$(first_install v2.1.0-dev.4:pre v2.1.0-rc.1:pre v2.0.0 v2.0.0-rc.2:pre)" v2.0.0 "one-line command, a release"
# the hand-over to an older release's installer is refused when that one cannot do what is asked
old_inst=$(mktemp)
# shellcheck disable=SC2034 # used by ins_fits
fits() { ( LG_N=${N:-0}; declare -A LG=(["0|title"]="Docker containers"); legacy_scan() { :; }; ins_fits "$@" 2>&1 ); }
t_eq "$(N=1 fits "$S" v2 --yes --fresh --domain fsd.example.org --channel dev)" "" "this installer fits itself"
sed 's/^        --fresh)/        --other)/' "$S" >"$old_inst"
t_eq "$(fits "$old_inst" v2 --yes --fresh)" "$(tf T_install_no_option v2 --fresh)" "an option an older installer lacks"
t_eq "$(fits "$old_inst" v2 --yes)" "" "an older installer without that option"
sed 's/^legacy_settle()/other()/' "$S" >"$old_inst"
t_eq "$(fits "$old_inst" v2 --yes)" "" "an older installer on a machine without an older server"
case $(N=1 fits "$old_inst" v2 --yes) in *"$(tf T_install_no_safe_move "Docker containers" v2)"*) ;; *) fail "a move with an installer that may lose the accounts is not refused" ;; esac
rm -f "$old_inst"
# and the one address it is at: GitHub's "latest" is a 404 until there is a release that is no pre-release
one_line='https://raw.githubusercontent.com/renorris/openfsd/beta/install.sh'
for f in README.md docs/install.md install.sh; do need "$f" "$one_line" "the one-line command"; done
grep -rnE 'releases/latest/download/install\.sh|githubusercontent\.com/renorris/openfsd/main/' README.md docs/*.md install.sh .github && fail "an address that does not answer before the first release"
# the same for Windows: the file a release has, and line endings cmd.exe reads
need run-windows.bat "name = 'openfsd-windows-x86_64.exe'" "what run-windows.bat downloads"
need .github/workflows/release.yml 'openfsd-windows-x86_64.exe' "the server for Windows in a release"
[ "$(grep -c $'\r$' run-windows.bat)" = "$(grep -c '' run-windows.bat)" ] || fail "run-windows.bat has lines without a Windows line ending"
need .github/workflows/release.yml "$one_line" "the check after publishing that the one-line command's address answers"
# a menu with boxes: every tick belongs to its own item
menu_reset
menu_tick one One '' 1
menu_add plain Plain
menu_tick two Two '' 0
menu_tick three Three '' 1
t_eq "${M_KEYS[*]}|${M_CHECK[*]}" "one plain two three|1 0 0 1" "menu_tick"
# version 0.1 keeps its settings in the environment, a later one in its database: neither hides the other
look() { # JSON-SETTINGS
    legacy_look_json() { printf '{"accounts":3,"source":"x","administrators":[1],"settings":%s}' "$1"; }
    eval "legacy_look_json() { printf '%s' '$(legacy_look_json "$1")'; }"
    root_fn() { "$@"; }
    legacy_look 0
    printf '%s|%s|%s' "${LG["0|host"]:-}" "${LG["0|url"]:-}" "${LG["0|ident"]:-}"
}
t_eq "$(declare -A LG=(["0|host"]=fsd.example.org ["0|url"]=https://www.example.org); look '{}')" "fsd.example.org|https://www.example.org|" "the environment's address"
t_eq "$(declare -A LG=(["0|host"]=''); look '{"FSD_SERVER_IDENT":"EUROPE","FSD_SERVER_HOSTNAME":"localhost","API_SERVER_BASE_URL":"https://fsd.example.org:8443/x"}')" \
    "fsd.example.org|https://fsd.example.org:8443/x|EUROPE" "the address from the website's"
t_eq "$(declare -A LG=(["0|host"]=''); look '{"FSD_SERVER_HOSTNAME":"myopenfsdserver.com","API_SERVER_BASE_URL":"http://localhost"}')" "||" "the address an old server came with"
# what is read from a container (docker inspect): a setting of several lines, a certificate of its own
insp='[{"Name":"/ofs","State":{"Running":true},"HostConfig":{"PortBindings":{"6809/tcp":[{"HostIp":"","HostPort":"6809"}],"443/tcp":[{"HostIp":"0.0.0.0","HostPort":"443"}]}},
    "Config":{"Image":"docker.io/renorris/openfsd:latest","Cmd":["/openfsd"],"Env":["MOTD=Welcome: hello\nDublin","MYSQL_USER=u","MYSQL_PASS=a\nb=c","HTTP_ADDR=:443",
    "DOMAIN_NAME=example.org","FSD_DOMAIN_NAME=fsd.example.org","TLS_CERT_FILE=/c.pem","TLS_ENABLED=true"]}}]'
got=$(
    have() { [ "$1" = docker ] || [ "$1" = jq ]; }
    docker() { case $1 in ps) echo x ;; inspect) printf '%s' "$insp" ;; esac; }
    legacy_parts_host() { :; }
    root_fn() { "$@"; }
    as_root() { :; }
    legacy_scan
    # shellcheck disable=SC2034 # used by the functions of install.sh
    W_MIGRATE=0 W_WEB='' W_HTTPS='' W_HOST='' W_DOMAIN='' W_FSD='' W_NAME=X W_LOCATION=''
    wiz_defaults 192.0.2.1
    printf '%s|' "$W_HOST" "$W_HTTPS" "$W_DOMAIN" "$W_WEB" "$W_FSD" "$(web_url)" "${LG["0|motd"]}"
    grep -qx 'MYSQL_USER=u' <<<"${LG["0|dsn"]}" && old_changes 0 | tr '\0' '|'
)
t_eq "$got" "fsd.example.org|caddy|example.org|:8000|:6809|https://example.org|Welcome: hello
Dublin|FSD_SERVER_IDENT=X|FSD_SERVER_HOSTNAME=fsd.example.org|API_SERVER_BASE_URL=|WELCOME_MESSAGE=Welcome: hello
Dublin|" "version 0.1 with its own certificate"
# an older server's DATABASE_SOURCE_NAME, in the forms its Go driver took
dsn() { dsn_pg_env "$1" | LC_ALL=C sort | tr '\n' '|'; }
t_eq "$(dsn 'postgres://fsd:p%40ss%3A%2F@db.example.org:5433/net?sslmode=disable')" \
    'PGDATABASE=net|PGHOST=db.example.org|PGPASSWORD=p@ss:/|PGPORT=5433|PGSSLMODE=disable|PGUSER=fsd|' "database address, percent-encoded"
t_eq "$(dsn 'postgresql://fsd@db/net')" 'PGDATABASE=net|PGHOST=db|PGUSER=fsd|' "database address without a password"
t_eq "$(dsn 'postgres://fsd:a:b@[2001:db8::1]:5433/net')" 'PGDATABASE=net|PGHOST=2001:db8::1|PGPASSWORD=a:b|PGPORT=5433|PGUSER=fsd|' "database address, IPv6"
t_eq "$(dsn 'postgres:///net?host=/run/postgresql&user=fsd')" 'PGDATABASE=net|PGHOST=/run/postgresql|PGUSER=fsd|' "database address, a socket"
t_eq "$(dsn "host=127.0.0.1 port=5432  user=fsd password='it\\'s a \\\\ %40' dbname = net sslmode=disable")" \
    "PGDATABASE=net|PGHOST=127.0.0.1|PGPASSWORD=it's a \\ %40|PGPORT=5432|PGSSLMODE=disable|PGUSER=fsd|" "database words, quoted"
t_eq "$(dsn "user=fsd password='' dbname=net")" 'PGDATABASE=net|PGPASSWORD=|PGUSER=fsd|' "database words, empty password"
dsn_pg_env nonsense >/dev/null && fail "something that is no database address is taken for one"
need src/main.c '"--once"' "openfsd migrate --once"
need src/main.c '"--set"' "openfsd migrate --set"
need src/main.c '"--json"' "openfsd migrate --json"
# development builds (tools/next-version.sh): between the releases around them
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
# nv VERSION-IN-PROGRESS N TAGS...: the development build and the release candidate that come next
nv() {
    local next=$1 n=$2
    shift 2
    echo "$(NEXT=$next sh tools/next-version.sh dev "$n" "$@") $(NEXT=$next sh tools/next-version.sh rc "$@")"
}
t_eq "$(nv 2.0.0 7 v1.0-beta.9)" "v2.0.0-dev.7 v2.0.0-rc.1" "next version before any v2 tag"
t_eq "$(nv 2.0.0 8 v1.0-beta.9 v2.0.0-rc.1 v2.0.0-dev.7)" "v2.0.0-rc.1.dev.8 v2.0.0-rc.2" "next version after an rc"
t_eq "$(nv 2.0.0 9 v2.0.0-rc.1 v2.0.0 v2.0.0-rc.1.dev.8 2>/dev/null)" " " "next version after a release: the engineer's to say"
t_eq "$(nv 2.0.9 9 v2.0.0 v2.0.10 2>/dev/null)" " " "next version, one below the newest release"
t_eq "$(nv 2.1.0 9 v2.0.0-rc.1 v2.0.0 v2.0.1-dev.8)" "v2.1.0-dev.9 v2.1.0-rc.1" "next version, a new minor version begun"
t_eq "$(nv 2.0.0 10 v2.0.0 v2.1.0-rc.2 v2.1.0-rc.10 v2.0.1-dev.9)" "v2.1.0-rc.10.dev.10 v2.1.0-rc.11" "next version highest rc"
t_eq "$(nv 2.10.0 11 v2.9.0 v2.10.0-rc.9 v2.10.0-rc.10)" "v2.10.0-rc.10.dev.11 v2.10.0-rc.11" "next version numeric order"
for v in '' 'dev' 'dev x' 'stable 1'; do
    # shellcheck disable=SC2086 # the words of it
    sh tools/next-version.sh $v >/dev/null 2>&1 && fail "next-version takes '$v'"
done
NEXT=2.1 sh tools/next-version.sh rc v2.0.0 >/dev/null 2>&1 && fail "next-version takes a version in progress that is none"
sh tools/next-version.sh rc v1.0.0 >/dev/null || fail "version in deploy/release.conf is no version"
# the pre-push hook, on a repository of its own: it asks when no version is in progress
hook_try() { # BRANCH ANSWERS-FILE: the push's exit status, then version= in the clone
    local rc=0
    (cd "$hk/w" && OPENFSD_ASK_TTY=$2 git push -q origin "HEAD:$1") >"$hk/out" 2>&1 || rc=$?
    echo "$rc $(git -C "$hk/w" show HEAD:deploy/release.conf | sed -n 's/^version=//p')"
}
hk=$(mktemp -d)
mkdir -p "$hk/h/.githooks" "$hk/h/tools" && cp .githooks/pre-push "$hk/h/.githooks/" && cp tools/next-version.sh "$hk/h/tools/"
git init -q --bare "$hk/r"
git init -q "$hk/w"
(
    cd "$hk/w" && git config user.name t && git config user.email t@example.org && git config commit.gpgsign false
    git config core.hooksPath "$hk/h/.githooks" && git remote add origin "$hk/r" && mkdir deploy
    printf '# why\nversion=2.0.0\nmin_upgrade_from=\n' >deploy/release.conf
    git add deploy && git -c core.hooksPath=/dev/null commit -q -m one && git tag v2.0.0-rc.1 && git push -q origin v2.0.0-rc.1
)
t_eq "$(hook_try dev "$hk/none")" "0 2.0.0" "pre-push: a candidate is out, nothing to ask"
git -C "$hk/w" tag v2.0.0 && git -C "$hk/w" push -q origin v2.0.0
t_eq "$(hook_try topic "$hk/none")" "0 2.0.0" "pre-push: a branch that publishes nothing"
git -C "$hk/w" -c core.hooksPath=/dev/null commit -q --allow-empty -m two
t_eq "$(hook_try dev "$hk/none")" "1 2.0.0" "pre-push: no version and nobody to ask"
need "$hk/out" "Ask the engineer which version comes next" "what pre-push says without a terminal"
: >"$hk/answers"
t_eq "$(hook_try dev "$hk/answers")" "1 2.0.0" "pre-push: no answer"
printf '2.0.0\nsoon\nv2.1.0\n' >"$hk/answers"
t_eq "$(hook_try dev "$hk/answers")" "1 2.1.0" "pre-push: asks until the answer is a version above the release"
t_eq "$(hook_try dev "$hk/none")" "0 2.1.0" "pre-push: the push after the answer"
t_eq "$(git -C "$hk/w" show HEAD:deploy/release.conf | paste -sd'|' -)" "# why|version=2.1.0|min_upgrade_from=" "pre-push changes only the version"
t_eq "$(git -C "$hk/r" log -1 --format=%s dev)" "build: v2.1.0 is in progress" "pre-push: what it committed"
rm -rf "$hk"
for v in 'branches: [dev, beta, main]' "github.ref_name == 'beta' && 'rc' || 'dev'"; do
    need .github/workflows/c.yml "$v" "what each branch publishes"
done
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
# the bundle (tools/dist.sh): the files install.sh knows, and from which version it can be installed over
ds=$together/dist
mkdir -p "$ds"/{src/tools,src/deploy,out}
cp install.sh LICENSE "$ds/src/"; cp tools/dist.sh tools/legacy-export.sh "$ds/src/tools/"; cp deploy/openfsd.service "$ds/src/deploy/"; cp -R deploy/dns "$ds/src/deploy/dns"
printf '#!/bin/sh\n' >"$ds/bin"; chmod +x "$ds/bin"
for v in '' v2.5.0; do
    sed "s/^min_upgrade_from=.*/min_upgrade_from=$v/" deploy/release.conf >"$ds/src/deploy/release.conf"
    rm -rf "$ds/out/openfsd"; sh "$ds/src/tools/dist.sh" "$ds/bin" v3.0.0 "$ds/b.tar.gz" >/dev/null && tar -xzf "$ds/b.tar.gz" -C "$ds/out" || fail "tools/dist.sh"
    t_eq "$(jq -r '"\(.version)|\(.min_upgrade_from)"' "$ds/out/openfsd/release.json" 2>/dev/null)" "v3.0.0|$v" "release.json in the bundle"
done
t_eq "$(ls "$ds/out/openfsd" | LC_ALL=C sort | paste -sd' ' -)" "$(sed -n 's/^# //p' tools/dist.sh | tr '\n' ' ' | sed 's/.*openfsd\/{\([^}]*\)}.*/\1/;s/,//g' | tr ' ' '\n' | LC_ALL=C sort | paste -sd' ' -)" "the files of the bundle, and what tools/dist.sh says of them"
rm -rf "$ds"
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
# what the server refuses is refused before it is written: each wrong value costs everyone a restart to find out
for kv in OPENFSD_SWEATBOX=maybe OPENFSD_SWEATBOX_MIN_RATING=0 OPENFSD_SWEATBOX_SESSIONS=65 OPENFSD_DEMO_PILOTS=5000 OPENFSD_DEMO_CENTER=Dublin OPENFSD_DEMO_CENTER=91,0 OPENFSD_P2P_RANGE_NM=abc OPENFSD_P2P_RANGE_NM=0.1 \
    OPENFSD_P2P_PEERS=17 OPENFSD_HTTP_ADDR=x:99999 OPENFSD_HTTP_ADDR=off OPENFSD_HTTP_ADDR=8000 OPENFSD_BACKUP_INTERVAL='5 potatoes' \
    OPENFSD_BACKUP_INTERVAL=30s OPENFSD_FSD_IDLE_TIMEOUT=2d OPENFSD_FLIGHT_PLAN_RELINK=off OPENFSD_V2_PUBLIC_HOST='http://x y/' \
    OPENFSD_V2_PUBLIC_HOST=fsd.example.org:6810 OPENFSD_V2_PUBLIC_HOST=10.0.0.300 OPENFSD_TRUSTED_PROXY=proxy OPENFSD_METAR_URL=https://x/ \
    OPENFSD_BACKUP_KEEP=0 $'OPENFSD_REGION=a\nb'; do
    validate "${kv%%=*}" "${kv#*=}" >/dev/null && fail "validate takes $kv"
done
for kv in OPENFSD_SWEATBOX=on OPENFSD_SWEATBOX_MIN_RATING=12 OPENFSD_SWEATBOX_MIN_RATING= OPENFSD_DEMO_PILOTS=1000 OPENFSD_DEMO_CENTER=53.42,-6.27 OPENFSD_P2P_RANGE_NM=0.5 OPENFSD_HTTP_ADDR=127.0.0.1:8000 'OPENFSD_HTTP_ADDR=[::1]:8000' \
    OPENFSD_BACKUP_INTERVAL=off OPENFSD_FSD_IDLE_TIMEOUT=90s OPENFSD_FLIGHT_PLAN_RELINK=2d OPENFSD_V2_PUBLIC_HOST=fsd.example.org \
    OPENFSD_V2_PUBLIC_HOST=2001:db8::1 OPENFSD_V2_PUBLIC_HOST=localhost OPENFSD_TRUSTED_PROXY=127.0.0.1 OPENFSD_V2_LISTEN=off \
    'OPENFSD_METAR_URL=https://x/{station}' OPENFSD_DEMO_PILOTS= OPENFSD_CLUSTER_SPARE_AFTER=off; do
    validate "${kv%%=*}" "${kv#*=}" >/dev/null || fail "validate refuses $kv: $(validate "${kv%%=*}" "${kv#*=}")"
done
# every setting has all its fields, and its default is a value it takes (or words for people, with a space in them)
while IFS= read -r l; do
    [ "$(tr -cd '|' <<<"$l" | wc -c | tr -d ' ')" = 5 ] || fail "the settings catalog: not six fields: $l"
    IFS='|' read -r k _ _ t h d <<<"$l"
    [ -n "$t" ] && [ -n "$h" ] || fail "the settings catalog: $k has no label or no help"
    case $d in *' '*) ;; *) validate "$k" "$d" >/dev/null || fail "the default of $k, $d, is not a value it takes" ;; esac
done < <(catalog)
t_eq "$(show_value OPENFSD_METRICS_TOKEN abc)" "$T_nodecmd_settings_hidden" "show_value of a secret"
t_eq "$(show_value OPENFSD_DB 'postgres://fsd:p@ss@db.example.org/fsd')" "postgres://fsd:$T_nodecmd_settings_hidden@db.example.org/fsd" "show_value of a database password"
t_eq "$(show_value OPENFSD_HTTP_ADDR 127.0.0.1:8000)" 127.0.0.1:8000 "show_value"

# ---- commands: updates -------------------------------------------------------------------
# shellcheck disable=SC2034,SC2030,SC2329 # used by the functions of install.sh
(
    top=$(mktemp -d)
    ARCH=x86_64 CONF=$top/conf SHARE=$top DATA=$top BIN=$top/bin SVC_USER=$(id -un) QUIET=1
    : >"$CONF"
    is() { [ "$1" = "$2" ] || echo "$3: got '$1', want '$2'"; }
    has() { case $1 in *"$2"*) ;; *) echo "$3: '$1' does not say '$2'" ;; esac; }
    as_root() { "$@"; }
    as_root_kv() { if [ "$1" = set ]; then kv_set "$2" "$3" "$4"; else kv_unset "$2" "$3"; fi; }
    ago() { jq -rn --argjson t $(($(now) - $1 * 3600)) '$t | todate'; }
    out() { # TAG,HOURS-AGO[,MIN]... : what GitHub has
        local r t h m
        REL_JSON_AT=''
        REL_JSON_CACHE=$(for r in "$@"; do
            IFS=, read -r t h m <<<"$r"
            jq -nc --arg t "$t" --arg p "$(ago "$h")" --arg m "${m:-none}" '{tag_name: $t, prerelease: ($t | test("-")), draft: false, published_at: $p,
                body: ("Install or update a Linux server:\n\n```bash\ncurl x\n```\n\n## New\n* **Faster** `set`, see [docs](https://x)\n\nmin_upgrade_from: " + $m),
                assets: [{name: "openfsd-linux-x86_64.tar.gz"}]}'
        done | jq -s -c .)
    }
    look() { rel_look "$@"; printf '%s|%s|%s' $? "$REL_TAG" "$REL_KIND"; }
    # what an update may move to, and which of the reasons it is when there is nothing
    out v2.1.0,100 v2.2.0,30
    is "$(look v2.1.0 stable 24)" "0|v2.2.0|new" "a newer release"
    is "$(look v2.2.0 stable 24)" "1||newest" "the newest release"
    is "$(look v2.3.0-dev.4 stable 24)" "1||ahead" "newer than the channel"
    is "$(look v2.1.0 stable 48)" "1||held" "a release that is too new"
    rel_look v2.2.0 stable; is "$REL_WHY" "$(tf T_release_newest v2.2.0)" "the sentence for the newest"
    rel_look v2.1.0 stable 48; t=$(jq '.[1].published_at | fromdateiso8601' <<<"$REL_JSON_CACHE"); is "$REL_WHY" "$(tf T_release_held v2.2.0 "$(when "$t")" 48 "$(when $((t + 48 * 3600)))")" "the sentence for a release that is too new"
    out v2.1.0,100 v2.2.0,30 v2.3.0,30,v2.2.0
    rel_look v2.1.0 stable; is "$REL_TAG" v2.2.0 "the step before the newest"; has "$REL_WHY" "$(tf T_release_after_another v2.3.0 v2.2.0)" "a release behind another"
    out v2.3.0,30,v2.2.0
    is "$(look v2.1.0 stable)" "1||first" "a release that needs another first"
    is "$(look v2.1.0-rc.1 stable)" "1||first" "a release that needs another first, from a candidate"
    out v2.2.0-rc.1,30
    is "$(look v2.1.0 stable)" "1||none" "nothing on the channel"
    is "$(look v2.1.0 beta)" "0|v2.2.0-rc.1|new" "a candidate on beta"
    out v2.1.0,100 v2.2.0,30
    kv_set "$CONF" BAD_VERSIONS v2.2.0
    is "$(look v2.1.0 stable)" "1||refused" "a release this server went back from"
    rel_look v2.1.0 stable; has "$REL_WHY" "$(tf T_release_refused v2.2.0 v2.2.0)" "how to install a refused release"
    is "$(rel_notes v2.2.0)" $'New\n- Faster set, see docs' "rel_notes"
    # GitHub does not answer: each time another sentence, and never "the newest"
    ask() { # CURL-STATUS HTTP BODY [HEADER]
        eval "rel_json() { printf '%s\n' '${4:-}' >\"\$1\"; printf '%s\n%s' '$3' '$2'; return $1; }"
        REL_JSON_CACHE=''
        rel_look v2.1.0 stable; is $? 2 "rel_look when GitHub answers $1 $2"
        is "$REL_TAG" "" "a release from nowhere"
        is "$REL_WHY" "$REL_ERR" "what it says without an answer"
    }
    ask 7 000 ''; has "$REL_WHY" "$(tf T_release_no_connection 7)" "no connection"
    ask 6 000 ''; has "$REL_WHY" "$T_release_no_dns" "no DNS"
    t=$(($(now) + 600)); ask 0 403 '{}' "x-ratelimit-reset: $t"; is "$REL_KIND" limit "too many questions"; has "$REL_WHY" "$(tf T_release_limit_until "$(when "$t")")" "when to ask again"
    ask 0 502 oops; has "$REL_WHY" "$(tf T_release_github_down 502)" "a problem at GitHub"
    ask 0 200 '<html>'; has "$REL_WHY" "$T_release_no_list" "an answer that is no list"
    REL_JSON_CACHE='' && rel_json() { printf '[]\n200'; } && rel_ask && is "$REL_JSON_CACHE" "[]" "an answer"
    # what is remembered of it, and that a failed look leaves what was known
    bin_version() { echo v2.1.0; }
    kv_unset "$CONF" BAD_VERSIONS; echo v2.2.0 >"$(notice_file)"
    ask 7 000 ''; update_look; is "$(cat "$(notice_file)")" v2.2.0 "the notice while GitHub does not answer"
    is "$(conf_or LAST_CHECK none)|$(conf_or UPDATE_KIND "")" "none|offline" "a look without an answer is no look"
    out v2.1.0,100; update_look; [ ! -f "$(notice_file)" ] || echo "a notice stays when there is nothing newer"
    has "$(conf_or UPDATE_STATUS "")" "$(tf T_release_newest v2.1.0)" "UPDATE_STATUS"
    # the settings: what the commands refuse, and what counts when an older version stored something else
    for v in any 02-05 2-5 22-04 0-24 00-24 23-0; do v_window "$v" >/dev/null || echo "v_window refuses $v"; done
    for v in "" night 25-99 02:00-05:00 5 5-5 02-25 24-02; do v_window "$v" >/dev/null && echo "v_window takes '$v'"; done
    for v in "" abc -1 1.5 721; do v_soak "$v" >/dev/null && echo "v_soak takes '$v'"; done
    v_soak 0 && v_soak 024 && v_stagger 30 || echo "v_soak or v_stagger refuses a number"
    kv_set "$CONF" WINDOW night; kv_set "$CONF" SOAK_HOURS 08
    update_settings; is "$U_WINDOW|$U_SOAK|$U_STAGGER|$U_CHANNEL" "any|8|30|stable" "settings nobody can understand"; has "$U_NOTE" '"night"' "the note about them"
    is "$(for h in 21 22 03 04 09; do in_window $h 22-04 && printf '%s ' $h; done)" "22 03 " "in_window over midnight"
    # the automatic run: each reason to wait is written down, and nothing is installed
    installed() { :; }; update_lock() { :; }; health() { [ -z "$HEALTH" ]; }; in_cluster() { return 1; }; fleet_order_index() { echo "$TURN"; }
    update_to() { echo "installs $1"; }
    auto() { cmd_auto_update 2>/dev/null; conf_or UPDATE_STATUS ""; }
    kv_unset "$CONF" WINDOW; kv_set "$CONF" SOAK_HOURS 24; HEALTH='' TURN=0
    out v2.2.0,30; has "$(auto)" "installs v2.2.0" "auto-update"
    TURN=20; has "$(auto)" "$(tf T_update_held_turn v2.2.0 @ | cut -d@ -f1)" "auto-update, another server first"
    TURN=0 HEALTH="database full"; has "$(auto)" "$(tf T_update_held_problem v2.2.0 "database full")" "auto-update with a problem"
    HEALTH=''; kv_set "$CONF" SOAK_HOURS 48; t=$(jq '.[0].published_at | fromdateiso8601' <<<"$REL_JSON_CACHE"); has "$(auto)" "$(tf T_release_held v2.2.0 "$(when "$t")" 48 "$(when $((t + 48 * 3600)))")" "auto-update, too new"
    kv_set "$CONF" AUTO_UPDATE off; is "$(auto)" "$(tf T_update_is_out v2.2.0)" "auto-update turned off"
    # going back marks the version, so that the next hour does not bring it again; asked for by name it is wanted again
    svc() { :; }; wait_healthy() { return "$WH"; }; pre_update_restore() { return 1; }; pre_update_backup() { :; }; ctl_install_file() { :; }
    bin_version() { cat "${1:-$BIN}"; }
    echo v2.2.0 >"$BIN"; echo v2.1.0 >"$top/openfsd.prev"; echo v2.1.0 >"$top/openfsd.prev.version"; chmod +x "$top/openfsd.prev" "$BIN"
    WH=0; rollback_binary; is "$(cat "$BIN")|$(conf_or BAD_VERSIONS "")" "v2.1.0|v2.2.0" "a rollback"
    rollback_binary; is "$(cat "$BIN")|$(conf_or BAD_VERSIONS "")" "v2.2.0|" "a rollback of the rollback"
    echo v2.1.0 >"$BIN"
    bundle_unpack() { mkdir -p "$top/u/openfsd"; echo v2.2.0 >"$top/u/openfsd/openfsd"; echo "$top/u/openfsd"; }
    bundle_install() { cp "$BIN" "$top/openfsd.prev"; echo v2.1.0 >"$top/openfsd.prev.version"; echo v2.2.0 >"$BIN"; }
    WH=1; wait_healthy() { HEALTH="it does not start"; return "$WH"; }
    update_apply x && echo "an update that does not start is called good"
    has "$(conf_or UPDATE_KIND "")|$(upd_undone)" "undone|$(tf T_update_undone v2.2.0 @ @ | cut -d@ -f1)" "an update that was undone"
    is "$(conf_or BAD_VERSIONS "")|$(cat "$BIN")" "v2.2.0|v2.1.0" "the version of an update that was undone"
    WH=0; update_apply x || echo "an update fails"
    is "$(conf_or BAD_VERSIONS "")|$(upd_undone)|$(cat "$BIN")" "||v2.2.0" "a good update after one that was undone"
    # an update that undoes itself leaves the way back as it was, not one to the version that just failed
    wait_healthy() { HEALTH=''; [ "$(cat "$BIN")" != "$BROKEN" ] || HEALTH="it does not start"; [ -z "$HEALTH" ]; }
    health() { wait_healthy; }
    BROKEN=v2.2.0; echo v2.1.0 >"$BIN"
    for v in "" v2.0.0; do
        rm -f "$top"/openfsd.prev*
        [ -z "$v" ] || { echo $v >"$top/openfsd.prev"; echo $v >"$top/openfsd.prev.version"; chmod +x "$top/openfsd.prev"; }
        update_apply x && echo "an update to a broken version is called good"
        is "$(cat "$BIN")|$(cat "$top/openfsd.prev" "$top/openfsd.prev.version" 2>/dev/null | paste -sd, -)" "v2.1.0|$v${v:+,$v}" "the way back after an update that was undone"
    done
    # and a rollback to a version that does not work ends where it began
    BROKEN=v2.0.0; rollback_try && echo "a rollback to a broken version is called good"
    is "$(cat "$BIN")|$(conf_or BAD_VERSIONS "" | tr ',' '\n' | grep -c v2.1.0)" "v2.1.0|0" "a rollback that does not work"
    BROKEN=none; rollback_try || echo "a rollback fails"
    is "$(cat "$BIN")" v2.0.0 "a rollback that works"
    rm -rf "$top"
    exit 0
) >"$together/updates" 2>&1 || fail "the tests of the updates did not run to their end"
while IFS= read -r l; do fail "updates: $l"; done <"$together/updates"

# ---- commands: help, options, arguments -----------------------------------------------------
# shellcheck disable=SC2034,SC2030,SC2031,SC2329 # used by the functions of install.sh
(
    c_of() { # COMMAND: the functions that read its options
        case $1 in
        auto-update) echo cmd_auto_update_config ;;
        fleet) echo cmd_fleet cmd_fleet_add cmd_fleet_group cmd_fleet_set cmd_fleet_edit cmd_fleet_update ;;
        restore) echo main ;;
        status | logs | settings | get | set | unset | restart | update | rollback | backup | bundle | install | uninstall | migrate-legacy | legacy-rollback) echo "cmd_${1//-/_}" ;;
        esac
    }
    taken() { # FUNCTION...: the options in the patterns of its case lines
        declare -f "$@" | sed -n 's/^ *\(-[^)]*\))$/\1/p; s/^ *\([a-z*]*:-[^)]*\))$/\1/p' | tr '|' '\n' | sed 's/^ *[a-z*]*://' | tr -d ' ' | grep -E '^--?[a-z][a-z-]*$'
        # and those that are compared
        declare -f "$@" | grep -oE '!?= --?[a-z][a-z-]*' | sed 's/.*= //'
    }
    # what a command takes and its help does not say, on purpose
    silent=" -y set:--no-wait install:--from-source install:--location install:--no-console fleet:-y fleet:--version "
    labels=$(declare -f main | sed -n '/^    case \$cmd in *$/,/^    esac/s/^        \([a-z][a-z |-]*\))$/\1/p' | tr '|' '\n' | tr -d ' ' | grep '^[a-z]' | sort -u)
    # for managers and for the timer, not for people
    inner=" facts perf-feed cluster-key list-add list-del stop-disable firewall-allow cluster-caught-up fleet-receive group-off group-on auto-update-config help "
    [ "$(wc -l <<<"$labels")" -gt 30 ] || echo "the commands in main are not found any more"
    for c in $labels; do
        case $inner in *" $c "*) continue ;; esac
        cli_help "$c" >/dev/null || echo "no help for the command $c"
        grep -qw -- "$c" <<<"$(usage)" || echo "openfsdctl help does not name $c"
        grep -qE "openfsdctl .*\b$c\b" docs/install.md || echo "docs/install.md does not name $c"
    done
    comp=$(cmd_completion bash)
    bash -n <<<"$comp" || echo "the completion does not parse"
    eval "$comp"
    tab() { COMP_WORDS=(openfsdctl "$@") COMP_CWORD=$# COMPREPLY=(); _openfsdctl 2>/dev/null; printf '%s ' "${COMPREPLY[@]}"; }
    for c in $(cli_commands); do
        grep -qx -- "$c" <<<"$labels" || echo "help for $c, which is no command"
        case " $(tab "")" in *" $c "*) ;; *) echo "completion does not know $c" ;; esac
        [ "$(cli_help "$c" | awk 'length > 80' | wc -l)" -eq 0 ] || echo "the help of $c is wider than 80 columns"
        [ "$(cli_help "$c" | wc -l)" -le 28 ] || echo "the help of $c is longer than a screen"
        f=$(c_of "$c")
        # shellcheck disable=SC2086
        has=" $([ -z "$f" ] || taken $f | sort -u | tr '\n' ' ')"
        for o in $(cli_options "$c"); do
            case $has in *" $o "*) ;; *) [ "$c:$o" = restore:--yes ] || echo "the help of $c has $o, which it does not take" ;; esac
            case " $(tab "$c" x -)" in *" $o "*) ;; *) echo "completion does not know $c $o" ;; esac
        done
        [ "$f" = main ] && continue
        for o in $has; do
            case $silent in *" $o "* | *" $c:$o "*) continue ;; esac
            grep -qx -- "$o" < <(cli_options "$c") || echo "$c takes $o, and its help does not say so"
        done
    done
    got=$(OUT_W=40 C_0='' st_row Undone "openfsd v2.1.0 was installed and taken back")
    [ "$got" = "  Undone     openfsd v2.1.0 was"$'\n'"             installed and taken back" ] || echo "a long row of status: $got"
    [ "$(usage | wc -l)" -le 23 ] || echo "openfsdctl help does not fit 80x24"
    for w in $(cli_words fleet); do
        grep -qE "^ *(.*\| )?$w( \|.*)?\)" < <(declare -f cmd_fleet) || echo "the help of fleet has $w, which it does not take"
        case " $(tab fleet "")" in *" $w "*) ;; *) echo "completion does not know fleet $w" ;; esac
    done
    case "$(tab set demo_p)|$(tab update --channel "")|$(tab auto-update --channel b)|$(tab fleet add x --role w)" in
    "demo_pilots= |"*"|beta |witness ") ;;
    *) echo "completion of values" ;;
    esac
    exit 0
) >"$together/help" 2>&1 || fail "the tests of the help did not run to their end"
while IFS= read -r l; do fail "commands: $l"; done <"$together/help"
# wrong arguments: refused with status 2, a sentence and nothing done; and never an endless loop
# shellcheck disable=SC2034,SC2030,SC2031,SC2329
(
    top=$(mktemp -d)
    CONF=$top/conf ENVF=$top/env FLEET=$top/fleet RUN=$top HAS_SYSTEMD=0
    bad() { # WANT COMMAND...
        local want=$1 out rc
        shift
        out=$(CLI_CMD=fleet; ulimit -t 5; ("$@") 2>&1 </dev/null) # five seconds of work: an endless loop fails too
        rc=$?
        case $rc:$out in 0:*) echo "$*: taken" ;; *"$want"*) ;; *) echo "$*: '$out' does not say '$want'" ;; esac
        [ $rc = "${RC:-2}" ] || echo "$*: status $rc, not ${RC:-2}"
    }
    for f in fleet_add fleet_make_group fleet_remove_node fleet_update fleet_restart fleet_set_all fleet_ensure_self ssh_to svc cfg_begin cfg_set cfg_unset cfg_commit as_root log_start; do eval "$f() { echo \"DID $f \$*\"; }"; done
    run_dir() { :; }
    fleet_refresh() { :; }
    for o in --name --role --host --region --cluster-addr; do bad "$(tf T_nodecmd_needs_value $o)" cmd_fleet add root@h $o; bad "$(tf T_nodecmd_needs_value $o)" cmd_fleet add root@h $o --name; done
    bad "$(tf T_nodecmd_needs_value --id)" cmd_fleet make-group --id
    bad "$(tf T_nodecmd_needs_value --addr)" cmd_fleet make-group --id x --addr
    bad "$(tf T_cli_group_bad_address 10.0.0.2 "10.0.0.5:$CLUSTER_PORT")" cmd_fleet make-group --id x --addr 10.0.0.1:7100 s2 n2 10.0.0.2 h2 s3 n3 10.0.0.3:7100 h3
    bad "$T_cli_fleet_which_ssh" cmd_fleet add
    bad "$T_cli_add_bad_role" cmd_fleet add root@h --role boss
    RC=1 bad "$T_cli_add_no_group" cmd_fleet add root@h --role voter
    bad "$(tf T_cli_add_no_cluster_addr --cluster-addr edge)" cmd_fleet add root@h --cluster-addr 10.0.0.2:7100
    bad "$(tf T_cli_unknown_option --rolle)" cmd_fleet add root@h --rolle edge
    bad "$(tf T_cli_did_you_mean "openfsdctl fleet restart")" cmd_fleet restrat
    RC=1 bad "$T_cli_fleet_no_network" cmd_fleet restart # not a server, and it knows none
    printf 'node\tdub\troot@h\tcore\th\n' >"$FLEET"
    bad "$(tf T_cli_fleet_unknown dubb dub)" cmd_fleet remove dubb
    bad "$T_cli_fleet_which" cmd_fleet remove
    bad "$(tf T_cli_unknown_option --now)" cmd_fleet restart --now
    bad "$(tf T_cli_set_no_value OPENFSD_P2P)" cmd_fleet set OPENFSD_P2P
    bad "$(tf T_cli_set_expected OPENFSD_P2P_RANGE_NM "$(validate OPENFSD_P2P_RANGE_NM far)")" cmd_fleet set p2p=off p2p_range_nm=far
    t_is() { [ "$1" = "$2" ] || echo "$3: got '$1', want '$2'"; }
    t_is "$(cmd_fleet set p2p_range_nm=5 p2p=off)" "DID fleet_set_all OPENFSD_P2P_RANGE_NM=5 OPENFSD_P2P=off" "fleet set with two settings"
    bad "$(tf T_cli_update_unknown v2.x)" cmd_fleet update 2.x
    bad "$(tf T_cli_set_one_server V2_PUBLIC_HOST OPENFSD_V2_PUBLIC_HOST=x.example.org)" cmd_fleet set v2_public_host=x.example.org
    bad "$(tf T_cli_set_one_server DEMO_PILOTS OPENFSD_DEMO_PILOTS=5)" cmd_fleet set demo_pilots=5
    bad "$(tf T_cli_set_demo_where dub core "")" cmd_fleet set demo_pilots=5 dub
    t_is "$(cmd_fleet set demo_pilots=0 dub)" "DID fleet_set_all OPENFSD_DEMO_PILOTS=0" "no demo traffic on one server"
    bad "$(tf T_cli_set_one_server SWEATBOX OPENFSD_SWEATBOX=on)" cmd_fleet set sweatbox=on
    bad "$(tf T_cli_set_sweatbox_where dub core "")" cmd_fleet set sweatbox=on dub
    t_is "$(cmd_fleet set sweatbox=off dub)" "DID fleet_set_all OPENFSD_SWEATBOX=off" "no sweatbox on one server"
    fleet_has_cluster() { :; }; target_look() { :; }
    vets=''; fleet_vet() { VET_NO='' VET_ASK=$vets; }
    t_is "$(cmd_fleet add root@h2 --name b --role voter --cluster-addr 10.0.0.2:7100 --host h2 2>/dev/null | grep fleet_add)" "DID fleet_add root@h2 b voter h2  10.0.0.2:7100" "fleet add"
    vets="openfsd runs there."; RC=1 bad "$T_cli_add_replace" cmd_fleet add root@h2 --name b --yes --host h2
    got=$(cmd_fleet); t_is "${got%%$'\n'*}" "$(tf T_help_usage "openfsdctl fleet COMMAND")" "fleet alone"
    case $(cmd_set p2p=off --no-restart 2>&1; ENVF=$top/e2; echo 'OPENFSD_P2P=off' >"$ENVF"; cmd_unset p2p --no-restart 2>&1) in *"$T_common_applies_later"*"$(tf T_nodecmd_set_unset_done OPENFSD_P2P)"*"$T_common_applies_later"*) ;; *) echo "set or unset --no-restart says nothing" ;; esac
    CLI_CMD=set
    bad "$T_validate_website_needed" cmd_set OPENFSD_HTTP_ADDR=
    bad "$(tf T_validate_whole_number_range 0 1000)" cmd_set demo_pilots=5000
    bad "$(tf T_validate_whole_number_range 0 1000)" cmd_set p2p=off demo_pilots=5000
    bad "$(tf T_nodecmd_no_setting_nearest demo demo_pilots)" cmd_get demo
    bad "$(tf T_nodecmd_no_setting_nearest demo demo_pilots)" cmd_set demo=1
    bad "$(tf T_nodecmd_no_setting_nearest demo demo_pilots)" cmd_unset demo
    bad "$(tf T_nodecmd_settings_none xyzzy)" cmd_settings xyzzy
    # every group of the catalog is shown, there and in the console
    got=$(ui_glyphs; NO_COLOR=1 ui_colors; cmd_settings | sed -n 's/^  \([a-z0-9_]*\) .*/\1/p' | sort); want=$(catalog | sed 's/^OPENFSD_//;s/|.*//' | tr 'A-Z' 'a-z' | sort)
    [ "$got" = "$want" ] || echo "openfsdctl settings and the catalog differ in: $(comm -3 <(echo "$got") <(echo "$want") | tr -d '\t' | paste -sd' ' -)"
    for g in $(catalog | cut -d'|' -f2 | grep -vx -- - | sort -u); do [[ " ${CAT_GROUPS[*]%%|*} " = *" $g "* ]] || echo "the console does not show the group $g"; done
    bad "$T_nodecmd_backup_one_file" cmd_backup a b
    bad "$(tf T_nodecmd_unknown_argument --jsn)" cmd_status --jsn
    bad "$(tf T_nodecmd_unknown_argument x)" cmd_status --json x
    bad "$(tf T_cli_unknown_argument x)" cmd_legacy_rollback --yes x
    bad "$T_cli_move_one" cmd_migrate_legacy a b
    [ ! -s "$ENVF" ] || echo "a refused setting was written"
    case $(cmd_set OPENFSD_CLUSTER_ID=x 2>&1)$(OPENFSD_CTL_CALLER=1 cmd_set OPENFSD_CLUSTER_ID=y 2>&1 | grep -cF -- "$(tf T_nodecmd_set_managed OPENFSD_CLUSTER_ID)") in *"$(tf T_nodecmd_set_managed OPENFSD_CLUSTER_ID)"*0) ;; *) echo "no warning about a setting of openfsdctl's own" ;; esac
    printf 'OPENFSD_HTTP_ADDR=\n' >"$ENVF"; health && echo "healthy without a way to see it"
    case $HEALTH in "$T_service_no_website") ;; *) echo "a server without a website: $HEALTH" ;; esac
    for o in --bundle --version --host --domain --channel --migrate; do bad "$(tf T_nodecmd_needs_value $o)" cmd_install --yes $o; done
    # without openfsd on this machine: one sentence, whatever the command
    BIN=$top/none
    cli_elevate() { :; }
    ctl_consts() { :; }
    : >"$FLEET" # it manages no other servers either
    for c in link key get set unset start stop restart logs health backup backups restore update rollback auto-update firewall bundle cluster settings version console setup; do
        RC=1 bad "$T_cli_install_first" main "$c"
    done
    bad "$(tf T_cli_did_you_mean "openfsdctl status")" main statsu
    bad "$(tf T_cli_did_you_mean "openfsdctl help status")" main help statsu
    rm -rf "$top"
    exit 0
) >"$together/arguments" 2>&1 || fail "the tests of the arguments did not run to their end"
while IFS= read -r l; do fail "arguments: $l"; done <"$together/arguments"
# ---- commands: settings that are put back, who may look, the log, passwords ------------------
# shellcheck disable=SC2034,SC2030,SC2031,SC2329
(
    d=$(mktemp -d)
    ETC=$d/etc ENVF=$d/etc/openfsd.env CONF=$d/conf RUN=$d DATA=$d HAS_SYSTEMD=0 SVC_USER=$(id -un) BIN=true OS=Linux OS_NAME=x ARCH=x86_64
    H=$ETC/history QUIET=0 LOGF=/dev/null ARGS=$d/args DID=$d/did
    mkdir -p "$H"
    is() { [ "$1" = "$2" ] || echo "$3: got '$1', want '$2'"; }
    has() { [[ $1 == *"$2"* ]] || echo "$3: '$2' is not in '$1'"; }
    hasnt() { [[ $1 != *"$2"* ]] || echo "$3: '$2' is in '$1'"; }
    as_root() { printf '%s\n' "$*" >>"$ARGS"; "$@"; }
    root_fn() { "$@"; }
    svc() { echo "svc $*" >>"$DID"; }
    wait_healthy() { HEALTH="refused"; ! grep -q BAD "$ENVF"; }
    did() { cat "$DID" 2>/dev/null; rm -f "$DID"; }
    env1() { grep '^OPENFSD_NAME_X=' "$ENVF" | cut -d= -f2; }
    setting() { REPLY=$1; }
    validate() { :; }

    # a bad value is taken back, also when the file has an old date and the history is full of newer ones
    for i in {10..45}; do echo "OPENFSD_NAME_X=old$i" >"$H/openfsd.env.202512$((i % 20 + 10))-1000$i.1"; done
    oldest=$(ls "$H"/* | sort | head -n1)
    echo 'OPENFSD_NAME_X=good' >"$ENVF"
    touch -t 202001010000 "$ENVF"
    said=$(cmd_set OPENFSD_NAME_X=BAD 2>&1); is $? 1 "status of a setting that was taken back"
    has "$said" "$(tf T_service_undone refused)" "a setting that was taken back"
    is "$(env1)" good "the settings after a bad value"
    is "$(ls "$H" | wc -l | tr -d ' ')" 30 "files in the history"
    [ ! -e "$oldest" ] || echo "the oldest of the history is still there"
    # going back to the oldest entry of a full history
    oldest=$(ls "$H"/* | sort | head -n1) was=$(cut -d= -f2 "$oldest")
    sh_restore_env "$oldest" >/dev/null 2>&1 || echo "the oldest entry of the history cannot be put back"
    is "$(env1)" "$was" "the settings after going back to the oldest entry"
    # what cannot be kept or written changes nothing, and nothing is restarted
    echo 'OPENFSD_NAME_X=good' >"$ENVF"; did >/dev/null
    said=$(put_file() { return 1; }; cmd_set OPENFSD_NAME_X=new 2>&1); is $? 1 "status without a copy of the settings"
    has "$said" "$(tf T_service_no_copy "$ETC/history")" "no copy of the settings"; is "$(env1)$(did)" good "the settings without a copy"
    said=$(kv_set() { [ "$2" != OPENFSD_Y ] && echo "$2=$3" >"$1"; }; cmd_set OPENFSD_NAME_X=new OPENFSD_Y=2 2>&1); is $? 1 "status when a value cannot be written"
    has "$said" "$T_service_not_written" "a value that cannot be written"; hasnt "$said" "set OPENFSD" "a value that cannot be written"
    is "$(env1)$(did)" good "the settings when the second value cannot be written"
    said=$(kv_unset() { return 1; }; cmd_unset OPENFSD_NAME_X 2>&1); is $? 1 "status of unset when nothing can be written"; is "$(env1)$(did)" good "unset when nothing can be written"

    # a password is no argument of a process: everyone on the machine can read those
    jq() { printf 'jq %s\n' "$*" >>"$ARGS"; command jq "$@"; }
    api_raw() { API_BODY=$3; echo "$3" >"$d/body"; return 1; }
    api() { api_raw "$@"; }
    : >"$ARGS"
    api_login 7 'hunter2"\ü' >/dev/null 2>&1; is "$(cat "$d/body")" '{"cid":7,"password":"hunter2\"\\ü","remember_me":true}' "what a sign-in sends"
    user_patch 7 password "$(json_str hunter2)" >/dev/null; is "$(cat "$d/body")" '{"cid":7,"password":"hunter2"}' "what a new password sends"
    user_patch 7 network_rating 5 >/dev/null; is "$(cat "$d/body")" '{"cid":7,"network_rating":5}' "what a new rating sends"
    (   id() { if [ "$1" = -u ]; then echo 1000; else command id "$@"; fi; }
        eval "$(OPENFSDCTL_SOURCE_ONLY=1; . "./$S"; declare -f root_fn)"
        as_root() { printf '%s\n' "$*" >>"$ARGS"; }
        cfg_set OPENFSD_DB pg:password=hunter2) >/dev/null 2>&1
    [ -s "$ARGS" ] || echo "the arguments of processes are not seen any more"
    hasnt "$(cat "$ARGS")" hunter2 "the arguments of processes"
    unset -f jq
    grep -nE -- '--(arg|argjson) [a-z]+ "\$(p|pw|W_ADMIN_PW|API_[A-Z]*)"' "$S" | grep -vE 'site_save|key_value_pairs|key:\$k'
    # and nobody reads it on the screen, however the address is written
    cat_load
    for v in 'pg:host=h user=u password=hunter2' 'pg:password=hunter2 host=h' "pg:host=h password = 'hunter2 \\' hunter2' user=u" 'postgres://h/db?user=u&password=hunter2' \
        'postgres://h/db?password=hunter2@x&user=u' 'postgresql://u:hunter2@h/db' 'pg:postgres://u:hunter2@x/hunter2@h/db' 'postgres://u:hunter2@h/db?sslpassword=hunter2'; do
        R=$(show_value OPENFSD_DB "$v"); hasnt "$R" hunter2 "a password"; has "$R" "$T_nodecmd_settings_hidden" "a password"; [[ $R =~ (^|[:@=/])h([[:space:]/]|$) ]] || echo "the host is hidden too: $R"
        set_ OPENFSD_DB "$v" 1; is "$R" "$(show_value OPENFSD_DB "$v")" "the console hides what the command line hides"
    done
    for v in 'pg:host=h user=u dbname=password' 'postgres://u@h/db' '0.0.0.0:6810' '/var/lib/openfsd/openfsd.db' 'https://example.org/metar/{station}'; do is "$(show_value OPENFSD_DB "$v")" "$v" "a value without a password"; done

    # the server's own log file: the command shows it, and the reason of a failed start is found next to systemd's lines
    printf 'OPENFSD_LOG_FILE=%s\n' "$d/log" >"$ENVF"
    printf '%s\n' '2026-12-25T10:00:00Z INFO  openfsd v2 starting' '2026-12-25T10:00:01Z INFO  ready' '2026-12-25T11:00:00Z INFO  openfsd v2 starting' '2026-12-25T11:00:01Z ERROR http: cannot listen on :8000' >"$d/log"
    journalctl() { printf '%s\n' '-- Boot 1 --' '2026-12-25T09:00:00+0000 host openfsd[1]: 2026-12-25T09:00:00Z ERROR from before the log file' '2026-12-25T10:00:01+0000 host systemd[1]: Started openfsd.service - openfsd.' '2026-12-25T11:00:01+0000 host systemd[1]: Failed to start openfsd.service - openfsd.'; }
    HAS_SYSTEMD=1
    said=$(cmd_logs -n 2 2>&1); has "$said" "cannot listen on :8000" "logs with a log file"; hasnt "$said" "INFO  ready" "logs -n 2 with a log file"
    has "$(srv_why_; echo "$R")" "cannot listen on :8000" "why the server does not start, with a log file"
    : >"$ENVF"; has "$(cmd_logs)" "Started openfsd.service" "logs without a log file"
    journalctl() { printf '%s\n' 'Started openfsd.service - openfsd.' 'openfsd: cannot open log file /nope/log'; }
    is "$(srv_why_; echo "$R")" "cannot open log file /nope/log" "why the server does not start, without its log file"

    # the timer's service updates; anybody else sees the settings
    OWN_CGROUP=$d/cgroup
    turn() { (cli_elevate() { :; }; ctl_consts() { :; }; installed() { :; }; cmd_auto_update() { echo updates; }; cmd_auto_update_config() { echo "settings $*"; }; main auto-update "$@"); }
    echo '0::/system.slice/openfsd-update.service' >"$OWN_CGROUP"; is "$(turn)" updates "auto-update by the timer"
    is "$(turn off)" "settings off" "auto-update with arguments"
    echo '0::/user.slice/user-0.slice/session-4.scope' >"$OWN_CGROUP"; is "$(INVOCATION_ID=1 turn)" "settings " "auto-update over SSH"
    is "${UPD_SERVICE##*/}" openfsd-update.service "the timer's service, which by_timer looks for"

    # status --json has the exit status of status
    for i in 'installed=1 healthy=1 0' 'installed=1 healthy=0 3' 'installed=0 x=1 3'; do
        # shellcheck disable=SC2086
        set -- $i
        said=$(eval "cmd_facts() { printf '%s\\n' $1 $2; }"; cmd_status --json); is $? "$3" "status --json with $1 $2"; jq -e . >/dev/null 2>&1 <<<"$said" || echo "status --json is no JSON: $said"
    done

    # an ordinary user, for whom sudo does nothing (monitoring): what everyone can see
    (
        eval "$(OPENFSDCTL_SOURCE_ONLY=1; . "./$S"; declare -f as_root)"
        id() { if [ "$1" = -u ]; then echo 1000; else command id "$@"; fi; }
        installed() { :; }
        for i in health status facts link key; do is "$(cli_elevate $i 2>&1 && echo "goes on")" "goes on" "$i without root"; done
        has "$(cli_elevate set p2p=off 2>&1)" "$(tf T_nodecmd_needs_root "set p2p=off")" "set without root"
        cli_elevate facts
        is "$(as_root echo seen 2>&1)" seen "looking without root"
        said=$(cmd_facts 2>&1); has "$said" "healthy=" "facts without root"; has "$said" "version=" "facts without root"
        for i in role fsd_legacy auto_update cluster_id fleet_serial fleet_sum v2_key; do hasnt $'\n'"$said" $'\n'"$i=" "facts without root guess"; done
    ) 2>&1

    # a list for programs: three columns, as managers and scripts read it
    backup_list() { printf '1766679844\t2048\t/b/x.db\tby hand\n'; }
    date() { echo then; }
    is "$(cmd_backups | awk -F'\t' '{print NF, $3}')" "3 /b/x.db" "backups in a pipe"
    rm -rf "$d"
    exit 0
) >"$together/settings" 2>&1 || fail "the tests of the settings did not run to their end"
while IFS= read -r l; do fail "commands: $l"; done <"$together/settings"
# what the server refuses is not written: src/app/metar.c, src/app/winds.c, src/fsd/tiers.c, split_addrs in src/main.c
takes() { # KEY no|ok VALUE...
    local k=$1 want=$2 v got
    for v in "${@:3}"; do validate "$k" "$v" >/dev/null && got=ok || got=no; [ $got = "$want" ] || fail "validate $k=$v: $got"; done
}
takes OPENFSD_METAR_URL ok off 'https://example.org/{station}' 'http://h:8080/a?ids={station}&f=raw'
takes OPENFSD_WINDS_URL ok off 'https://example.org/gfs.{date}/{hour}/f{step}' 'http://h:8080/a?run={date}{hour}&f={step}'
takes OPENFSD_WINDS_URL no 'https://h/{date}{hour}' 'https://{date}.h/{hour}{step}' 'https://u:p@h/{date}{hour}{step}' 'ftp://h/{date}{hour}{step}' 'https:///{date}{hour}{step}' 'https://h/{date}{hour}{step} x' "https://h/{date}{hour}{step}/$(printf 'x%.0s' {1..500})"
takes OPENFSD_AIRPORTS ok ask accept-gpl-2.0 off
takes OPENFSD_AIRPORTS no on yes accept gpl-2.0
takes OPENFSD_DNS ok off route53 /usr/local/bin/my-dns
takes OPENFSD_DNS no on / route54 dns/route53 ./x 'C:\\x'
takes OPENFSD_DNS_TTL ok 1 30s 5m 1d
takes OPENFSD_DNS_TTL no off 0 2d x
takes OPENFSD_ROUTE53_ZONE ok Z0123456789ABCDEFGHIJ /hostedzone/Z01
takes OPENFSD_ROUTE53_ZONE no example.org z01 'Z 1'
takes OPENFSD_AIRPORTS_URL ok 'https://example.org/airports-1.bin' 'http://127.0.0.1:8080/a.bin' 'http://localhost/a.bin' 'http://[::1]:8080/a.bin'
takes OPENFSD_AIRPORTS_URL no off 'http://example.org/a.bin' 'ftp://h/a.bin' 'https:///a.bin' 'https://h' 'https://u:p@h/a.bin' 'http://localhost.example.org/a' 'https://h/a b' "https://h/$(printf 'x%.0s' {1..510})"
takes OPENFSD_METAR_URL no 'https://h/{station}/{station}' 'https://{station}.h/x' 'https://{station}/{station}' 'https://u:p@h/{station}' 'https://h/' 'ftp://h/{station}' 'https:///{station}' 'https://h/{station} x' "https://h/{station}/$(printf 'x%.0s' {1..500})"
takes OPENFSD_FSD_TIERS ok off on 0 default '*:400' '5:400,15.5:1200,*:2400' '1:1,2:2,3:3,4:4,5:5,6:6,7:7,*:8'
takes OPENFSD_FSD_TIERS no bogus 5:400 '5:400,*:300' '5:400,5:500,*:600' '*:400,5:500' '*:60001' '1001:1,*:2' '0:1,*:2' '5:400,,*:500' '*:400,' '1:1,2:2,3:3,4:4,5:5,6:6,7:7,8:8,*:9'
takes OPENFSD_FSD_LEGACY ok off 127.0.0.1:6809 '1.1.1.1:1, 1.1.1.1:2' 1.1.1.1:{1,2},1.1.1.1:3
takes OPENFSD_FSD_LEGACY no 6809 '1.1.1.1:1 1.1.1.1:2' "$(printf '1.1.1.1:%s,' {1..8})1.1.1.1:9"
# a shell that cannot read the file says so; a download cut short runs nothing, wherever the cut is
if [ "$(/bin/bash -c 'echo ${BASH_VERSINFO[0]}')" = 3 ]; then
    case $(/bin/bash <"$S" 2>&1) in "openfsdctl needs bash 4.2 or newer; this is bash 3."*"brew install bash"*) ;; *) fail "bash 3.2 does not say that it is too old" ;; esac
fi
for sh in dash zsh; do have $sh && case $($sh "$S" 2>&1) in *"needs bash 4.2 or newer; this is another shell"*) ;; *) fail "$sh does not say that it needs bash" ;; esac; done
OPENFSDCTL_SOURCE_ONLY=1 bash --posix "$S" </dev/null || fail "bash started as sh cannot read it"
size=$(wc -c <"$S")
for n in 900 1500 2600 $((size / 3)) $((size / 2)) $((size - 400)) $((size - 40)); do
    got=$(head -c "$n" "$S" | HOME=/nonexistent bash 2>/dev/null)
    [ -z "$got" ] || fail "a download cut short after $n bytes runs something: $got"
done

# ---- the screens, with keys from a list instead of a terminal -----------------------------
# shellcheck disable=SC2034,SC2030 # used by the functions of install.sh
(
    shopt -s extglob
    LC_ALL=C.UTF-8 ui_locale 2>/dev/null
    G_UTF=1
    ui_glyphs
    TERM=xterm-256color NO_COLOR='' ui_colors
    is() { [ "$1" = "$2" ] || echo "$3: got '$1', want '$2'"; }
    s='é'
    if [ ${#s} = 1 ]; then # not where no UTF-8 locale exists
        vlen_ "${C_OK}Jürgen${C_0}"; is $N 6 "vlen_ with colours and an umlaut"
        vlen_ "山田"; is $N 4 "vlen_ of wide characters"
        row_ 8 1000 6 "Łukasz Żółć" 0 Observer; is "$R" "1000     Łukas…$C_0 Observer" "row_ cuts a long name"
        fit_ "山田太郎" 6; vlen_ "$R"; is $N 6 "fit_ of wide characters"
    fi
    cut_ "${C_OK}running${C_0} fine" 9; is "$R" "${C_OK}running${C_0} f" "cut_ keeps colours"
    clean_ $'a\tb\e[2Jc\e[31mred\x07'; is "$R" $'a    bc\e[31mred' "clean_ keeps colours, and only them"
    clean_ $'\e]0;title\x07x\e[1;31mE\e[0m\e(B\e[?25l\e[3'; is "$R" $'x\e[1;31mE\e[0m' "clean_ of whole and broken sequences"
    wrap_ 9 "${C_ERR}ERROR one two$C_0 three"; is "$(printf '%s|' "${WRAP[@]}")" "${C_ERR}ERROR one$C_0|${C_ERR}two$C_0 three|" "a colour that goes on in the next row"
    wrap_ 10 "one two three four"; is "$(printf '%s|' "${WRAP[@]}")" "one two|three four|" "wrap_"
    wrap_ 6 "abcdefghijkl" "  "; is "$(printf '%s|' "${WRAP[@]}")" "abcdef|  ghij|  kl|" "wrap_ of one long word"
    # keys: a list; what is on the screen when they run out is in UI_BODY
    ROWS=24 COLS=80 UI_RESIZED=0 W=76 PAD='  ' UI_HR=$(hr 76) UI_STEP=''
    ui_size() { :; }
    ui_draw() { :; }
    ui_flush() { :; }
    ui_behind() { return 1; }
    ui_key() { [ ${#KEYS[@]} -gt 0 ] || { echo "no more keys"; exit 1; }; KEY=${KEYS[0]}; KEYS=("${KEYS[@]:1}"); [ "$KEY" != tick ]; }
    keys() { KEYS=("$@"); }
    menu_reset; menu_sep Things; menu_add -1 Inactive; menu_add a Alpha; menu_add b Beta; menu_sep More; menu_add c Gamma
    keys enter; ui_menu T; is "$REPLY_KEY" -1 "a key that starts with a minus is not a heading"
    keys down down down enter; ui_menu T; is "$REPLY_KEY" c "headings are stepped over"
    keys 3 enter; ui_menu T; is "$REPLY_KEY" b "a digit moves the bar"
    keys / g a m enter enter; ui_menu T; is "$REPLY_KEY" c "find"
    keys esc; ui_menu T && echo "esc does not go back"
    M_TOP=1; keys esc left down enter; ui_menu T; is "$REPLY_KEY" a "esc does not leave the first screen"
    more() { menu_reset; M_REFRESH=more M_TICK=5; local i; for ((i = X--; i < 9; i++)); do menu_add "k$i" "Item $i"; done; }
    X=5; more; keys down tick tick enter; ui_menu T; is "$REPLY_KEY" k6 "a list that refreshes keeps the chosen item"
    keys 1 y enter; ui_confirm T text no || echo "y does not mean yes"
    keys enter; ui_confirm T text no && echo "the default of a dangerous question is yes"
    keys X home a right b end c left delete enter; ui_input T text 12; is "$REPLY" "a1b2X" "editing in the middle"
    keys unknown ctrl-w w enter; ui_input T text "one two"; is "$REPLY" "one w" "control keys are not text"
    # a small window: every choice is still there, the words above give way
    ROWS=18 W=56; menu_reset; for i in 1 2 3 4; do menu_add "$i" "Choice $i" "Words about it"; done
    keys esc; ui_menu T "$(for i in {1..60}; do printf 'word%s ' $i; done)"
    n=0; for l in "${UI_BODY[@]}"; do case $l in *Choice*) n=$((n + 1)) ;; esac; done
    is $n 4 "choices seen in a small window"
    is $((${#UI_BODY[@]} <= ROWS - 7)) 1 "a menu fits in a small window"
    ROWS=24 W=76; VIEW_LINES=(); for i in {1..60}; do VIEW_LINES+=("line $i"); done
    keys esc; ui_view T '' '' end; is "${UI_BODY[-1]}" "line 60" "a log opens at its end"
    keys esc; ui_view T; is "${UI_BODY[0]}" "line 1" "other text opens at its start"
    keys a esc x enter; ui_msg T "the password: abc" ok keep; is "${#KEYS[@]}" 0 "only Enter closes what must be read"
) >"$together/screens" 2>&1 || fail "the screens: $(cat "$together/screens")"
while read -r l; do fail "the screens: $l"; done <"$together/screens"

# ---- screens: accounts, settings, backups, logs --------------------------------------------
# shellcheck disable=SC2034,SC2030,SC2031,SC2317 # used by the functions of install.sh
(
    shopt -s extglob
    LC_ALL=C.UTF-8 ui_locale 2>/dev/null
    G_UTF=1
    ui_glyphs
    NO_COLOR=1 ui_colors
    d=$(mktemp -d)
    trap 'rm -rf "$d"' EXIT
    is() { [ "$1" = "$2" ] || echo "$3: got '$1', want '$2'"; }
    has() { [[ $1 == *"$2"* ]] || echo "$3: '$2' is not in '$1'"; }
    hasnt() { [[ $1 != *"$2"* ]] || echo "$3: '$2' is in '$1'"; }
    ROWS=24 COLS=80 UI_RESIZED=0 W=76 PAD='  ' UI_HR=$(hr 76) UI_STEP='' UI_ACTIVE=1 QUIET=1 LOGF=/dev/null
    ETC=$d ENVF=$d/openfsd.env CONF=$d/ctl.conf DATA=$d/data
    mkdir -p "$d/history" "$d/data/backups"
    ui_size() { :; }
    ui_draw() { :; }
    ui_flush() { :; }
    ui_start() { :; }
    ui_behind() { return 1; }
    ui_key() { [ ${#KEYS[@]} -gt 0 ] || { echo "no more keys"; exit 1; }; KEY=${KEYS[0]}; KEYS=("${KEYS[@]:1}"); }
    keys() { KEYS=("$@"); }
    as_root() { "$@"; }
    hdr_refresh() { ST_KIND=ok ST_WORD=running; }
    in_cluster() { return 1; }

    need_api0=$(declare -f need_api)
    # the answers of the API, in words
    why() { API_CODE=$1 API_BODY=$2; api_err; }
    is "$(why 000 '')" "$T_api_no_answer" "no answer"
    has "$(why 429 '{"err":"x"}')" "$T_api_too_many" "too many attempts"
    is "$(why 401 '{"err":"invalid CID or password"}')" "$T_api_wrong_password" "a wrong password"
    hasnt "$(why 500 '<html>')" html "an answer that is not JSON"
    # a sign-in that has expired: asked for again, and the call is made again, once
    r=$(API_TOKEN=old
        api_raw() { echo "$API_TOKEN $*"; API_CODE=401 API_BODY='{"err":"invalid bearer token"}'; [ "$API_TOKEN" != new ] || API_CODE=200; [ $API_CODE = 200 ]; }
        need_api() { API_TOKEN=new; }
        api GET /x && echo done)
    is "$r" $'old GET /x\nnew GET /x\ndone' "an expired sign-in"

    # nobody becomes "null", and Inactive (-1) is an item, not a heading
    API_RATING=12
    keys home enter; pick_rating T 1; is "$REPLY" -1 "the rating Inactive"
    API_RATING=11; pick() { keys end enter; pick_rating T 1; echo "$REPLY"; }
    is "$(pick)" 11 "nobody gives a higher rating than their own"
    api() { API_CODE=200 API_BODY='{"data":{"users":[{"cid":7,"first_name":null,"last_name":"Öz","email":null,"network_rating":1,"pilot_rating":null,"created_at":null}]}}'; }
    user_get 7; is "$A_FIRST|$A_LAST|$A_EMAIL|$A_NAME" "|Öz||Öz" "empty fields of an account"

    # what kind of backup a file is, from its name
    kind() { backup_words "/x/$1" 5; echo "$R"; }
    is "$(kind openfsd-20261225T154937Z.db)" "$T_nodecmd_backup_kind_scheduled" "a scheduled backup"
    is "$(kind openfsd-20261225-162404.db)" "$T_nodecmd_backup_kind_by_hand" "a backup made by hand"
    is "$(kind pre-update-v2.0.0-rc.1-20261225-162404.db)" "$(tf T_nodecmd_backup_kind_before_update v2.0.0-rc.1)" "a backup before an update"
    is "$(kind friday.db)" friday.db "a backup with another name"
    # the restore gets the file, whatever keys were pressed on the way to it
    f=$d/data/backups/openfsd-20261225-162404.db; echo x >"$f"
    has "$( (backup_list() { printf '1766679844\t2\t%s\tby hand\n' "$f"; }; when() { echo then; }; online_look() { return 1; }
        cmd_restore() { echo "restore: $*"; }; steps_run() { eval "${S_CMDS[0]}"; }; keys home enter home enter x; scr_backup "$f") )" "restore: $f" "restore from the console"

    # settings: what is not set shows its default, and nothing shows a secret
    cat_load
    set_ OPENFSD_FSD_LEGACY '' 0; is "$R" "$(tf T_settings_default 127.0.0.1:6809)" "a default"
    set_ METRICS 'postgres://fsd:hunter2@db/fsd' 1; is "$R" "postgres://fsd:$T_nodecmd_settings_hidden@db/fsd" "a password in an address"
    printf 'OPENFSD_DEMO_PILOTS=20\nOPENFSD_METRICS_TOKEN=first1\n' >"$d/history/openfsd.env.20261224-100000.1"
    printf 'OPENFSD_DEMO_PILOTS="7"\nOPENFSD_METRICS_TOKEN=first1\n' >"$d/history/openfsd.env.20261225-100000.1"
    printf 'OPENFSD_DEMO_PILOTS=7\nOPENFSD_METRICS_TOKEN=second2\n' >"$ENVF"
    hist_load
    is "${#HI_FILE[@]}" 2 "changes in the history"
    hist_words "${HI_K[0.0]}" "${HI_OLD[0.0]}" "${HI_NEW[0.0]}"; is "$R" "$(tf T_changes_hidden "${CAT_L[OPENFSD_METRICS_TOKEN]}" "$T_screen_hidden")" "a secret in the history"
    hist_words "${HI_K[1.0]}" "${HI_OLD[1.0]}" "${HI_NEW[1.0]}"; is "$R" "$(tf T_changes_change "${CAT_L[OPENFSD_DEMO_PILOTS]}" 20 7)" "a change in the history"

    # logs: the time and what was said, not the name of the machine and the program
    journalctl() { printf '%s\n' 'Dec 25 11:15:09 openfsd[7]: 2026-12-25T16:15:09Z INFO  http: fine' 'Dec 25 11:15:10 openfsd[7]: 2026-12-25T16:15:10Z ERROR http: cannot listen' 'Dec 25 11:15:10 openfsd[7]: 2026-12-25T16:15:10Z WARN  v2 join link: openfsd://x'; }
    LOG_ONLY=0; scr_logs_build; r=$(printf '%s\n' "${VIEW_LINES[@]}"); has "$r" $'\n11:15:09 http: fine\n11:15:10 ERROR http: cannot listen' "a line of the logs"
    LOG_ONLY=1; scr_logs_build; r=$(printf '%s\n' "${VIEW_LINES[@]}"); hasnt "$r" fine "errors only"; hasnt "$r" "join link" "errors only"; has "$r" "cannot listen" "errors only"

    # the last line of a step is its outcome
    RUN_LOG=$d/run; printf '== One\nerror: not this\n== Two\n2026-12-25T16:24:38 openfsd v2 runs again\n' >"$RUN_LOG"
    is "$(step_said)" "openfsd v2 runs again." "what a step said"
    printf '== Two\n%s\n' "$(tf T_common_error "" "" "the disk is full")" >"$RUN_LOG"; is "$(step_said)" "The disk is full." "what a step said"

    # a refresh that takes the chosen item away: on the next one, never on a heading
    menu_reset; menu_add a A; menu_sep H; menu_add b B; sel=3; menu_keep gone; is $sel 2 "after a refresh"
    menu_reset; menu_add a A; menu_sep H; sel=1; menu_keep gone; is $sel 0 "after a refresh, not on a heading"
    # the first administrator's password is in the log, and on no screen; join link and it are warnings, not problems
    journalctl() { printf '%s\n' 'Dec 25 11:10:58 openfsd[7]: 2026-12-25T16:10:58Z WARN  created administrator: CID 1, password hAefQsyVZl (change it under Account)' 'Dec 25 11:15:10 openfsd[7]: 2026-12-25T16:15:10Z ERROR http: cannot listen'; }
    LOG_ONLY=0; scr_logs_build; r=$(printf '%s\n' "${VIEW_LINES[@]}"); hasnt "$r" hAefQsyVZl "the logs"; has "$r" "CID 1, password $T_screen_hidden (change" "the logs"
    LOG_ONLY=1; scr_logs_build; r=$(printf '%s\n' "${VIEW_LINES[@]}"); hasnt "$r" "created administrator" "errors only"; has "$r" "cannot listen" "errors only"
    has "$(cmd_logs)" "password hAefQsyVZl" "logs on the command line"
    r=$(NO_COLOR='' TERM=xterm-256color; ui_colors; LOG_ONLY=0; scr_logs_build; view_rows; printf '%s\n' "${VR[@]}"); has "$r" $'\e[38;5;167mERROR' "the colour of an error in the logs"

    # the account we are signed in with keeps its rating, whatever is pressed; and a step down asks, with No as the answer
    unset -f api
    sent=$d/sent API_TOKEN=x API_CID=1 API_NAME=Admin API_RATING=12 USERS='[{"cid":1,"first_name":"Admin","network_rating":12},{"cid":7,"first_name":"Eve","network_rating":7}]'
    api() {
        case "$1 $2" in GET*) ;; *) printf '%s\n' "$1 $2 ${3:-}" >>"$sent"; USERS=$(jq -c --argjson p "${3:-null}" 'map(if $p != null and .cid == $p.cid then . + $p else . end)' <<<"$USERS") ;; esac
        API_CODE=200 API_BODY=$(jq -c '{data:{users:.}}' <<<"$USERS")
    }
    is_sent() { is "$(cat "$sent" 2>/dev/null)" "$1" "$2"; : >"$sent"; }
    : >"$sent"
    keys down down down enter x esc; scr_user 1; is_sent '' "one's own rating"
    keys x; user_suspend 1 Admin; is_sent '' "suspending oneself"
    say=$(ui_msg() { echo "$2"; }; not_me 1 Admin); has "$say" "$(tf T_users_own_admin Admin)" "why one's own rating stays"; has "$say" "$(tf T_users_own_admin_help "$T_ratings_administrator")" "what to do instead"
    CL_ROWS=($'s1\x1fABC\x1f1\x1fAdmin\x1fpilot\x1f1 ft\x1fx'); need_api() { return 0; }
    keys down down enter x; scr_client s1; is_sent '' "suspending oneself in Who is online"
    keys down down down enter up enter enter esc; scr_user 7; is_sent '' "a step down with nothing but Enter"
    keys down down down enter up enter y enter esc; scr_user 7; is_sent 'PATCH /api/v1/user/update {"cid":7,"network_rating":6}' "a step down"
    # what somebody was before a suspension: in the question, afterwards, and offered again
    r=$(ui_confirm() { echo "$2"; return 1; }; user_suspend 7 Eve); has "$r" "$(tf T_users_suspend_text "$T_ratings_controller2")" "the question before a suspension"
    keys y enter; user_suspend 7 Eve; is_sent 'PATCH /api/v1/user/update {"cid":7,"network_rating":0}' "a suspension"; has "$NOTE" "$(tf T_users_rating_kept "$T_ratings_controller2")" "what is said after a suspension"
    rating_kept 7; is "$KEPT" 6 "the rating before a suspension"
    keys down down down down down down enter enter esc; NOTE=''; scr_user 7; is_sent 'PATCH /api/v1/user/update {"cid":7,"network_rating":6}' "lifting a suspension gives the rating back"
    r=$(rating_keep() { return 1; }; user_lower 7 Eve 6 0 "Eve is suspended."; echo "$NOTE"); has "$r" "$(tf T_users_rating_lost "$T_ratings_controller2")" "a rating that cannot be kept"
    : >"$sent"; USERS='[]' NOTE=''
    # names in bytes, as the server counts them
    n58=$(printf 'Я%.0s' {1..58}); v_name_opt "$n58" >/dev/null && echo "a name of 116 bytes is taken"
    v_name_opt "$(printf 'Я%.0s' {1..31})" >/dev/null || echo "a name of 62 bytes is refused"
    v_email "$n58$n58@example.org" >/dev/null && echo "an address of 244 bytes is taken"
    # a failure does not make the random password a chosen one
    r=$(api() { API_CODE=400 API_BODY='{"err":"invalid JSON body"}'; return 1; }
        ui_input() { REPLY=Eve; }; ui_confirm() { return 0; }
        M=1; ui_menu() { printf '%s\n' "${M_LABELS[@]}" "$2" >>"$d/form"; case $((M++)) in 1) REPLY_KEY=first ;; 2) REPLY_KEY=create ;; *) return 1 ;; esac; }
        scr_user_create)
    r=$(cat "$d/form"); hasnt "$r" "$T_users_password_chosen" "a random password after a failure"; hasnt "$r" JSON "a failure in words"; has "$r" "$T_api_bad_value" "a failure in words"
    # 01 is the same account as 1
    is "$(unset -f need_api; eval "$need_api0"; API_TOKEN='' API_CID=''; need_server() { return 0; }; busy() { :; }; ui_input() { REPLY=01; }; api_login() { echo "$1"; API_TOKEN=t; }; api_raw() { API_BODY='{"data":{"network_rating":12}}'; }; need_api)" 1 "a CID with zeros in front"

    # who is online: the bar stays on the same person, and when they leave it says so
    http_base() { echo http://127.0.0.1:8000; }
    on() { local c; printf '{"clients":['; for c in "$@"; do printf '%s{"id":"i%s","callsign":"%s","cid":1,"name":"N","kind":"pilot","altitude":1,"client":""}' "$s" "$c" "$c"; local s=,; done; printf ']}'; }
    s='' CL_ROWS=() was='' n=0 sel=0
    curl() { on AAA BBB CCC; }; scr_clients_fill; is "${M_KEYS[*]:2}" "c:iAAA c:iBBB c:iCCC" "who is online"
    was=c:iBBB sel=3; curl() { on BBB CCC; }; scr_clients_fill; menu_keep $was; is "${M_KEYS[sel]}" c:iBBB "the same person after a refresh"
    curl() { on AAA CCC; }; scr_clients_fill; has "$M_INTRO" "$(tf T_clients_left BBB)" "somebody left"
    curl() { return 7; }; scr_clients_fill; is "${#CL_ROWS[@]}" 2 "the list when the server does not answer"; has "$M_INTRO" "$T_clients_no_answer" "the list when the server does not answer"
    unset -f curl
    # a small window: the field is seen under a long text
    ROWS=18 W=56 UI_HR=$(hr 56); keys esc; ui_input T "$(for i in {1..90}; do printf 'word%s ' $i; done)" abc
    is "$([ ${#UI_BODY[@]} -le $((ROWS - 7 - 2)) ] && printf '%s\n' "${UI_BODY[@]}" | grep -c abc)" 1 "the field in a small window"
    ROWS=24 W=76 UI_HR=$(hr 76)
    # a link in a message is printed in one piece
    link="openfsd://fsd.example.org:6810#$(printf 'x%.0s' {1..90})"
    ui_print() { printf '%s\n' "${VIEW_LINES[@]}" | grep -cxF "$link" >"$d/printed"; }
    keys p enter; ui_msg T "Join link:"$'\n'"$link" ok keep; is "$(cat "$d/printed")" 1 "a link to copy"
    # an address only this machine can open is not given to people
    curl() { echo '{"data":{"v3":["http://fsd.example.org:8000/api/v1/data/v3"]}}'; }
    http_base() { echo http://127.0.0.1:8000; }
    for r in 127.0.0.1:8000 '[::1]:8000' localhost:8000; do http_addr() { echo "$r"; }; web_addr >/dev/null && echo "the website of $r is given to people"; done
    http_addr() { echo :8000; }; is "$(web_addr)" http://fsd.example.org:8000 "the website's address"
    # an update that was taken back says why, not only that the old release runs
    log() { echo "$*"; }; cmd_update() { return 1; }; srv_state() { ST_KIND=ok; }; bin_version() { echo v2.0.1; }
    CONF=$d/taken-back; kv_set "$CONF" UPDATE_FAILED "2026-12-25T00:00:00Z v2.9.9 it does not start"
    has "$(sh_update v2.9.9)" "it does not start. $(tf T_network_updates_old_runs v2.0.1)" "an update that failed"
    is "$(sh_update v2.9)" "" "an update that failed, but was not taken back"
) >"$together/scr" 2>&1 || fail "screens: $(cat "$together/scr")"
while read -r l; do fail "screens: $l"; done <"$together/scr"

# ---- screens: small windows, and one that shrinks while a screen is open ----------------------
# shellcheck disable=SC2034,SC2030,SC2031,SC2317 # used by the functions of install.sh
(
    shopt -s extglob
    LC_ALL=C.UTF-8 ui_locale 2>/dev/null
    G_UTF=1
    ui_glyphs
    NO_COLOR=1 ui_colors # (the text is compared)
    exec 3<>"$together/tty"
    HDR_CONTEXT=home HDR_STATUS='running' UI_ACTIVE=1 RUN_LOG=$together/tty.log
    echo "the last line of the log" >"$RUN_LOG"
    stty() { echo "$SZ"; }
    ui_flush() { :; }
    ui_behind() { return 1; }
    ui_print() { :; }
    ui_key() { # a key, or ROWSxCOLUMNS: the window has that size now
        [ ${#KEYS[@]} -gt 0 ] || { echo "$what: no more keys"; exit 1; }
        KEY=${KEYS[0]} KEYS=("${KEYS[@]:1}")
        case $KEY in [0-9]*x[0-9]*) SZ="${KEY%x*} ${KEY#*x}" UI_RESIZED=1 KEY=resize ;; esac
    }
    eval "draw0() $(declare -f ui_draw | tail -n +2)"
    ui_draw() { # nothing below the edge, nothing beyond it, and what must be seen is seen
        draw0
        [ "$ROWS" -ge 12 ] && [ "$COLS" -ge 40 ] || return 0
        local l all
        local -a words
        [ ${#UI_BODY[@]} -le "$UI_AVAIL" ] || echo "$what at $COLS""x$ROWS: ${#UI_BODY[@]} rows, there is room for $UI_AVAIL"
        for l in "${UI_BODY[@]}"; do [ ${#l} -le "$W" ] || echo "$what at $COLS""x$ROWS: a row of ${#l} columns: $l"; done
        IFS=$' \n' read -r -d '' -a words <<<"${UI_BODY[*]}"
        all="${words[*]}"
        [[ $all == *"$must"* ]] || echo "$what at $COLS""x$ROWS: '$must' is not on the screen: $all"
        [ -z "$cut" ] || [[ $all == *"$cut"* || $all == *"$G_ELL"* || $all == *"$G_NO"* ]] || echo "$what at $COLS""x$ROWS: words are left out and nothing says so: $all"
    }
    long="Everything that changed since then is lost: accounts that were created, new passwords and ratings, flight plans, the server's name and welcome message. $(for i in {1..40}; do printf 'word%s ' "$i"; done)the end."
    bad() { echo "An address and port such as 0.0.0.0:6810 or :8000, or several of them with commas between them."; return 1; }
    each() { # the screen "one", opened at each size, and while the window shrinks and grows again
        local s
        for s in 40x12 80x13; do SZ="${s#*x} ${s%x*}" UI_RESIZED=1; one "$@"; done
        SZ="24 80" UI_RESIZED=1
        one 18x60 15x80 13x80 12x40 11x39 1x1 16x50 "$@"
    }
    items() { menu_reset; for i in 1 2 3 4 5 6 7 8 9; do menu_add "$i" "Item $i" "$long" "right"; done; }
    what=menu must="Item 1" cut=''; one() { items; KEYS=("$@"); ui_menu Title "$long"; }; each esc
    # what just happened comes before the choices and the words about them
    what=outcome must="Eve is suspended. Before: Controller 2"; one() { items; KEYS=("$@"); ui_menu Title "$C_OK$G_OK$C_0 $must, remembered here. $long"; }; each esc
    what=question must="the server's name and welcome message." cut="the end."
    one() { KEYS=("$@"); ui_confirm "Go back to 25 Dec 16:24?" "$long" no "Go back to it" "Cancel" && echo "$what: the default is yes"; :; }; each enter
    what=input must=" ab" cut="the end."; one() { KEYS=("$@"); ui_input Title "$long" abc '' bad; }; each enter left esc
    what=message must="Everything" cut=''; one() { KEYS=("$@"); ui_msg Title "$long" ok; }
    for s in "12 40" "13 80" "24 80"; do SZ=$s UI_RESIZED=1; one enter; done
    must=''; each enter
    what=view must=word; one() { VIEW_LINES=(); for i in {1..4}; do VIEW_LINES+=("${C_ERR}line$C_0 $i $long"); done; KEYS=("$@"); ui_view Title '' '' end; }; each up end esc
    what=steps must="Step 3" cut=''
    one() {
        steps_reset; for i in 1 2 3 4 5 6; do step_add "Step $i" true; done; S_STATE[2]=run S_T0=$SECONDS
        for s in "$@"; do case $s in *x*) SZ="${s%x*} ${s#*x}" UI_RESIZED=1 ;; esac; steps_draw Title "$long" 2 0; done
    }; each now
    # what must be read is not lost with esc, also where it has to be scrolled
    what=password must='' SZ="12 40" UI_RESIZED=1; KEYS=(esc q left down enter)
    ui_msg "Account created" "The password is not shown again. Send this to them:"$'\n\nCID: 7\nPassword: abcdefgh\nWebsite: http://fsd.example.org\nJoin link: '"$long" ok keep
    [ ${#KEYS[@]} = 0 ] || echo "$what: esc closes it in a small window"
    # several servers: the list, the page of one that is off, and the form for a new one
    FLEET=$together/win.fleet FACTS=() ASK_OPEN=0 NET_TOP='' NET_WRONG='' OPENFSD_CTL_CALLER=''
    printf 'serial\t3\nnetwork\tn\n' >"$FLEET"
    printf 'node\t%s\troot@%s.example.org\t%s\t%s.example.org\t%s\t-\t%s\t%s\t-\tkv\tkc\n' amsterdam-core-1 a all a 1 1 voter b b all b 2 2 voter w w witness w - 3 witness e e edge e 4 - - >>"$FLEET"
    for i in amsterdam-core-1 b w; do facts_read $i < <(printf '%s\n' ctl_proto=1 installed=1 active=active healthy=1 state=running state_kind=ok version=v2.1.0 fsd_clients=20 cluster_leader=1 fleet_serial=3); done
    facts_read e < <(printf '%s\n' unreachable=1 "short=no answer" "why=e.example.org does not answer: it is off, or a firewall between here and there stops SSH." "seen=$(now)" version=v2.1.0)
    net_poll() { :; }
    what=network must=$T_fleet_state_healthy cut=''; one() { net_fit; M_TICK=''; KEYS=("$@"); ui_menu Network ''; }; each esc
    what="a server that is off" must=$T_server_again; one() { NET_NODE=e; node_fit; M_TICK=''; KEYS=("$@"); ui_menu "Network › e" ''; }; each esc
    what="a core server" must=$T_server_details; one() { NET_NODE=amsterdam-core-1; node_fit; M_TICK=''; KEYS=("$@"); ui_menu "Network › amsterdam-core-1" ''; }; each esc
    what="taking a server out" must="Keep it" cut="add another member soon."
    one() { KEYS=("$@"); ui_confirm "Take b out of the network?" "$long add another member soon." no "Take it out" "Keep it"; :; }; each enter
    # a form is built again by the screen it belongs to, and stays on its line
    what=form must=fsd.example.org cut=''; one() {
        KEYS=("$@"); local def=host
        while :; do menu_reset; form_row name Name x; form_row host "Address for clients" fsd.example.org; ui_menu Title '' "$def" || return 0; def=$REPLY_KEY; [ "$def" = fit:host ] || echo "$what: after a resize it is on $def"; done
    }; each esc
    # any number of lines, also none
    for i in -5 0 1 2 9; do WRAP=(one two three); clip_ $i 20 || echo "clip_ $i fails"; [ ${#WRAP[@]} -le $((i > 0 ? i : 0)) ] || echo "clip_ $i: ${#WRAP[@]} lines"; done
) >"$together/win" 2>&1 || fail "small windows: status $?: $(tail -n 3 "$together/win")"
while read -r l; do fail "small windows: $l"; done < <(sort -u "$together/win" | head -n 12)

# ---- however it is left, what is typed in the shell afterwards shows ----------------------------
if command -v python3 >/dev/null 2>&1; then
    python3 -I tests/ctl/tty.py "$S" "$BASH" >"$together/tty.said" 2>&1 || fail "tests/ctl/tty.py: $(tail -n 3 "$together/tty.said")"
    while IFS= read -r l; do fail "the terminal: $l"; done <"$together/tty.said"
fi

# ---- a server that does not start: why, and a way back that works ------------------------
# shellcheck disable=SC2034 # used by the functions of install.sh
(
    HAS_SYSTEMD=1 QUIET=1 RUN_LOG='' LOGF=/dev/null ENVF=/nonexistent
    calls='' journal='' show=''
    as_root() { "$@"; }
    systemctl() { calls+="$* / "; case $1 in show) printf '%b' "$show" ;; is-active) return 3 ;; esac; }
    journalctl() { printf '%b' "$journal"; }
    port_holder() { [ "$1 $2" = "tcp 8000" ] && echo "nginx 12"; }
    svc restart
    # systemd refuses even the good version after ten failed starts in two minutes, unless they are forgotten
    [[ $calls == 'reset-failed openfsd / restart openfsd / ' ]] || echo "svc restart: $calls"
    calls=''; svc stop; [[ $calls == 'stop openfsd / ' ]] || echo "svc stop: $calls"
    show='ActiveState=activating\nSubState=auto-restart\nNRestarts=3\nResult=exit-code\n'
    journal='2026-01-01T00:00:00Z INFO  openfsd v2 starting\n2026-01-01T00:00:00Z ERROR http: cannot listen on :8000\n'
    health; [ "$HEALTH" = "$(tf T_service_does_not_start "$(tf T_service_why_port 8000 nginx)")" ] || echo "a taken port: $HEALTH"
    journal+='openfsd.service: Failed\n2026-01-01T00:00:02Z INFO  openfsd v2 starting\n' # tries again and has said nothing yet
    health; [ "$HEALTH" = "$(tf T_service_does_not_start "$(tf T_service_why_port 8000 nginx)")" ] || echo "between two tries: $HEALTH"
    # an error of a start that worked is not the reason
    journal='2026-01-01T00:00:00Z INFO  openfsd v2 starting\nStarted openfsd.service\n2026-01-01T00:00:00Z ERROR metar: no answer\n2026-01-01T00:00:09Z INFO  openfsd v2 starting\n'
    show=${show/exit-code/oom-kill}
    health; [ "$HEALTH" = "$(tf T_service_does_not_start "$T_service_why_memory")" ] || echo "out of memory: $HEALTH"
    show='ActiveState=inactive\nSubState=dead\nNRestarts=3\nResult=success\n' journal=''
    health; [ "$HEALTH" = "$T_service_stopped" ] || echo "stopped: $HEALTH"
    exit 0
) >"${TMPDIR:-/tmp}/ctl-check.$$" 2>&1 || fail "the tests of why it does not start did not run to their end"
while read -r l; do fail "why it does not start: $l"; done <"${TMPDIR:-/tmp}/ctl-check.$$"

# ---- the join link: from the server's log or its settings, never from the website ----------------
# shellcheck disable=SC2034 # used by the functions of install.sh
(
    K=WEZMT6BNsSrwrFz4NmC_y-2C50NodewLcpB6eJgsGF0 d=$(mktemp -d "${TMPDIR:-/tmp}/ctl-link.XXXXXX") || exit 1
    HAS_SYSTEMD=1 QUIET=1 DATA=$d ENVF=$d/env journal='' asked=$d/asked
    : >"$ENVF"; : >"$d/openfsd-v2.key"; : >"$asked"
    as_root() { "$@"; }
    curl() { echo "the website is asked for the join link: $*" >>"$asked"; }
    systemctl() { case $* in *InvocationID*) echo 0123abcd ;; esac; }
    journalctl() { case $* in *_SYSTEMD_INVOCATION_ID=0123abcd*) printf '%b' "$journal" ;; *) echo "not the log of this start: $*" >>"$asked" ;; esac; }
    v2_pubkey() { echo $K; }
    is() { [ "$1" = "$2" ] || echo "$3: '$1', not '$2'"; }
    # the server says it once a start. Others can have the same words in their names and messages
    journal="2026-01-01T00:00:00Z INFO  openfsd v2 starting\n2026-01-01T00:00:01Z INFO  fsd: v2 join link: openfsd://evil:1#x\n2026-01-01T00:00:01Z WARN  v2 join link: openfsd://a.example.org:6810#$K\n2026-01-01T00:00:09Z INFO  text: v2 join link: openfsd://evil:1#x\n"
    is "$(join_link)" "openfsd://a.example.org:6810#$K" "the join link in the log"
    printf '%b' "${journal//a.example/old.example}$journal" >"$d/log"; echo "OPENFSD_LOG_FILE=$d/log" >"$ENVF"; journal=''
    is "$(join_link)" "openfsd://a.example.org:6810#$K" "the join link of the last start in a log file"
    # the log does not go back to the start
    made() { printf '%s\n' "${@:2}" >"$ENVF"; is "$(join_link)" "${1:+openfsd://$1#$K}" "the join link with ${*:2}"; }
    made a.example.org:6810 OPENFSD_V2_PUBLIC_HOST=a.example.org
    made a.example.org:7000 OPENFSD_V2_PUBLIC_HOST=a.example.org OPENFSD_V2_LISTEN=0.0.0.0:7000
    made a.example.org OPENFSD_V2_PUBLIC_HOST=a.example.org OPENFSD_V2_LISTEN=:7000 OPENFSD_V2_LINK_PORT=off
    made '[2001:db8::1]:6810' OPENFSD_V2_PUBLIC_HOST=2001:db8::1 'OPENFSD_V2_LISTEN=[::]:6810'
    made 192.0.2.1:7000 OPENFSD_V2_PUBLIC_HOST=192.0.2.1 OPENFSD_V2_LISTEN=:7000 OPENFSD_V2_LINK_PORT=off
    made 192.0.2.1 OPENFSD_V2_PUBLIC_HOST=192.0.2.1 OPENFSD_V2_LINK_PORT=off
    made '' OPENFSD_V2_LISTEN=:6810
    made '' OPENFSD_V2_PUBLIC_HOST=a.example.org OPENFSD_V2_LISTEN=off
    made '' OPENFSD_V2_PUBLIC_HOST=a.example.org OPENFSD_ROLE=relay
    rm "$d/openfsd-v2.key"; made '' OPENFSD_V2_PUBLIC_HOST=a.example.org # and no key is made by looking
    cat "$asked"
    rm -rf "$d"
    exit 0
) >"${TMPDIR:-/tmp}/ctl-check.$$" 2>&1 || fail "the tests of the join link did not run to their end"
while read -r l; do fail "the join link: $l"; done <"${TMPDIR:-/tmp}/ctl-check.$$"
rm -f "${TMPDIR:-/tmp}/ctl-check.$$"
t_eq "$(json_str 'a"b\c')" '"a\"b\\c"' "json_str"
t_eq "$(curlq 'x"y')" '"x\"y"' "curlq"

# ---- wizard: the setup, its ports and its undo -------------------------------------------
# options are checked before anything is changed; an option can come first, as after "sudo bash -s --"
opt() { bash "$S" "$@" 2>&1 >/dev/null </dev/null | sed 's/\x1b\[[0-9;]*m//g' | head -n 1; }
wz_opts() {
    no() { local e; e=$("$3" "$2"); e=${e%.}; tf T_install_bad_value "$1" "$2" "${e,}"; } # OPTION VALUE VALIDATOR
    t_eq "$(opt --fresh --nonsense)" "$(tf T_common_error '' '' "$(tf T_cli_unknown_option --nonsense)")" "an option without 'install' before it"
    t_eq "$(opt install --server-name)" "$(tf T_common_error '' '' "$(tf T_nodecmd_needs_value --server-name)")" "an option without its value"
    t_eq "$(opt install --host --yes)" "$(tf T_common_error '' '' "$(tf T_nodecmd_needs_value --host)")" "an option in the place of a value"
    t_eq "$(opt install --web-port 99999)" "$(tf T_common_error '' '' "$(no --web-port 99999 v_port)")" "a bad port"
    t_eq "$(opt install --domain 192.0.2.1)" "$(tf T_common_error '' '' "$(no --domain 192.0.2.1 v_domain)")" "an address as a domain"
    t_eq "$(opt install --bundle /nonexistent.tgz)" "$(tf T_common_error '' '' "$(tf T_install_no_file /nonexistent.tgz)")" "a bundle that is not there"
    t_eq "$(opt install --source ./nonexistent)" "$(tf T_common_error '' '' "$(tf T_install_no_folder ./nonexistent)")" "a source that is not there"
    t_eq "$(opt install --fresh --migrate x)" "$(tf T_common_error '' '' "$T_install_fresh_and_migrate")" "options that contradict"
}
wz_opts
# shellcheck disable=SC2030,SC2031,SC2034 # used by the functions of install.sh
(
    shopt -s extglob
    wz=$(mktemp -d)
    trap 'rm -rf "$wz"' EXIT
    is() { [ "$1" = "$2" ] || echo "$3: got '$1', want '$2'"; }
    yes_no() { if "$@" >/dev/null; then echo yes; else echo no; fi; }
    for t in v_host:203.0.113.10:yes v_host:1.2.3:no v_host:999.1.1.1:no v_host:..:no v_host:-x.org:no v_host:https://fsd.example.org/:yes v_domain:fsd.example.org:yes \
        v_domain:example:no v_domain:10.0.0.1:no v_port:0:no v_port:8080:yes v_port:80a:no v_pw:äöüäöüä:yes v_pw:short:no v_name:a:yes 'v_name: :no'; do
        v=${t#*:}; is "$(yes_no "${t%%:*}" "${v%:*}")" "${v##*:}" "$t"
    done
    is "$(yes_no v_pw "$(printf 'ä%.0s' {1..40})")" no "a password of 80 bytes"
    is "$(norm_host ' HTTPS://Fsd.Example.org/map ')" fsd.example.org "a pasted address"

    # a key that comes just when the time to wait is up: read has it, and says that nothing came
    is "$(UI_RESIZED=0; n=0; read() { k=x; [ $((++n)) = 1 ] || exit; return 142; }; ui_key; echo "$KEY")" x "a key at the end of the wait"
    is "$(UI_RESIZED=0; n=0; read() { k=$'\n'; [ $((++n)) = 1 ] || exit; return 142; }; ui_key; echo "$KEY")" enter "Enter at the end of the wait"

    # ports: this server (also when its program was just replaced) and Caddy on its own two do not count; others do
    BIN=/usr/local/bin/openfsd QUIET=1 RUN_LOG='' LOGF=/dev/null RUN=$wz
    as_root() { "$@"; }
    root_fn() { "$@"; }
    readlink() { echo "$EXE"; }
    port_holder() { case $1:$2 in $HELD) echo "$BY" ;; esac; }
    HELD=tcp:8000 BY="openfsd 7" EXE='/usr/local/bin/openfsd (deleted)'; is "$(yes_no port_taken tcp 8000)" no "a server that was just updated has its own port"
    EXE=/srv/openfsd; is "$(yes_no port_taken tcp 8000)" yes "another openfsd"
    BY="Main Thread 12"; port_taken tcp 8000; is "$PORT_NAME|$PORT_PID" "Main Thread|12" "a program with a space in its name"
    HELD=tcp:80 BY="caddy 9"; is "$(yes_no port_taken tcp 80)" no "Caddy on port 80"
    HELD=tcp:8000; is "$(yes_no port_taken tcp 8000)" yes "Caddy on the website's port"
    is "$(free_port tcp 8000) $(free_port udp 6810)" "8080 6811" "other ports"
    HELD=none

    # a second setup: Enter through it changes nothing (finding of the audit: it reset five settings)
    ETC=$wz/etc ENVF=$wz/etc/openfsd.env CONF=$wz/etc/openfsdctl.conf DATA=$wz/data OLDD=$wz/etc/old-server CADDY_DIR=$wz/caddy DROPIN_DIR=$wz/dropin SHARE=$wz/share CACHE=$wz/cache REPO=example/openfsd HAS_SYSTEMD=0
    mkdir -p "$ETC" "$DATA" "$CADDY_DIR"
    installed() { :; }; first_login() { false; }; places_taken() { false; }; legacy_scan() { LG_N=0; }; health() { :; }
    public_ip() { echo 203.0.113.10; }; primary_ip() { echo 192.168.1.5; }; fw_kind() { echo none; }; busy() { :; }; cfg_begin() { :; }; chgrp() { :; }
    site_read() { IS_NAME=EUROPE IS_HOST=list.example.org IS_LOC=Dublin IS_URL=https://club.example.org IS_COUNT=12; }
    caddy_works() { :; }
    : >"$DATA/openfsd.db"
    printf '%s\n' OPENFSD_V2_PUBLIC_HOST=fsd.example.org OPENFSD_V2_LISTEN=0.0.0.0:6999 OPENFSD_HTTP_ADDR=127.0.0.1:8001 OPENFSD_TRUSTED_PROXY=192.0.2.9 \
        OPENFSD_DEMO_PILOTS=50 OPENFSD_BACKUP_INTERVAL=1h OPENFSD_METRICS_TOKEN=x >"$ENVF"
    printf '%s\n' SERVER_NAME=OLDNAME HTTPS=none AUTO_UPDATE=off >"$CONF"
    cp "$ENVF" "$wz/env"
    LC_ALL=C.UTF-8 ui_locale 2>/dev/null
    G_UTF=1
    ui_glyphs
    NO_COLOR=1 ui_colors
    ROWS=24 COLS=80 UI_RESIZED=0 W=76 PAD='  ' UI_HR=$(hr 76) UI_STEP='' UI_ACTIVE=0 OS_NAME=Linux ARCH=amd64
    ui_size() { :; }; ui_draw() { SEEN+=("$UI_TITLE"); }; ui_flush() { :; }; ui_behind() { return 1; }
    ui_key() { [ ${#KEYS[@]} -gt 0 ] || { echo "no more keys at: $UI_TITLE"; exit 1; }; KEY=${KEYS[0]}; KEYS=("${KEYS[@]:1}"); }
    answers() { # KEY...: the questions, started anew
        for v in "${!W_@}"; do unset "$v"; done
        KEYS=("$@") SEEN=()
        wiz_given keep
        wizard welcome
    }
    keep_settings() { sa_settings >/dev/null 2>&1; site_changes; }
    answers enter || echo "Enter on a server that is set up does not go on"
    is "${SEEN[*]}" "$T_setup_ready_title" "the first screen of a second setup"
    is "$W_NAME|$W_HOST|$(web_url)|$W_AUTOUPD|$W_DEMO|$W_ASK_PW" "EUROPE|fsd.example.org|https://club.example.org|0|50|0" "the answers read back"
    is "$(IS_URL=''; web_url)" http://127.0.0.1:8001 "a website that only this machine reaches"
    keep_settings
    cmp -s "$wz/env" "$ENVF" || echo "a second setup without a change changes: $(diff "$wz/env" "$ENVF" | tr '\n' ' ')"
    is "${#CH[@]}|$(conf_or AUTO_UPDATE on)" "0|off" "a second setup leaves the name, the web address and the updates"
    # one answer is changed from the list, and only that: name (down, enter), then back on the list
    answers down enter ctrl-u N E W enter enter down enter # ... sign in: go on without
    is "${SEEN[-1]}|$W_NAME" "$T_setup_sign_in_title|NEW" "one answer changed"
    keep_settings
    is "${CH[*]}" "FSD_SERVER_IDENT=NEW" "only the name is changed"
    # quit changes nothing, and says so with its status
    answers end enter && echo "Quit goes on"

    # what a setup changed goes back to what it was, files that were not there too
    install() { mkdir -p "${@: -1}"; }
    UNIT=$wz/unit
    cp "$ENVF" "$wz/env"
    echo 'import other' >"$CADDY_DIR/Caddyfile"
    setup_keep
    echo X=1 >>"$ENVF"; echo site >"$CADDY_DIR/openfsd.caddy"; echo 'import openfsd' >>"$CADDY_DIR/Caddyfile"; rm "$CONF"
    systemctl() { :; }
    setup_undo
    cmp -s "$wz/env" "$ENVF" && [ -s "$CONF" ] && [ ! -e "$CADDY_DIR/openfsd.caddy" ] && [ "$(cat "$CADDY_DIR/Caddyfile")" = 'import other' ] && [ ! -e "$RUN/setup-open" ] || echo "setup_undo leaves something changed"
    # a member of a core: the setup restarts it only when the others can do without it, and after they refused nothing does
    (
        did=$wz/did; systemctl() { case $1 in is-active) echo active ;; is-enabled) echo enabled ;; esac; }; HAS_SYSTEMD=1
        as_root() { "$@"; }; svc() { echo "svc $1" >>"$did"; }; health() { :; }; wait_healthy() { :; }; cluster_step_down() { echo "hands over" >>"$did"; }; sa_same() { return 1; }
        cluster_spare_me() { [ "$SPARE" = 1 ] && return; CLUSTER_WHY="member 3 down"; return 1; }
        change() { : >"$did"; rm -f "$RUN/now"; setup_keep; echo Y=1 >>"$ENVF"; SPARE=$1; sa_start >/dev/null 2>&1; echo $? >>"$did"; SPARE=${2:-$1}; setup_undo; echo "$(paste -sd, "$did")|$(cat "$RUN/now")|$(cmp -s "$wz/env" "$ENVF" && echo same)"; }
        is "$(change 0)" "1|$T_setup_failed_runs_as_before|same" "a setup on a member of a core, while another one is off"
        is "$(change 1)" "hands over,svc restart,0,hands over,svc restart|$T_setup_failed_runs_as_before|same" "a setup on a member of a core that is well, and undone"
        is "$(change 1 0)" "hands over,svc restart,0|$T_setup_failed_settings_back $T_setup_failed_settings_back_late|same" "another one went away before it is undone"
    )

    # a first setup: the steps in order, two passwords that differ, back from the first question
    rm -f "$ENVF" "$CONF" "$DATA/openfsd.db"
    site_read() { IS_NAME='' IS_HOST='' IS_LOC='' IS_URL=''; }
    answers enter enter down enter s e c r e t s s enter s e c r e t s x enter s e c r e t s s enter s e c r e t s s enter enter enter ||
        echo "a first setup does not come to its end: ${SEEN[-1]}"
    is "$(printf '%s\n' "${SEEN[@]}" | awk '$0 != l {printf "%s|", $0; l = $0}')" "$T_setup_name_title|$T_setup_addr_title|$T_setup_admin_title|$T_setup_admin_again|$T_setup_admin_title|$T_setup_admin_again|$T_setup_extras_title|$T_setup_ready_title|" "the screens of a first setup"
    is "$W_ADMIN_PW|$W_HOST|$W_HTTPS|$W_AUTOUPD|$W_BACKUPS|$W_LEGACY" "secretss|192.168.1.5|none|1|1|0" "the answers of a first setup"
    # X-Plane's airports are a question of their own, and Enter does not accept their licence
    (
        airports_licence() { echo "THE LICENCE"; }; node_role() { echo all; }
        answers enter enter enter enter enter enter enter || echo "the question about the airports does not come to its end: ${SEEN[-1]}"
        is "$(printf '%s\n' "${SEEN[@]}" | awk '$0 != l {printf "%s|", $0; l = $0}')" "$T_setup_name_title|$T_setup_addr_title|$T_setup_admin_title|$T_setup_extras_title|$T_airports_title|$T_setup_ready_title|" "the question about the airports"
        sa_settings >/dev/null 2>&1; is "$W_AIRPORTS|$(env_or OPENFSD_AIRPORTS '')" "ask|" "Enter does not accept a licence"
        rm -f "$ENVF"
        answers enter enter enter enter enter down down enter enter || echo "accepting does not come to its end"
        sa_settings >/dev/null 2>&1; is "$W_AIRPORTS|$(env_or OPENFSD_AIRPORTS '')" "accept-gpl-2.0|accept-gpl-2.0" "the licence is accepted in the setup"
        rm -f "$ENVF"
    )
    # the port another program has is found on the screen of the address
    HELD=tcp:8000 BY="nginx 5"
    answers enter enter enter enter enter enter enter || echo "a taken port ends the setup"
    case "${SEEN[*]}" in *"$T_setup_addr_title $(tf T_setup_port_used 8000) $T_setup_admin_title"*) ;; *) echo "a taken port is not said where it matters: ${SEEN[*]}" ;; esac
    is "$W_WEB" :8080 "another port for the website"
    # the end: the link in one piece in a narrow window, the password, and that a private address does not do for all
    join_link() { echo "openfsd://192.168.1.5:6810#WEZMT6BNsSrwrFz4NmC_y-2C50NodewLcpB6eJgsGF0"; }
    printf Ab3dEf6hIj9k >"$RUN/admin_pw"
    W_HOST=192.168.1.5
    end=$(setup_summary_text)
    grep -qx 'openfsd://192.168.1.5:6810#WEZMT6BNsSrwrFz4NmC_y-2C50NodewLcpB6eJgsGF0' <<<"$end" || echo "the join link is not on a line of its own"
    grep -qF "$(tf T_setup_done_password Ab3dEf6hIj9k) " <<<"$end" || echo "no password in the summary"
    grep -qF "$(tf T_setup_done_private "$G_WARN" 192.168.1.5 "sudo openfsdctl setup")" <<<"$end" || echo "nothing says that the address is private"
    case $end in *$'\e'*) echo "colour codes in a file" ;; esac
    echo "fsd.example.org leads nowhere yet" >"$RUN/https-why"
    grep -qF "$(tf T_setup_done_no_https "$G_WARN " '' "fsd.example.org leads nowhere yet")" <<<"$(W_HTTPS=caddy W_DOMAIN=fsd.example.org; setup_summary_text)" || echo "HTTPS that does not work is not said"

    # GitHub cannot be reached: that is not "no release", and does not lead to building from source
    I_BUNDLE='' I_SOURCE='' I_REF='' I_VERSION='' I_CHANNEL='' REL_JSON_CACHE='' QUIET=0 LOGF=$wz/log
    rel_json() { return 6; }
    grep -qF "$T_release_no_dns" <<<"$(ins_get_bundle 2>&1)" || echo "no connection is not said"
    [ ! -e "$RUN/why" ] || echo "no connection is taken for no release"
    QUIET=1

    # the firewall: a rule that is there already may be somebody else's; ours are found by their comment
    fw_kind() { echo ufw; }
    ufw() {
        [ "$1 $2" != "show added" ] || { printf '%s\n' "Added user rules:" "ufw allow 22/tcp" "ufw allow 6810/udp" "ufw allow 80/tcp comment 'openfsd'" "ufw allow from 192.0.2.4 to any port 7100 proto udp comment 'openfsd'"; return; }
        echo "$*" >>"$wz/ufw"
    }
    if sed --version >/dev/null 2>&1; then # ufw is on Linux
        is "$(fw_ours | tr '\n' ' ')" "80/tcp 7100/udp@192.0.2.4 " "our rules"
        fw_close 22/tcp; fw_close 80/tcp; fw_close 7100/udp@192.0.2.4
        is "$(tr '\n' '|' <"$wz/ufw")" "delete allow 80/tcp|delete allow proto udp from 192.0.2.4 to any port 7100|" "only our rules are taken out"
        : >"$wz/ufw"
    fi
    fw_open 6810/udp; fw_open 8000/tcp
    is "$(tail -n 1 "$wz/ufw")|$(grep -c 6810 "$wz/ufw")" "allow 8000/tcp comment openfsd|0" "a rule of somebody else's stays theirs"
    # the site in Caddy goes, the operator's own sites stay
    printf 'example.com {\n}\nimport %s\n' "$CADDY_DIR/openfsd.caddy" >"$CADDY_DIR/Caddyfile"; echo x >"$CADDY_DIR/openfsd.caddy"
    caddy_remove
    is "$(tr '\n' ' ' <"$CADDY_DIR/Caddyfile")$(ls "$CADDY_DIR")" "example.com { } Caddyfile" "the site is taken out of Caddy"
) >"$together/wizard" 2>&1 || fail "the setup: $(cat "$together/wizard")"
while read -r l; do fail "the setup: $l"; done <"$together/wizard"

# ---- wizard: cut short, taken back, put aside --------------------------------------------
# What changes a server is carried to its end, or taken back whole: with stand-ins for systemd, Caddy and the firewall
# shellcheck disable=SC2030,SC2031,SC2034,SC2329 # used by the functions of install.sh
lab() { # DIR: a machine of its own there
    top=$1 ETC=$1/etc ENVF=$1/etc/openfsd.env CONF=$1/etc/openfsdctl.conf OLDD=$1/etc/old-server DATA=$1/data SHARE=$1/share CACHE=$1/cache
    BIN=$1/bin/openfsd CTL=$1/bin/openfsdctl CADDY_DIR=$1/caddy DROPIN_DIR=$1/dropin UNIT=$1/unit RUN=$1/run LOGF=$1/log UPD_LOCK=$1/lock
    SVC_USER=$(command id -un) QUIET=1 RUN_LOG='' HAS_SYSTEMD=0 REPO=example/openfsd ARCH=x86_64 UI_ACTIVE=0 HELD=0 TTY_DEV=$1/tty
    mkdir -p "$ETC" "$DATA" "$SHARE" "$RUN" "$1/bin" "$CADDY_DIR" "$DROPIN_DIR"
    is() { [ "$1" = "$2" ] || echo "$3: got '$1', want '$2'"; }
    has() { case $1 in *"$2"*) ;; *) echo "$3: '$1' does not say '$2'" ;; esac; }
    as_root() { "$@"; }
    as_svc() { "$@"; }
    root_fn() { "$@"; }
    id() { echo 0; }
    chown() { :; }
    chgrp() { :; }
    install() { case $1 in -d) mkdir -p "${@: -1}" ;; *) command install "$@" ;; esac; }
    systemctl() { echo "$*" >>"$top/systemctl"; }
    bin_version() { cat "${1:-$BIN}" 2>/dev/null; }
    svc() { :; }
    health() { wait_healthy; }
    wait_healthy() { HEALTH=''; [ "$(cat "$BIN")" != "${BROKEN:-}" ] || HEALTH="it does not start: broken"; [ -z "$HEALTH" ]; }
    ctl_install_file() { :; }
    in_cluster() { return 1; }
    terrain_step() { :; }
}
cut=$together/cut
{
    declare -f lab
    # shellcheck disable=SC2016
    echo 'OPENFSDCTL_SOURCE_ONLY=1 . "$1"; ctl_consts; lab "$2"; QUIET=0'
    # shellcheck disable=SC2016
    echo 'wait_healthy() { : >"$top/waits"; sleep 0.4 || : >"$top/killed"; HEALTH=""; case $(cat "$BIN" "$ENVF") in *v2.2.0* | *PILOTS=7*) HEALTH="it does not start"; return 1 ;; esac; }
        health() { :; }; cfg_begin() { cp "$ENVF" "$top/snap"; CFG_SNAP=$top/snap; }; pre_update_backup() { :; }
        bundle_unpack() { mkdir -p "$top/u/openfsd"; echo v2.2.0 >"$top/u/openfsd/openfsd"; echo "$top/u/openfsd"; }
        bundle_install() { cp "$BIN" "$SHARE/openfsd.prev"; echo v2.1.0 >"$SHARE/openfsd.prev.version"; echo v2.2.0 >"$BIN"; }
        trap "exit 130" INT TERM HUP
        case $3 in update) update_apply x ;; *) held cmd_set OPENFSD_DEMO_PILOTS=7 ;; esac'
} >"$cut"
cut_short() { # update|set: every signal while it waits for the server; it must end with what was there before
    (
        lab "$together/cut-$1"
        echo v2.1.0 >"$BIN"; chmod +x "$BIN"; echo OPENFSD_DEMO_PILOTS=5 >"$ENVF"
        set -m # a process group of its own, as a terminal has it
        bash "$cut" "$PWD/$S" "$top" "$1" >"$top/said" 2>&1 &
        p=$!
        set +m
        for ((i = 0; i < 100; i++)); do [ -e "$top/waits" ] && break; sleep 0.05; done
        for s in INT HUP TERM; do kill -$s -- -$p 2>/dev/null; sleep 0.1; done
        wait $p
        is "$?" 1 "$1, cut short: its status"
        [ ! -e "$top/killed" ] || echo "$1: what it runs is killed"
        is "$(cat "$BIN" "$ENVF" | paste -sd' ' -)" "v2.1.0 OPENFSD_DEMO_PILOTS=5" "$1, cut short: what is left"
        case $(cat "$top/said") in *"$(tf T_update_goes_back v2.2.0 "it does not start" v2.1.0)"*"$(tf T_update_runs_again v2.1.0)"* | *"$(tf T_service_unhealthy_new "it does not start")"*) ;; *) echo "$1, cut short, does not say how it ended: $(cat "$top/said")" ;; esac
        [ $can_int = 0 ] || [ "${BASH_VERSINFO[0]}${BASH_VERSINFO[1]}" -lt 44 ] || has "$(cat "$top/tty")" "$T_common_one_moment" "Ctrl-C during $1"
        [ "$1" = set ] || is "$(conf_or BAD_VERSIONS "")" v2.2.0 "an update that was cut short: the bad version"
    ) >"$together/cut-$1.out" 2>&1
}
can_int=1; [ -z "$(trap -p INT)" ] || can_int=0 # ignored from the start, as in "check.sh &": nobody can catch it then
set -m # else the shell itself ignores Ctrl-C for them
cut_short update &
cut1=$!
cut_short set &
cut2=$!
set +m
for f in set unset 'list_edit add'; do grep -q "held cmd_$f \"" "$S" || fail "Ctrl-C ends cmd_$f before the server is checked"; done
(
    lab "$together/whole"
    shopt -s extglob
    # held: the traps are as they were, the status comes through, and one inside another ends with the outer one
    trap 'echo x' TERM # (INT may be ignored for all of this already, when it runs in the background)
    f() { [ "$HELD" = 1 ] && held true && [ "$HELD" = 1 ] && [ "$(trap -p TERM)" = "trap -- '' SIGTERM" ] && return 4; }
    held f; is "$?|$HELD|$(trap -p TERM)" "4|0|trap -- 'echo x' SIGTERM" "held"
    trap - TERM

    # a backup that fails leaves the one that is there; a folder gets a file with a name; only our own file goes
    printf '%s\n' '#!/bin/sh' '[ "$4" ] || exit 9; echo half >"$4"; [ -z "$FAILS" ] || exit 1' 'if [ -s "$3-wal" ]; then cat "$3" "$3-wal"; else cat "$3"; fi >"$4"' >"$BIN"
    h="SQLite format 3" # how such a file begins
    chmod +x "$BIN"; echo "$h live" >"$DATA/openfsd.db"; echo OPENFSD_DB="$DATA/openfsd.db" >"$ENVF"; mkdir -p "$top/usb" "$DATA/backups"
    for f in "$top/usb/nightly.db" "$DATA/backups/nightly.db"; do
        echo "$h good" >"$f"
        FAILS=1 cmd_backup "$f" 2>/dev/null && echo "a failed backup is called good"
        is "$(cat "$f" 2>/dev/null)|$(ls -A "${f%/*}")" "$h good|nightly.db" "the backup from before, after one that failed"
        (command() { [ "$1" != install ] || { echo half >"${@: -1}"; return 1; }; builtin command "$@"; }; mv() { return 1; }; cmd_backup "$f") 2>/dev/null && echo "a backup that could not be written is called good"
        is "$(cat "$f" 2>/dev/null)|$(ls -A "${f%/*}")" "$h good|nightly.db" "the backup from before, with a full disk"
        cmd_backup "$f"; is "$(cat "$f")|$(ls -A "${f%/*}")" "$h live|nightly.db" "a backup in the place of another"
        rm "$f"
    done
    cmd_backup "$top/usb"; cmd_backup "$top/usb/"
    case $(ls -A "$top/usb") in openfsd-20*.db*) ;; *) echo "a backup into a folder: $(ls -A "$top/usb")" ;; esac
    for f in "$top/none/x.db" "$top/none/" /dev/null; do (cmd_backup "$f") 2>/dev/null && echo "a backup to $f"; done
    [ -c /dev/null ] || echo "a backup takes the place of /dev/null"
    # never in the place of the database, by whatever name, nor of a file that is no backup
    db=$DATA/openfsd.db
    echo OPENFSD_V2_KEY="$DATA/openfsd-v2.key" >>"$ENVF"; echo key >"$DATA/openfsd-v2.key"; echo wal >"$db-wal"; echo "$h kept" >"$db.from-1"; echo a letter >"$top/usb/letter"
    ln -s "$db" "$top/usb/link.db"; ln "$db" "$top/usb/second.db"; ln -s "$DATA" "$top/usb/data"; mkdir -p "$DATA/cluster"
    was=$(cat "$db" "$db-wal" "$db.from-1" "$DATA/openfsd-v2.key" "$ENVF" "$top/usb/letter")
    for f in "$db" "$DATA/backups/../openfsd.db" "$db-wal" "$db-shm" "$db-journal" "$top/usb/link.db" "$top/usb/second.db" "$top/usb/data/openfsd.db" "$top/usb/data/openfsd.db-shm" \
        "$db.from-1" "$DATA/openfsd-v2.key" "$ENVF" "$DATA/cluster/store.db" "$top/usb/letter"; do
        (cmd_backup "$f") >/dev/null 2>&1; is "$?" 2 "a backup in the place of ${f#"$top"/}"
    done
    (cd "$DATA" && cmd_backup openfsd.db) >/dev/null 2>&1 && echo "a backup in the place of the database, from its folder"
    is "$(cat "$db" "$db-wal" "$db.from-1" "$DATA/openfsd-v2.key" "$ENVF" "$top/usb/letter")|$(LC_ALL=C ls "$DATA" | paste -sd' ' -)" "$was|backups cluster openfsd-v2.key openfsd.db openfsd.db-wal openfsd.db.from-1" "what backups must not touch"
    : >"$top/usb/empty"; for f in "$top/usb/empty" "$DATA/mine.db" "$DATA/mine.db" "$top/usb/data/backups/x.db"; do (cmd_backup "$f") 2>/dev/null || echo "no backup to $f"; done
    # copies that are made in the console: whole, in one file
    echo its-wal >"$db.from-1-wal"
    root_fn backup_copy "$db.from-1" "$top/usb/copy.db"; is "$(paste -sd' ' "$top/usb/copy.db")|$(ls "$top/usb" | grep -c new)" "$h kept its-wal|0" "a copy of a database that was put aside"
    if grep -qE 'install .*"\$f" "\$(s|home)' < <(declare -f scr_backup backup_to_computer); then echo "the console copies a database without its -wal"; fi
    # a USB disk or a network folder that knows no owners and no rights
    (
        cp() { case $* in *-p*) return 1 ;; *) command cp "$@" ;; esac; }; chown() { return 1; }; chmod() { return 1; }; install() { case $1 in -d) mkdir -p "${@: -1}" ;; *) return 1 ;; esac; }
        rm -f "$db.from-1-wal"
        root_fn backup_copy "$db.from-1" "$top/usb/fat.db" || echo "the console cannot copy to a disk without owners"
        is "$(cat "$top/usb/fat.db")|$(ls -l "$top/usb/fat.db" | cut -c1-10)" "$h kept|-rw-------" "a copy on a disk without owners"
        root_fn backup_copy "$db.from-1" "$top/usb/bob.db" bob && echo "a copy for somebody who does not get it"
        cmd_backup "$top/usb/fat2.db" || echo "no backup to a disk without owners"
    )
    # beside the database: only the names that we use ourselves are taken
    for f in .bak .bak .1 .old .old; do (cmd_backup "$db$f") 2>/dev/null || echo "no backup to openfsd.db$f"; done
    for f in .before-restore.1 .before-import.1 .new-server.1 .old-server.1 .unused.1 .restore .whole; do echo "$h aside" >"$db$f"; (cmd_backup "$db$f") 2>/dev/null; is "$?|$(cat "$db$f")" "2|$h aside" "a backup to openfsd.db$f"; rm -f "$db$f"; done
    rm -f "$db.bak" "$db.1" "$db.old"
    rm -rf "$db-wal" "$db".from-1* "$DATA/cluster" "$DATA/mine.db" "$DATA/openfsd-v2.key" "${top:?}/usb" "$DATA/backups"; mkdir -p "$top/usb" "$DATA/backups"

    # a database that was kept aside has its last changes in a -wal
    db=$DATA/openfsd.db
    echo kept >"$db.from-1"; echo its-wal >"$db.from-1-wal"
    db_replace "$db" "$db.from-1" "$db.was"
    is "$(paste -sd' ' "$db")|$(cat "$db.was")" "kept its-wal|$h live" "a database that was put aside, back in its place"
    rm -f "$db".*
    # wherever the power goes while another one takes its place, the server that starts then finds a whole database: the old
    # one with its last changes, or the new one. And doing it again ends well, with nothing lost and no second name left
    (
        dead=$top/dead
        c() { # one step; from the cut on nothing happens any more
            [ ! -e "$dead" ] || return 1
            echo x >>"$top/n"; echo "$*" >>"$top/did"
            if [ "$(grep -c . "$top/n")" = "$CUT" ]; then : >"$dead"; return 1; fi
            command "$@"
        }
        cp() { c cp "$@"; }; mv() { c mv "$@"; }; rm() { c rm "$@"; }; ln() { [ $how != nolinks ] && c ln "$@"; }; on_disk() { echo "synced $*" >>"$top/did"; }
        there() { cat "$db" "$db-wal" 2>/dev/null | sort -u | paste -sd, -; }
        again() { command rm -f "$dead"; CUT=0; }
        fresh() { command rm -f "$db"* "$dead" "$top/n" "$top/did"; echo live >"$db"; case $how in wal | damaged) echo last >"$db-wal" ;; esac; was=$(there); }
        echo new >"$top/new"
        for how in whole wal damaged nolinks; do
            export FAILS=''; [ $how != damaged ] || FAILS=1
            for ((i = 1; i < 60; i++)); do
                fresh; CUT=$i; db_replace "$db" "$top/new" "$db.from-1" 2>/dev/null; now=$(there)
                [ -e "$dead" ] || break
                case $now in "$was" | new) ;; live) [ "$how|$(sort -u "$db".from-1* | paste -sd, -)" = "damaged|$was" ] || echo "$how, cut at step $i: the last changes are gone" ;; *) echo "$how, cut at step $i: the server finds '$now'" ;; esac
                again; db_replace "$db" "$top/new" "$db.from-2" || echo "$how, cut at step $i: it cannot be done again"
                is "$(there)|$(cat "$db".from-* | grep -v new | sort -u | paste -sd, -)" "new|$was" "$how, cut at step $i, and done again"
                for f in "$db".*; do [ ! "$f" -ef "$db" ] || echo "$how, cut at step $i: the database has a second name"; done
            done
            is "$now|$(cat "$db".from-1* | sort -u | paste -sd, -)" "new|$was" "$how: another database in its place"
            [ $i -gt 5 ] || echo "$how: only $i steps"
            case $how in wal | nolinks) continue ;; esac # (the way back is the same with them)
            for ((i = 1; i < 60; i++)); do
                fresh; again; db_replace "$db" "$top/new" "$db.from-1"; : >"$top/n"; CUT=$i; db_swap "$db" "$db.from-1" "$db.unused.1" 2>/dev/null; now=$(there)
                [ -e "$dead" ] || break
                case $now in "$was" | new) ;; *) [ "$how:$now" = damaged:live ] || echo "$how, cut at step $i of the way back: the server finds '$now'" ;; esac
            done
            is "$now|$(cat "$db.unused.1")" "$was|new" "$how: the way back"
        done
        how=whole; fresh; again; db_replace "$db" "$top/new" "$db.from-1"
        is "$(grep -E '^(synced|mv)' "$top/did" | sed "s#$DATA#D#g" | paste -sd'|' -)" "synced D/openfsd.db.restore|synced D|mv -f D/openfsd.db.restore D/openfsd.db|synced D" "what is on the disk before the database changes"
        ln "$db" "$db.before-restore.20260101-000000"; case $(backup_list) in *before-restore.2026*) echo "the database itself is listed as a backup" ;; esac
        : >"$top/swapped"
    )
    [ -e "$top/swapped" ] || echo "the tests of a database that is replaced end in the middle"
    ! grep -q 'db_putback\|db_aside' < <(declare -f db_replace live_back restore_swap) || echo "there are moments without a database"
    rm -f "$db".* "$db-wal"

    # back to a version that does not run, also not with the copy from before the update: the live data comes back
    printf '%s\n' '#!/bin/sh' >"$BIN" # (its version is what is in it)
    echo v2.2.0 >"$BIN"; echo v2.1.0 >"$SHARE/openfsd.prev"; chmod +x "$SHARE/openfsd.prev"; echo v2.1.0 >"$SHARE/openfsd.prev.version"
    echo now >"$db"; echo now-wal >"$db-wal"; echo copy >"$DATA/backups/pre-update-v2.1.0-20260101-000000.db"; echo "$DATA/backups/pre-update-v2.1.0-20260101-000000.db" >"$SHARE/$PRE_UPDATE_FILE"
    HAS_SYSTEMD=1
    (
        wait_healthy() { HEALTH=''; [ "$(cat "$BIN")" = v2.2.0 ] || HEALTH="it does not start: db: schema version 9 is newer than this binary (8)"; [ -z "$HEALTH" ]; }
        rollback_try && echo "a rollback to a version that does not run is called good"
        is "$(cat "$BIN")|$(cat "$db" "$db-wal" | paste -sd' ' -)|$(ls "$DATA")" "v2.2.0|now now-wal|backups"$'\n'"openfsd.db"$'\n'"openfsd.db-wal" "the database after a rollback that did not work"
    )
    HAS_SYSTEMD=0
    stat() { now; }
    has "$(back_tells v2.1.0)" "$(tf T_update_back_tells v2.1.0 @ | cut -d@ -f2)" "what a rollback can do to the accounts"
    grep -q 'back_tells "$old"' < <(declare -f cmd_rollback) && grep -q 'back_tells "$prev"' < <(declare -f scr_updates) || echo "a rollback does not say what it can do to the accounts"

    # ... and on a full disk: a program that works is not given up without a way forward, one that does not is
    (
        ln() { return 1; }; cp() { case $3 in *rolledback) echo half >"$3"; return 1 ;; esac; command cp "$@"; }; pre_update_restore() { return 1; }
        full() { echo v2.2.0 >"$BIN"; echo v2.1.0 >"$SHARE/openfsd.prev"; chmod +x "$SHARE/openfsd.prev"; echo v2.1.0 >"$SHARE/openfsd.prev.version"; }
        full; BROKEN=none; rollback_try && echo "a program that works is given up for good"
        is "$(cat "$BIN" "$SHARE/openfsd.prev")|$(ls "$SHARE" | grep -c rolled)" "v2.2.0"$'\n'"v2.1.0|0" "a rollback from a version that works, on a full disk"
        full; BROKEN=v2.2.0; rollback_try || echo "a full disk keeps a broken version in place"
        is "$(cat "$BIN")|$(ls "$SHARE" | grep -c 'rolled\|openfsd.prev')" "v2.1.0|0" "a rollback from a version that does not work, on a full disk"
        # no room for the program itself either
        unset -f ln cp; install() { echo half >"${@: -1}"; return 1; }
        full; rollback_try || echo "a full disk keeps a broken version in place (2)"
        is "$(cat "$BIN" "$SHARE/openfsd.prev")|$(ls "$top/bin" | grep -c new)" "v2.1.0"$'\n'"v2.2.0|0" "a rollback without room for a copy"
        ln() { return 1; }; full; rollback_try && echo "a rollback without any room is called good"
        [ ! -s "$BIN" ] || case $(cat "$BIN") in v2.2.0 | v2.1.0) ;; *) echo "half a program is left: $(cat "$BIN")" ;; esac
    )
    rm -f "$SHARE"/openfsd.*

    # an update whose files do not all fit: the program from before is back, and nothing half is left
    echo v2.1.0 >"$BIN"; chmod +x "$BIN"; rm -f "$SHARE"/openfsd.prev*
    (
        pre_update_backup() { :; }; ensure_user() { :; }; note_not_ours() { :; }; places_taken() { false; }
        bundle_unpack() { mkdir -p "$top/u/openfsd"; echo v2.2.0 >"$top/u/openfsd/openfsd"; echo "$top/u/openfsd"; }
        ctl_install_file() { echo half >"$CTL.new"; return 1; }
        QUIET=0
        out=$(update_apply x 2>&1) && echo "half an update is called good"
        has "$out" "$(tf T_update_not_installed v2.2.0 "$T_update_why_files" v2.1.0)" "why an update was not installed"
        is "$(cat "$BIN")|$(ls "$top/bin" "$SHARE" | grep -c 'new\|prev')" "v2.1.0|0" "the program after half an update"
    )

    # an update that is killed (a power cut, a shutdown that does not wait): the next run finishes it, wherever it was
    {
        declare -f lab
        # shellcheck disable=SC2016
        echo 'OPENFSDCTL_SOURCE_ONLY=1 . "$1"; ctl_consts; lab "$2"; shopt -s extglob
            at() { [ "$1" != "$CUT" ] || kill -9 $$; }; ensure_user() { :; }; note_not_ours() { :; }; places_taken() { false; }; env_file_init() { :; }
            cmd_backup() { echo "SQLite format 3 $(cat "$BIN")" >"$1"; }; on_disk() { :; }; svc() { [ "$(cat "$BIN")" != "$BROKEN" ]; }
            bundle_unpack() { mkdir -p "$top/u/openfsd"; echo v2.2.0 >"$top/u/openfsd/openfsd"; echo "$top/u/openfsd"; }
            case $3 in update) update_apply x ;; settle) update_lock && update_settle ;; esac'
    } >"$together/killed"
    left() { # what is there now: program, bad version, way back, the copy that fits it, and anything half
        printf '%s|%s|%s|%s|%s' "$(cat "$BIN")" "$(conf_or BAD_VERSIONS "")" "$(cat "$SHARE/openfsd.prev" "$SHARE/openfsd.prev.version" 2>/dev/null | paste -sd, -)" \
            "$(sed 's/.*pre-update-\(v[0-9.]*\)-.*/\1/' "$SHARE/pre-update-backup")" "$(ls "$SHARE" "$top/bin" | grep -E 'before|new|unfinished|rolled' | paste -sd, -)"
    }
    old='v2.1.0||v2.0.0,v2.0.0|v2.0.0|' new='v2.2.0||v2.1.0,v2.1.0|v2.1.0|' bad='v2.1.0|v2.2.0|v2.0.0,v2.0.0|v2.0.0|'
    for v in none:"$new" v2.2.0:"$bad"; do for f in "" upd-aside upd-openfsd.prev upd-files upd-program upd-check upd-restarted upd-why upd-back; do
        BROKEN=${v%%:*} CUT=$f want=${v#*:}
        case $BROKEN:$f in none:upd-why | none:upd-back) continue ;; *:upd-aside | *:upd-openfsd.prev | *:upd-files | *:upd-program) want=$old ;; esac
        rm -rf "${SHARE:?}"/* "$top/bin" "$DATA/backups"; mkdir -p "$top/bin" "$DATA/backups"; : >"$CONF"
        echo v2.1.0 >"$BIN"; echo v2.0.0 >"$SHARE/openfsd.prev"; echo v2.0.0 >"$SHARE/openfsd.prev.version"; chmod +x "$BIN" "$SHARE/openfsd.prev"
        echo "$DATA/backups/pre-update-v2.0.0-20260101-000000.db" >"$SHARE/pre-update-backup"; : >"$DATA/backups/pre-update-v2.0.0-20260101-000000.db"
        for i in 1 2 3 4; do : >"$DATA/backups/pre-update-v9.$i.0-20260201-00000$i.db"; done
        BROKEN=$BROKEN CUT=$f bash "$together/killed" "$PWD/$S" "$top" update >/dev/null 2>&1; i=$?
        if [ -n "$f" ]; then
            is "$i|$(ls "$SHARE" | grep -c unfinished)" "137|1" "an update that was killed at $f, and is known"
            BROKEN=$BROKEN CUT='' bash "$together/killed" "$PWD/$S" "$top" settle >"$top/said" 2>&1 || echo "an update that was killed at $f is not finished: $(cat "$top/said")"
        fi
        is "$(left)" "$want" "an update to a version that $([ "$BROKEN" = none ] && echo works || echo "does not work")${f:+, killed at $f}"
        [ "${want%%|*}" = v2.2.0 ] || [ -e "$DATA/backups/pre-update-v2.0.0-20260101-000000.db" ] || echo "the copy that a rollback needs is thrown away"
    done; done 2>/dev/null
    # a shutdown says nothing about the new version; and going back by hand is a way to finish it
    (
        HAS_SYSTEMD=1; systemctl() { [ "$1" != is-system-running ] || echo "$SYS"; }; svc() { :; }; srv_fresh() { :; }; on_disk() { :; }
        printf '%s\n' FROM=v2.1.0 TO=v2.2.0 STEP=check >"$SHARE/update-unfinished"; : >"$CONF"
        echo v2.2.0 >"$BIN"; echo v2.1.0 >"$SHARE/openfsd.prev"; echo v2.1.0 >"$SHARE/openfsd.prev.version"; BROKEN=v2.2.0
        SYS=stopping; update_settle && echo "an update is finished while the machine shuts down"
        is "$(cat "$BIN")|$(conf_or BAD_VERSIONS "")|$(ls "$SHARE" | grep -c unfinished)" "v2.2.0||1" "an update during a shutdown"
        update_check v2.1.0 v2.2.0 && echo "an update is called good while the machine shuts down"
        is "$(cat "$BIN")|$(conf_or BAD_VERSIONS "")|$(ls "$SHARE" | grep -c unfinished)" "v2.2.0||1" "an update that runs when the machine shuts down"
        SYS=running; cmd_rollback --yes 2>/dev/null || echo "no rollback from an update that was cut short"
        is "$(cat "$BIN")|$(conf_or BAD_VERSIONS "")|$(ls "$SHARE" | grep -c unfinished)" "v2.1.0|v2.2.0|0" "a rollback from an update that was cut short"
        # going back is a restart too: not while another member of the core is off, and the one that leads hands over first
        echo v2.2.0 >"$BIN"; echo v2.1.0 >"$SHARE/openfsd.prev"; echo v2.1.0 >"$SHARE/openfsd.prev.version"
        in_cluster() { :; }; cluster_spare_me() { CLUSTER_WHY="member 3 down"; return 1; }; cluster_step_down() { echo "hands over" >>"$top/order"; }; rollback_try() { echo "goes back" >>"$top/order"; }
        rm -f "$top/order"; cmd_rollback --yes >/dev/null 2>&1 && echo "a rollback takes the majority of the core away"
        [ ! -e "$top/order" ] || echo "a rollback while a member is off: $(cat "$top/order")"
        cmd_rollback --yes --force >/dev/null 2>&1; is "$(paste -sd, - <"$top/order")" "hands over,goes back" "a rollback with --force"
        # the same from the console, which says why not
        rm -f "$top/order"; update_lock() { echo locked >>"$top/order"; }; (UI_ACTIVE=1 RUN_LOG=$top/order; sh_rollback v2.2.0 v2.1.0) && echo "a rollback in the console takes the majority of the core away"
        is "$(sed 's/^20[^ ]* //' "$top/order" | paste -sd, -)" "locked,$(tf T_nodecmd_needs_restart "member 3 down")" "a rollback in the console while a member is off"
        cluster_spare_me() { echo asked >>"$top/order"; }; rm -f "$top/order"; sh_rollback v2.2.0 v2.1.0; is "$(paste -sd, - <"$top/order")" "locked,asked,hands over,goes back" "a rollback in the console, in a group"
    )
    # what finishes it by itself takes back nothing that people have worked with, and leaves nothing worse than it was
    (
        HAS_SYSTEMD=1; db=$DATA/openfsd.db; on_disk() { :; }; sleep() { :; }; srv_log() { printf '%b' "$LOG"; }
        ok() { case " $RUNS " in *" $(cat "$BIN"):$(cat "$db") "*) ;; *) return 1 ;; esac; } # PROGRAM:DATABASE that work together
        wait_healthy() { HEALTH=''; ok && return 0; HEALTH=$SICK; [ "$(cat "$BIN"):$(cat "$db")$NEWER" != v2.1.0:live1 ] || HEALTH="it does not start: db: schema version 9 is newer than this binary (8)"; return 1; }
        svc() { echo "$1 $(cat "$BIN")" >>"$top/did"; [ "$1" = stop ] || ok; }
        systemctl() { case $* in *MainPID*) echo MainPID=1 ;; show*) echo "ActiveState=$ACTIVE" ;; reset-failed*) [ "$ACTIVE" != failed ] || ACTIVE=inactive ;; is-active*) [ "$ACTIVE" = active ] ;; esac; }
        journalctl() { case $* in *--list-boots*) printf '%b' "$BOOTS" ;; *--until*-r*) printf '%s' "$BEFORE" ;; *"-b $B1"*) printf '%b' "$LOG1" ;; *"-b $B2"* | *"-b 0"*) printf '%b' "$LOG2" ;; esac; }
        B1=0123456789abcdef0123456789abcdef B2=fedcba9876543210fedcba9876543210
        ran() { printf '2026-12-25T10:00:00.000Z INFO  openfsd %s starting\\nStarted openfsd.service - openfsd.\\n' "$1"; }
        found() { # STEP PROGRAM RUNS [KEY=VALUE...]: this is what the timer finds
            rm -rf "${SHARE:?}"/* "$db"* "$DATA/backups"; mkdir -p "$DATA/backups"; : >"$CONF"; : >"$top/did"
            echo live >"$db"; echo "OPENFSD_DB=$db" >"$ENVF"; echo copy >"$DATA/backups/pre-update-v2.1.0-20260101-000000.db"; echo "$DATA/backups/pre-update-v2.1.0-20260101-000000.db" >"$SHARE/$PRE_UPDATE_FILE"
            echo "$2" >"$BIN"; echo v2.1.0 >"$SHARE/openfsd.prev"; echo v2.0.0 >"$SHARE/openfsd.prev.before"; chmod +x "$BIN" "$SHARE"/openfsd.prev*
            echo v2.1.0 >"$SHARE/openfsd.prev.version"; echo v2.0.0 >"$SHARE/openfsd.prev.version.before"
            printf '%s\n' FROM=v2.1.0 TO=v2.2.0 STEP="$1" AT=1000 BOOT=$B1 "${@:4}" >"$SHARE/$UPD_MARK"
            RUNS=$3 ACTIVE=failed NEWER='' BEFORE=x BOOTS=" -1 $B1 Fri\n  0 $B2 Fri\n" LOG='' LOG1='' LOG2='' SICK="it does not start: port 8000 is used by python3"
        }
        is_now() { is "$(cat "$BIN")|$(cat "$db")|$(conf_or BAD_VERSIONS "")|$(conf_or UPDATE_KIND "")|$(grep -c . "$SHARE/$UPD_MARK" 2>/dev/null | sed 's/[1-9].*/1/')" "$@"; }
        stays='v2.2.0|live||waits|1'
        found files v2.2.0 v2.2.0:live; ACTIVE=active; update_settle; is_now 'v2.2.0|live||updated|' "a new version that runs, whatever was still to be done"
        is "$(cat "$SHARE/openfsd.prev" "$SHARE/openfsd.prev.version" | paste -sd' ' -)|$(cat "$top/did")" "v2.1.0 v2.1.0|" "the way back from it, and restarts"
        found check v2.2.0 '' UP=1; NEWER=1; update_settle; is "$?" 2 "a version that ran, and has a problem now"; is_now "$stays" "a version that ran, and has a problem now"
        has "$(conf_or UPDATE_STATUS "")" "$(tf T_update_waits_problem v2.2.0 @ @ | cut -d@ -f1)$(when "$(now)" | cut -d: -f1)" "what status says of it"
        has "$(conf_or UPDATE_STATUS "")" "$(tf T_update_waits_problem_back v2.2.0 @ "$SICK" v2.1.0 | cut -d@ -f2)" "what status says of it"
        for f in check files; do
            found $f v2.2.0 v2.1.0:live; LOG1=$(ran v2.2.0); update_settle; is_now "$stays" "a version that ran before the machine was started again ($f)"
            found $f v2.2.0 v2.1.0:live; LOG2=$(ran v2.2.0); update_settle; is_now "$stays" "a version that ran after the machine was started again ($f)"
        done
        found check v2.2.0 v2.1.0:live; LOG1='Started openfsd.service - openfsd.\n'; update_settle; is_now "$stays" "a version that ran, with a log that does not name it"
        found check v2.2.0 v2.1.0:live; LOG1=$(ran v2.1.0); update_settle; is_now 'v2.1.0|live|v2.2.0|undone|' "a version that never ran"
        found files v2.2.0 v2.1.0:live; update_settle; is_now 'v2.1.0|live||held|' "a version that was never tried"
        is "$(cat "$SHARE/openfsd.prev" "$SHARE/openfsd.prev.version" | paste -sd' ' -)" "v2.0.0 v2.0.0" "the way back after that"
        found check v2.2.0 v2.1.0:copy; NEWER=1; update_settle; is_now 'v2.1.0|copy|v2.2.0|undone|' "a version that never ran, and changed the database"
        is "$(cat "$db".from-*)" live "its database"
        for f in '' v2.1.0:copy; do found check v2.2.0 "$f"; NEWER=1 BOOTS=" 0 $B2 Fri\n" BEFORE=''; update_settle; is_now "$stays" "a version of which nobody knows whether it ran"; done
        # the version from before does not run either
        found check v2.2.0 ''; NEWER=1; update_settle; is "$?" 2 "neither of the two runs"; is_now "$stays" "neither of the two runs"
        is "$(ls "$DATA")|$(cat "$SHARE/openfsd.prev")" "backups"$'\n'"openfsd.db|v2.1.0" "what is left of the try"
        : >"$top/did"; update_settle; is_now "$stays" "neither of the two runs, an hour later"
        has "$(conf_or UPDATE_STATUS "")" "$(tf T_update_waits_neither v2.2.0 @ "$SICK" v2.1.0 v2.1.0 | cut -d@ -f2)" "what status says of it then"; case $(cat "$top/did") in *v2.1.0*) echo "every hour the version from before is tried again" ;; esac
        RUNS=v2.2.0:live; update_settle; is_now 'v2.2.0|live||updated|' "... and when the problem is gone"
        # cut short again on its way back, with the copy in the place of the database
        found check v2.1.0 v2.1.0:copy WHY=broken ASIDE="$db.from-1"; mv "$db" "$db.from-1"; echo copy >"$db"; update_settle
        is_now 'v2.1.0|copy|v2.2.0|undone|' "a way back that was cut short"
        found check v2.1.0 '' WHY=broken ASIDE="$db.from-1"; mv "$db" "$db.from-1"; echo copy >"$db"; echo v2.2.0 >"$SHARE/openfsd.prev"; update_settle; is_now "$stays" "a way back that was cut short, and does not help"
        is "$(ls "$db"*)" "$db" "the copy that did not help"
        found check v2.1.0 '' WHY=broken ASIDE="$db.from-1"; mv "$db" "$db.from-1"; echo used >"$db"; echo v2.2.0 >"$SHARE/openfsd.prev"; update_settle; is_now "$stays" "a way back that does not help, after people worked with it"
        is "$(cat "$db".unused.*)" used "what people did with the copy"
        found check v2.1.0 v2.1.0:copy WHY=broken ASIDE="$db.from-1"; ln "$db" "$db.from-1"; NEWER=1; update_settle; is_now 'v2.1.0|copy|v2.2.0|undone|' "a way back that was cut short before the copy was in its place"
        is "$(cat "$db".from-*)" live "the database that the update left"
        # the old version ran since, and has a problem now: that is not the update's, and nobody says that it runs
        for f in check files; do
            found $f v2.1.0 '' WHY=broken; LOG2=$(ran v2.1.0); out=$(QUIET=0; update_settle 2>&1); is_now "v2.1.0|live|$([ $f = files ] || echo v2.2.0)|$([ $f = files ] && echo held || echo undone)|" "the old version, which ran and has a problem now ($f)"
            has "$out" "port 8000 is used by python3" "what is said of it ($f)"; case $out in *"$(tf T_update_runs_again v2.1.0)"*) echo "a server that is down is said to run ($f)" ;; esac
        done
        found check v2.1.0 v2.1.0:copy WHY=broken; NEWER=1 LOG1=$(ran v2.1.0); update_settle; is_now 'v2.1.0|copy|v2.2.0|undone|' "the old version, which ran when the update began and cannot read the database now"
        found check v2.1.0 v2.2.0:live WHY=broken; NEWER=1 LOG1=$(ran v2.1.0) LOG2=$(ran v2.2.0); echo v2.2.0 >"$SHARE/openfsd.prev"; update_settle; is_now 'v2.2.0|live||updated|' "... and people worked with the new one"
        # a rollback by hand to a version that does not run either, from one that did not: the live data comes back too
        for f in 1 ''; do
            found check v2.2.0 '' UP=1; [ -n "$f" ] || rm "$SHARE/$UPD_MARK"
            NEWER=1; out=$(QUIET=0; rollback_try 2>&1) && echo "a rollback that did not help is called good"
            is "$(cat "$BIN" "$SHARE/openfsd.prev" "$db" | paste -sd' ' -)|$(conf_or BAD_VERSIONS "")|$(ls "$db"*)|$(upd_mark UP)$(upd_mark WHY)" "v2.2.0 v2.1.0 live||$db|${f:+neither}" "a rollback that did not help${f:+, after an update that was cut short}"
            has "$out" "$(tf T_update_back_same v2.1.0 v2.2.0 "$SICK" v2.2.0)" "what it says"
        done
        # nobody knows whether it ran: then nobody says that it did not
        found files v2.2.0 v2.1.0:live; BOOTS=" 0 $B2 Fri\n" BEFORE=''; out=$(QUIET=0; update_settle 2>&1); is_now 'v2.1.0|live||held|' "a version that was not put in place completely"
        case "$out $(conf_or UPDATE_STATUS "")" in *"$(tf T_update_incomplete_never_ran v2.2.0 v2.1.0)"* | *"$T_update_why_not_run"*) echo "it says that a version never ran, and does not know: $out" ;; esac; has "$out" "$(tf T_update_incomplete v2.2.0 v2.1.0)" "what is known of it"
        # somebody stopped it; the others of the network are away
        for f in check files; do found $f v2.2.0 v2.2.0:live; ACTIVE=inactive; update_settle; is "$?" 2 "a server that somebody stopped"; is_now "$stays" "a server that somebody stopped"; is "$(cat "$top/did")" "" "a server that somebody stopped is started"; done
        found check v2.2.0 v2.1.0:live; srv_halt; update_settle; is "$?" 2 "a server that failed, and that somebody stopped"; is_now "$stays" "a server that failed, and that somebody stopped"; is "$(cat "$top/did")" "stop v2.2.0" "a server that failed, and that somebody stopped, is started"
        found check v2.1.0 v2.1.0:live WHY=broken; ACTIVE=active; (upd_running() { :; }; srv_halt); is "$(upd_mark STOPPED)" "" "who writes into the record of an update that goes on"
        srv_halt; ACTIVE=inactive; update_settle; is "$?" 2 "a server that somebody stopped on its way back"; is_now 'v2.1.0|live||waits|1' "a server that somebody stopped on its way back"; is "$(cat "$top/did")" "stop v2.1.0"$'\n'"stop v2.1.0" "a server that somebody stopped on its way back is started"
        # ... and one that we stopped ourselves on the way back is not one of those
        found check v2.1.0 v2.1.0:copy WHY=broken STOPPED=1; NEWER=1; (db_replace() { exit; }; update_settle); is "$(upd_mark STOPPED)" "" "who stopped it, once we do"; ACTIVE=inactive; update_settle; is_now 'v2.1.0|copy|v2.2.0|undone|' "a way back that was cut short while the server was stopped for it"
        ! grep -q 'svc stop' < <(declare -f cmd_stop sh_stop pre_update_restore live_back) || echo "somebody stops the server, and nobody knows who"
        found aside v2.1.0 v2.1.0:live; ACTIVE=inactive; update_settle; is_now 'v2.1.0|live||held|' "a stopped server on the old version"; is "$(cat "$top/did")" "" "a stopped server is started"
        for f in "not registered with the core yet" "edge: not registered with a core" "it lost the core and tries to reach it again" "it reaches no core server that leads" "cluster: no leader known (read-only)"; do
            found check v2.2.0 v2.1.0:live; ACTIVE=active SICK=$f; update_settle; is_now "$stays" "a server on its own: $f"
            has "$(conf_or UPDATE_STATUS "")" "$(tf T_update_waits_others_back v2.2.0 v2.2.0 v2.1.0)" "what to do when it stays like that"
        done
        found check v2.2.0 v2.1.0:live; in_cluster() { :; }; is_witness() { false; }; SICK="it does not start: it took too long to start"
        LOG='x INFO  openfsd v2.2.0 starting\nx INFO  cluster: waiting for a leader with a majority (none yet)\nx INFO  openfsd v2.2.0 starting\n'; update_settle; is_now "$stays" "a member that waits for the others"
        LOG+='x ERROR cluster: storage failed\n'; health_others && echo "a broken member is taken for one that waits"
        in_cluster() { return 1; }
        # the timer ends well when there is nothing to do; "update" by hand goes on from there
        installed() { :; }; found check v2.2.0 '' UP=1; (cmd_auto_update) || echo "the timer's run fails while an update waits"
        is "$(update_lock() { :; }; bundle_unpack() { mkdir -p "$top/u/openfsd"; echo v2.3.0 >"$top/u/openfsd/openfsd"; echo "$top/u/openfsd"; }; pre_update_backup() { :; }; update_swap() { echo "$2 $3"; }; update_apply x)" "v2.2.0 v2.3.0" "another update after one that waits"
        # the question before a rollback, and an update that ends while it is open
        found check v2.2.0 "v2.2.0:live v2.1.0:live v2.0.0:live" UP=1; upd_end; ACTIVE=active; update_lock() { :; }
        ask_first() { echo v2.1.0 >"$BIN"; echo v2.0.0 >"$SHARE/openfsd.prev"; echo v2.0.0 >"$SHARE/openfsd.prev.version"; }
        (cmd_rollback) 2>/dev/null && echo "a rollback that nobody agreed to"; is "$(cat "$BIN")" v2.1.0 "a rollback one version further than the question said"
        (sh_rollback v2.2.0 v2.1.0) 2>/dev/null && echo "a rollback in the console that nobody agreed to"; is "$(cat "$BIN")" v2.1.0 "a rollback in the console one version further"
        (sh_rollback v2.1.0 v2.0.0) || echo "the rollback that somebody agreed to does not go on"; is "$(cat "$BIN")" v2.0.0 "a rollback in the console"
        grep -q 'sh_rollback "$cur" "$prev"' < <(declare -f scr_updates) || echo "the console does not say which versions the question was about"
        # the installer over a damaged program, with the way back gone
        found files v2.2.0 v2.2.0:live; : >"$BIN"; rm "$SHARE/openfsd.prev"; is_set_up() { :; }; legacy_settle() { :; }; legacy_scan() { LG_N=0; }; bundle_install() { echo v2.2.0 >"$BIN"; }; echo x >"$RUN/bundle"
        (update_settle); is_now '|live||waits|1' "a damaged program without a way back"
        ins_install || echo "the installer does not repair a server with an unfinished update"; is_now 'v2.2.0|live|||' "a repair by the installer"
        found check v2.2.0 "v2.2.0:live v2.1.0:live"; : >"$BIN"; ins_install; is_now 'v2.2.0|live|||' "a repair by the installer, with a way back"; is "$(cat "$top/did")" "" "the version from before runs in between"
        : >"$top/settled"
    ) 2>/dev/null
    [ -e "$top/settled" ] || echo "the tests of an update that is finished by itself end in the middle"
    rm -rf "${SHARE:?}"/* "$DATA/openfsd.db"*; : >"$CONF"
    # what it goes by: when the update began, and that the new version came up
    (HAS_SYSTEMD=1; on_disk() { :; }; upd_begin v1 v2; case $(upd_mark AT) in [1-9]*) ;; *) echo "nobody knows when an update began" ;; esac; grep -q '^BOOT=' "$SHARE/$UPD_MARK" || echo "nobody knows in which start of the machine an update began")
    grep -q 'svc restart 2> */dev/null || upd_step UP 1' < <(declare -f update_swap) || echo "nobody knows whether the new version came up"
    rm -f "$SHARE/$UPD_MARK"
    (update_settle() { echo settles; exit; }; is "$(installed() { :; }; cmd_auto_update)" settles "what the timer's run begins with")
    grep -q '"TimeoutStopSec=[1-3][0-9]"' < <(declare -f write_units) || echo "a shutdown waits for an update"
    rm -rf "${SHARE:?}"/*

    # what goes on after us has neither the lock nor the pipe of held
    (
        fds() { apart bash -c '{ : >&9; } 2>/dev/null && printf lock; { : >&"$1"; } 2>/dev/null && printf pipe; echo .' x "$HELD_FD"; }
        exec 9>"$top/l"; try() { (fds); }
        is "$(held try)" . "what a program that goes on after us still has"
        is "$(grep -c apart < <(declare -f legacy_process_start legacy_back))" 3 "older servers are started apart"
    )
    if have flock; then
        # (sleep has the pipe, so the watcher does not see that we are gone)
        { bash -c 'OPENFSDCTL_SOURCE_ONLY=1 . "$1"; ctl_consts; UPD_LOCK=$2 TTY_DEV=$3; update_lock; b() { sleep 2 9>&- & kill -9 $$; }; held b' x "$PWD/$S" "$top/l2" "$top/tty"; } >/dev/null 2>&1
        flock -n "$top/l2" true || echo "held's watcher keeps the lock"
    fi

    # the installer on a server that is newer than its channel, or went back from what is there
    installed() { :; }
    ch() { REL_JSON_AT='' REL_JSON_CACHE=$(rels "$@"); }
    newer() { rm -f "$RUN/keep" "$RUN/bundle"; I_BUNDLE='' I_SOURCE='' I_REF='' I_VERSION='' I_CHANNEL=''; ins_get_bundle >/dev/null 2>&1; printf '%s|%s|%s' $? "$(cat "$RUN/bundle" 2>/dev/null)" "$(cut -c1-60 "$RUN/keep" 2>/dev/null)"; }
    (
        as_root() { case $1 in bash) printf %s "${3##* }" ;; *) "$@" ;; esac; } # where it would download to
        echo v2.1.0-rc.1 >"$BIN"; : >"$CONF"
        ch v2.0.0; is "$(newer)" "0||$(tf T_release_ahead v2.1.0-rc.1 stable v2.0.0 | cut -c1-60)" "the installer does not go back to an older release"
        ch v2.0.0 v2.1.0; is "$(newer)" "0|$CACHE/v2.1.0|" "the installer on a server with an older version"
        echo BAD_VERSIONS=v2.1.0 >"$CONF"; case $(newer) in "0||$(tf T_release_refused v2.1.0 v2.1.0 | cut -c1-60)") ;; *) echo "the installer brings a version this server went back from: $(newer)" ;; esac
        echo source-beta >"$BIN"; case $(newer) in "0||$(tf T_install_from_source_stays source-beta v2.0.0 | cut -c1-60)") ;; *) echo "the installer over a build from source: $(newer)" ;; esac
        echo v2.0.0 >"$BIN"; BROKEN=v2.0.0; ch v2.0.0; is "$(newer)" "0|$CACHE/v2.0.0|" "the installer on a server that does not start puts its version in place again"
    )
    BROKEN='' && echo v2.1.0 >"$BIN"
    # ... with --version: what "update --version" asks counts here too, before anything is downloaded
    (
        rel_list() { printf 'v2.0.0\t1\t\nv2.1.0\t2\t\nv2.3.0\t3\tv2.2.0\n'; }; rel_ask() { :; }; as_root() { case $1 in bash) echo loads >&2 ;; *) "$@" ;; esac; }
        by_name() { I_BUNDLE='' I_SOURCE='' I_REF='' I_VERSION=$1; (ins_get_bundle) 2>&1; }
        has "$(by_name v2.0.0)" "$(tf T_update_older v2.0.0 v2.1.0 v2.0.0 v2.0.0)" "the installer, asked for an older version"
        case $(by_name v2.0.0; by_name v2.3.0) in *loads*) echo "the installer takes a version that cannot follow this one" ;; esac
        has "$(by_name v2.1.0)" loads "the installer, asked for the version that is here"
        # a damaged program: the version it was, over it; and it does not take the place of the way back
        : >"$BIN"; echo v2.1.0 >"$SHARE/VERSION"; echo 'EnvironmentFile=-/etc/openfsd/openfsd.env' >"$UNIT"
        rm -f "$RUN/keep"; I_VERSION=''; ins_newer 2>/dev/null; is "$REL_TAG|$(ls "$RUN" | grep -c keep)" "v2.1.0|0" "the installer over a damaged program"
        DATA=$top/none
        places_taken && echo "our own program, damaged, is taken for an older server's"
        echo v2.0.0 >"$SHARE/openfsd.prev"; ensure_user() { :; }; ctl_install_file() { :; }; as_root() { "$@"; }
        bundle_unpack() { mkdir -p "$top/u/openfsd"; echo v2.1.0 >"$top/u/openfsd/openfsd"; echo "$top/u/openfsd"; }
        bundle_install x 2>/dev/null; is "$(cat "$BIN" "$SHARE/openfsd.prev" | paste -sd' ' -)" "v2.1.0 v2.0.0" "a damaged program that was replaced"
        # ... also one that can still say which version it is
        bin_version() { head -n 1 "${1:-$BIN}"; }; legacy_settle() { :; }; echo x >"$RUN/bundle"
        bundle_unpack() { mkdir -p "$top/u/openfsd"; printf 'v2.1.0\nwhole\n' >"$top/u/openfsd/openfsd"; echo "$top/u/openfsd"; }
        printf 'v2.1.0\nhal' >"$BIN"; ins_update 2>/dev/null; is "$(paste -sd' ' "$BIN")" "v2.1.0 whole" "a damaged program that says its version"
        rm -rf "$UNIT" "${SHARE:?}"/*
    )
    grep -q 'was=$(bin_version) && \[ -n "$was" \] && health' < <(declare -f cmd_install) || echo "a damaged program is updated, not replaced"
    echo v2.1.0 >"$BIN"
    is "$(STOP_NOTE=nothing STOP_WAS=v2.1.0; stop_note 2>&1; echo v2.2.0 >"$BIN"; stop_note 2>&1)" "nothing"$'\n'"$(tf T_setup_failed_stopped_updated v2.1.0 v2.2.0)" "what the installer says when it is stopped"
    echo v2.1.0 >"$BIN"

    # Caddy: settings it does not accept leave the operator's file alone
    HAS_SYSTEMD=1
    caddy() { printf '%s\n' '{"level":"info"}' 'Error: ambiguous site definition: fsd.example.org' >&2; return "$NO"; }
    systemctl() { echo "$*" >>"$top/systemctl"; case $* in 'is-enabled '*) echo "$EN" ;; 'is-active caddy') echo "$AC" ;; esac; }
    printf 'fsd.example.org {\n}\n' >"$CADDY_DIR/Caddyfile"
    EN=enabled AC=active NO=1
    caddy_setup fsd.example.org 8000 >/dev/null && echo "settings that Caddy does not accept are called good"
    is "$(paste -sd' ' "$CADDY_DIR/Caddyfile")|$(ls "$CADDY_DIR")" "fsd.example.org { }|Caddyfile" "Caddy's settings after it refused ours"
    has "$HTTPS_WHY" "$(tf T_firewall_caddy_refuses "$CADDY_DIR/Caddyfile" "ambiguous site definition: fsd.example.org")" "why Caddy refuses"
    # HTTPS switched off, and that undone: Caddy starts at boot again, and we still know that it is ours
    echo "import $CADDY_DIR/openfsd.caddy" >"$CADDY_DIR/Caddyfile"; echo site >"$CADDY_DIR/openfsd.caddy"; printf '%s\n' HTTPS=caddy CADDY=ours >"$CONF"
    : >"$top/systemctl"
    setup_keep; caddy_remove; : >"$top/systemctl"; setup_undo
    is "$(ls "$CADDY_DIR" | paste -sd' ' -)|$(grep caddy "$top/systemctl" | paste -sd'|' -)" "Caddyfile openfsd.caddy|enable caddy|reload-or-restart caddy" "HTTPS switched off, and undone"
    # HTTPS set up the first time, which installs Caddy, and that undone
    rm -f "$CADDY_DIR"/*; : >"$CONF"; EN='' AC=inactive NO=0
    (
        have() { [ "$1" != caddy ] || [ -e "$top/caddy-is-here" ]; }
        caddy_install() { : >"$top/caddy-is-here"; printf ':80 {\n root * /usr/share/caddy\n}\n' >"$CADDY_DIR/Caddyfile"; }
        setup_keep; caddy_setup fsd.example.org 8000 >/dev/null || echo "Caddy is not set up: $HTTPS_WHY"
        : >"$top/systemctl"; setup_undo
    )
    is "$(ls "$CADDY_DIR")|$(sed -n 1p "$CADDY_DIR/Caddyfile")|$(cat "$CONF")|$(grep caddy "$top/systemctl" | paste -sd'|' -)" "Caddyfile|:80 {|CADDY=ours|disable caddy|stop caddy" "HTTPS set up, and undone"
    HAS_SYSTEMD=0

    # the firewall: closed is only what a finished setup made needless; what a failed one opened is closed again
    firewall-cmd() {
        local a l=$top/fw
        for a in "$@"; do case $a in
            --query-port=*) grep -qxF -- "${a#*=}" "$l"; return ;;
            --add-port=*) echo "${a#*=}" >>"$l" ;;
            --remove-port=*) grep -vxF -- "${a#*=}" "$l" >"$l.n"; mv "$l.n" "$l" ;;
            esac; done
    }
    fw_kind() { echo firewalld; }
    open() { LC_ALL=C sort "$top/fw" | paste -sd' ' -; }
    fw_now() { printf '%s\n' 6810/udp 8000/tcp >"$top/fw"; printf '%s\n' FIREWALL_PORTS=6810/udp,8000/tcp >"$CONF"; echo OPENFSD_HTTP_ADDR=:8000 >"$ENVF"; }
    fw_now; setup_keep
    fw_ports >"$RUN/ports-before"; echo OPENFSD_HTTP_ADDR=:8080 >"$ENVF"
    sa_firewall >/dev/null; is "$(open)" "6810/udp 8000/tcp 8080/tcp" "the firewall before a setup is through"
    setup_undo; is "$(open)|$(cat "$CONF")" "6810/udp 8000/tcp|FIREWALL_PORTS=6810/udp,8000/tcp" "the firewall after a setup that failed"
    echo OPENFSD_HTTP_ADDR=:8080 >"$ENVF"; sa_firewall >/dev/null; sa_fw_close; is "$(open)|$(cat "$CONF")" "6810/udp 8080/tcp|FIREWALL_PORTS=6810/udp,8080/tcp" "the firewall after a setup that worked"
    # 80 and 443, opened for a Caddy that then refused
    fw_now; setup_keep; W_FIREWALL=1 W_DOMAIN=x W_WEB=:8000 W_MIGRATE=''
    (caddy_setup() { HTTPS_WHY=no; return 1; }; sa_https) >/dev/null; is "$(open)" "443/tcp 6810/udp 80/tcp 8000/tcp" "the firewall, for HTTPS"
    rm -f "$RUN/setup-open" "$RUN/ports-before"; sa_fw_close; is "$(open)|$(cat "$CONF")" "6810/udp 8000/tcp|FIREWALL_PORTS=6810/udp,8000/tcp" "the firewall after HTTPS was refused"
    # the same in a move from an older server
    fw_now; mkdir -p "$OLDD"; printf 'stamp\t1\n' >"$OLDD/parts"; : >"$RUN/old-stopped"
    keep_files "$ENVF" "$CONF"; echo OPENFSD_HTTP_ADDR=:8085 >"$ENVF"; sa_firewall >/dev/null
    is "$(open)" "6810/udp 8000/tcp 8085/tcp" "the firewall in a move"
    (legacy_undo) >/dev/null 2>&1; is "$(open)|$(cat "$CONF" "$ENVF" | paste -sd' ' -)" "6810/udp 8000/tcp|FIREWALL_PORTS=6810/udp,8000/tcp OPENFSD_HTTP_ADDR=:8000" "the firewall after a move that failed"
    fw_kind() { echo none; }

    # a setup: nothing of an earlier try counts, needless ports go at its very end, and it does not run beside an update
    (
        steps_run() { ls "$RUN"; : >"$RUN/ports-before"; return "$NO"; }
        setup_keep() { :; }; setup_why() { :; }; setup_undo() { :; }; sa_fw_close() { echo closes; }; hostname() { echo x; }
        W_MIGRATE='' W_HTTPS=none W_FIREWALL=1 W_ASK_PW=0 NO=0
        for f in https-none https-why site-why ports-before now; do : >"$RUN/$f"; done
        is "$(setup_apply | grep -xE 'https-none|https-why|site-why|ports-before|now|closes' | paste -sd' ' -)" closes "a setup after another one"
        NO=1; is "$(setup_apply | grep -x closes)" "" "ports are closed by a setup that failed"
        if have flock; then
            (flock 8; : >"$top/has-it"; sleep 3) 8>"$UPD_LOCK" & p=$!
            for ((i = 0; i < 40; i++)); do [ -e "$top/has-it" ] && break; sleep 0.05; done
            update_lock 1 && echo "two updates at a time"
            update_lock() { return 1; }
            setup_apply && echo "a setup during an update"
            is "$SETUP_WHY" "$UPDATE_BUSY." "why a setup does not start"
            pkill -P $p 2>/dev/null; kill $p 2>/dev/null
        fi
    )
    for f in cmd_restore cmd_uninstall setup_apply ins_install ins_update cmd_migrate_legacy cmd_legacy_rollback; do grep -q 'update_lock 60' < <(declare -f $f) || echo "$f runs beside an update"; done
    is "$(update_lock 1 && update_unlock && update_lock 1 && echo "$UPD_LOCKED")" "$(have flock && echo 1)" "the lock, twice"

    # HTTPS switched off: the website is for everybody again, not for a Caddy that is gone
    web() { for v in "${!W_@}"; do unset "$v"; done; W_HTTPS=$1; wiz_defaults 203.0.113.10; echo "$W_WEB"; }
    printf '%s\n' OPENFSD_HTTP_ADDR=127.0.0.1:8001 OPENFSD_V2_PUBLIC_HOST=fsd.example.org >"$ENVF"; echo HTTPS=caddy >"$CONF"
    hostname() { echo x; }
    is "$(web none)" :8001 "the website without the HTTPS it had"
    echo HTTPS=none >"$CONF"; is "$(web none)" 127.0.0.1:8001 "a website behind the operator's own web server"

    # /tmp in which no program can run
    PROG_TMP=$top/elsewhere; mkdir "$PROG_TMP"
    f=$(prog_dir x); case $f in "$RUN/x.$$."*) ;; *) echo "programs run from $f" ;; esac
    f=$(chmod() { case $2 in "$RUN"/*) command chmod 0600 "$2" ;; *) command chmod "$@" ;; esac; }; prog_dir x); case $f in "$PROG_TMP/x.$$."*) ;; *) echo "where /tmp is noexec, programs run from '$f'" ;; esac
    is "$(ls "$RUN" | grep -c '^x')" 1 "folders for programs that are left"
    : >"$top/through"
    exit 0
) >"$together/whole.out" 2>&1 || fail "the tests of whole databases did not run to their end"
[ -e "$together/whole/through" ] || fail "the tests of what must not be cut in half end in the middle: $(tail -n 2 "$together/whole.out")"
wait $cut1 $cut2
for f in whole cut-update cut-set; do while IFS= read -r l; do fail "what must not be cut in half: $l"; done <"$together/$f.out"; done
t_eq "$(umask 077; bash -c 'OPENFSDCTL_SOURCE_ONLY=1 . "$1"; run_dir() { :; }; main --version >/dev/null; umask' bash "$S")" 0022 "the rights of new files, whoever runs it"
grep -nE 'mapfile (-[a-z]+ )*-d|\$\{[a-z_]+@[A-Z]\}|wait -[np]|EPOCHSECONDS' "$S" && fail "needs a newer bash than 4.2"

# ---- working files: secrets among them, so nothing stays --------------------------------
(
    mine=$(mktemp -d) && echo keep >"$mine/file" || exit 1
    RUN=$mine run_clean
    [ -e "$mine/file" ] || { echo "run_clean deletes a directory that is not one of ours"; exit 1; }
    rm -rf "${mine:?}"
    unset RUN
    run_dir && first=$RUN && echo secret >"$RUN/admin_pw" && run_dir && [ "$RUN" = "$first" ] || { echo "run_dir makes a second one"; exit 1; }
    run_dir new && [ "$RUN" != "$first" ] && [ ! -e "$first" ] || { echo "run_dir new keeps the one before"; exit 1; }
    legacy_export_with() { echo PGPASSWORD=x >"$3" && : >"$3.local" && return 3; }
    legacy_export 0 "$RUN/out"
    [ $? = 3 ] && [ -z "$(ls "$RUN")" ] || { echo "the password of the old database stays in a file"; exit 1; }
    last=$RUN
    run_clean
    [ ! -e "$last" ] && [ -z "${RUN:-}" ] || { echo "run_clean leaves files"; exit 1; }
    [ -d /proc/self ] || exit 0
    dead=$(bash -c 'echo $$') # what a killed one left goes, what one that runs has stays
    mkdir -p "/tmp/openfsdctl-run.$dead.check" "/tmp/openfsdctl-run.$PPID.check"
    run_dir
    [ ! -e "/tmp/openfsdctl-run.$dead.check" ] && [ -e "/tmp/openfsdctl-run.$PPID.check" ] || { echo "run_dir: a killed run's files stay, or a running one's go"; exit 1; }
    rmdir "/tmp/openfsdctl-run.$PPID.check"
    run_clean
) >"${TMPDIR:-/tmp}/ctl-check.$$" 2>&1 || fail "working files: $(cat "${TMPDIR:-/tmp}/ctl-check.$$")"
rm -f "${TMPDIR:-/tmp}/ctl-check.$$"
n=$(grep -c 'RUN=.*mktemp -d' "$S")
t_eq "$n" 1 "working directories made in one place (run_dir)"
grep -q "legacy_undo; run_clean' EXIT" "$S" || fail "the working files are not deleted at the end"

# ---- network: several servers, with stand-ins for ssh and the servers ---------------------
# shellcheck disable=SC2034,SC2030,SC2031 # used by the functions of install.sh
(
    net=$together/net
    mkdir "$net"
    QUIET=1 RUN_LOG=$net/log LOGF=/dev/null RUN=$net HAS_SYSTEMD=1 ENVF=$net/env CONF=$net/conf ETC=$net FLEET=$net/fleet.conf
    CACHE=$net/cache XDG_CACHE_HOME=$net/cache HOME=$net OPENFSD_SSH_KEY=''
    ui_glyphs; NO_COLOR=1 ui_colors
    terrain_nodes() { echo "$*" >"$net/terrain"; } # who is to have the file; the rest is tested with the terrain
    as_root() { "$@"; }
    is() { [ "$1" = "$2" ] || echo "$3: got '$1', want '$2'"; }
    has() { case $1 in *"$2"*) ;; *) echo "$3: '$1' has no '$2'" ;; esac; }

    # a relay has no web server: its log says whether the core knows it
    echo OPENFSD_ROLE=relay >"$ENVF"
    systemctl() { :; }
    readyz() { echo "a relay is asked for /readyz" >&2; return 1; }
    srv_log() { printf '%b' "$LOG"; }
    start='x INFO  openfsd v2 starting\n' up='x INFO  ctl: edge 5 registered with the core (term 2)\n' gone='x WARN  ctl: edge 5 lost the core; the data plane carries on\n'
    LOG=$start$up; health || echo "a relay the core knows is not healthy: $HEALTH"
    LOG=''; health || echo "a relay with an old log is not healthy: $HEALTH"
    LOG=$start$up$start; health && echo "a relay that was just started is healthy"
    LOG=$start$up$gone; health && echo "a relay without its core is healthy"
    has "$HEALTH" "$T_service_core_lost" "the health of a relay"
    # an edge the core does not know (jq: false // true is true)
    echo OPENFSD_ROLE=edge >"$ENVF"
    readyz() { echo '{"ready":true,"roles":{"registered":false}}'; }
    health && echo "an edge that is not registered is healthy"

    # a witness that is cut off from the others is not well
    printf 'OPENFSD_CLUSTER_ID=x\nOPENFSD_CLUSTER_NODE_ID=3\nOPENFSD_CLUSTER_PEERS=1@a#k,3@c#k/witness\n' >"$ENVF"
    ocluster() { [ -z "$SAYS" ] || echo "$SAYS"; }
    SAYS='{"leader":2}'; health || echo "a witness that hears the leader is not healthy: $HEALTH"
    SAYS='{"leader":0}'; health && echo "a witness that is cut off is healthy"; has "$HEALTH" "$T_service_no_core_leads" "a witness that is cut off"
    SAYS=''; health && echo "a witness that says nothing is healthy"
    unset -f ocluster

    # A pretended group: node_ctl answers for its members. LEAD leads, IN are the members, AWAY those that do not answer; JUST:
    # the one that stopped a moment ago. The others still count it as connected then, and only its last answer gets older
    row() { printf 'node\t%s\troot@%s\t%s\t%s\t%s\t-\t%s\t%s\t%s\tv-%s\tc-%s\n' "$1" "$1" "$2" "$1.example.org" "$3" "$4" "$5" "$6" "$1" "$1"; }
    fleet() { { printf 'serial\t7\nnetwork\ttest\n'; cat; } >"$FLEET"; }
    log() { echo "$*" >>"$net/said"; }
    : >"$net/slept"; sleep() { echo "$1" >>"$net/slept"; }
    did() { tr '\n' ';' <"$net/did"; : >"$net/did"; : >"$net/said"; }
    ago() { echo $(($(grep -c . "$net/slept") * 1000 + 400)); } # since JUST stopped
    node_ctl() {
        local n=$1; shift
        case " $DOWN " in *" $n "*) return 255 ;; esac
        case "$*" in
        health) ;;
        facts) printf 'cluster_leader=%s\ncluster_writable=true\nhealthy=1\n' "$(cat "$net/lead")" ;;
        "cluster status"*) [ "$MUTE" = 0 ] || return 1; jq -n --arg in "$(cat "$net/in")" --arg lead "$(cat "$net/lead")" --arg away " $AWAY " --arg just "$JUST" --argjson old "$(ago)" '{leader: ($lead | tonumber), members: ($in | split(" ") | map(. as $i | {id: tonumber, raft: "voter", addr: "10.0.0.\(.):7100", connected: ($away | contains(" \($i) ") | not), last_ack_ms: (if $i == $just then $old else 90 end)}))}' ;;
        "get OPENFSD_CLUSTER_PEERS") [ "$MUTE" = 0 ] || return 255; cat "$net/peers" ;;
        "set --no-restart OPENFSD_CLUSTER_PEERS="*) echo "$n peers ${3#*=}" >>"$net/did" ;;
        "cluster transfer "*) echo "$n $*" >>"$net/did"; [ "$STUCK" = 1 ] || echo "$3" >"$net/lead" ;;
        "cluster remove "*) echo "$n $*" >>"$net/did"; [ "$KEEP" = 0 ] || return 1; tr ' ' '\n' <"$net/in" | grep -vx "$3" | paste -sd' ' - >"$net/in.new"; mv "$net/in.new" "$net/in" ;;
        *) echo "$n ${*%%@*}" >>"$net/did" ;;
        esac
    }
    node_there() { case " $DOWN " in *" $1 "*) return 1 ;; esac; }
    group() { echo "$1" >"$net/lead"; echo "$2" >"$net/in"; : >"$net/did"; DOWN='' AWAY='' JUST='' STUCK=0 KEEP=0 MUTE=0; echo "1@a#k,2@b#k,3@c#k,3@d#k/voter" >"$net/peers"; }
    { row a all 1 1 voter 10.0.0.1:7100; row b all 2 2 voter 10.0.0.2:7100; } | fleet
    group 1 "1 2"
    fs_member_remove a 1 || echo "the leader of two cannot be removed"
    has "$(did)" "b cluster transfer 2;b cluster remove 1;b peers 2@b#k,3@c#k,3@d#k/voter;" "the leader of two hands over before it is removed"
    group 1 "1 2"; STUCK=1
    GROUP_WAIT=3 fs_member_remove a 1 && echo "a leader that keeps leading is removed"
    is "$(did)" "b cluster transfer 2;" "nothing more happens when nobody takes over"
    group 2 "1 2"
    fs_member_remove a 1; case $(did) in *transfer*) echo "a member that does not lead hands over" ;; esac
    group 2 "2"
    fs_member_remove a 1 || echo "a member that is gone already cannot be removed"
    case $(did) in *remove*) echo "a member that is gone is removed again" ;; esac
    group 1 "1 2"; DOWN=b
    fs_member_remove a 1 && echo "the only member that answers is removed"
    is "$(did)" "" "the only member that answers"
    # a healthy member stays while another one is away: the two that are left are no majority of three any more. First the
    # one that is away, then it can go
    { row a all 1 1 voter 10.0.0.1:7100; row b all 2 2 voter 10.0.0.2:7100; row c all 3 3 voter 10.0.0.3:7100; } | fleet
    group 1 "1 2 3"; AWAY=3
    fs_member_remove b 2 && echo "nobody can log in: a healthy member is taken out while another one is away"
    has "$(cat "$net/said")" "$(tn T_fleet_member_needed 1 b c b c c)" "why it stays, and what can be done"
    is "$(did)" "" "nothing happens to the group"
    fs_member_remove c 3 || echo "the member that is away cannot be taken out"; has "$(did)" "a cluster remove 3;" "taking out the one that is away"
    AWAY=''; fs_member_remove b 2 || echo "a member of two that are well cannot be taken out"
    group 1 "1 2 3"; JUST=3; : >"$net/slept"; fs_member_remove b 2 && echo "nobody can log in: c stopped a moment ago and still counts"; has "$(cat "$net/said")" "$(tn T_fleet_member_needed 1 b c b c c)" "a member that has just stopped"; is "$(did)" "" "nothing happens then either"
    group 1 "1 2 3 4 5"; AWAY="4 5"; fs_member_remove b 2 && echo "two of five that are left count as a majority"; AWAY=5; fs_member_remove b 2 || echo "one of five that is away keeps the others in"
    group 0 "1 2"; fs_member_remove a 1 && echo "a group without a leader takes a change"; has "$(cat "$net/said")" "$T_fleet_member_no_leader" "a group without a leader"
    # ... said before anything is asked: the command and the screen have it from what the servers said last
    FACTS=(['a|cluster_leader']=1 ['a|cluster_members']="1=x=true,2=x=true,3=x=false"); echo z >"$net/node-name"
    for n in a b; do fleet_remove_look $n && echo "$n can be removed while c is away"; has "$FLEET_NO" "$(tn T_fleet_member_needed 1 "$n" c "$n" c c)" "why $n stays"; done
    fleet_remove_look c || echo "the one that is away cannot be removed: $FLEET_NO"
    FACTS=(['a|cluster_leader']=1 ['a|cluster_members']="1=x=true,2=x=true,3=x=true"); fleet_remove_look b || echo "nobody can be removed from three that are well: $FLEET_NO"
    FACTS=(['c|unreachable']=1); fleet_remove_look b && echo "what an older openfsdctl does not say counts as well"; FACTS=(); rm -f "$net/node-name"
    # the same for 'openfsdctl cluster remove', which an older manager uses
    got=$(ocluster() { [ "$1" != status ] || echo '{"leader":1,"state":"leader","members":[{"id":1,"raft":"voter","connected":true},{"id":2,"raft":"voter","connected":true},{"id":3,"raft":"voter","connected":false}]}'; [ "$1" = status ] || echo "DID $*"; }; (cmd_cluster remove 2) 2>&1; cmd_cluster remove 3 2>&1)
    has "$got" "$(tn T_member_remove_others_away 1 c 2 3)" "cluster remove of a healthy member"; case $got in *"DID remove 2"*) echo "cluster remove takes the majority away" ;; *"DID remove 3"*) ;; *) echo "cluster remove of the one that is away: $got" ;; esac
    # ... wherever the number stands among its options, which are the ones openfsd has
    for v in "--cluster-id lab remove 2" "remove --cluster-id lab 2" "remove --cluster-bootstrap 02" "$(sed -n 's/^        {"\(--[a-z-]*\)", offsetof(cluster_flags.*/\1 x/p' src/app/cluster_cmd.c | paste -sd' ' -) --node 1 remove 2"; do
        got=$(ocluster() { case $* in status*) echo '{"leader":1,"state":"leader","members":[{"id":1,"raft":"voter","connected":true},{"id":2,"raft":"voter","connected":true},{"id":3,"raft":"voter","connected":false}]}' ;; *) echo "DID $*" ;; esac; }; (cmd_cluster $v) 2>&1; cmd_cluster status --node 2 2>&1)
        case $got in *"$(tn T_member_remove_others_away 1 c 2 3)"*) ;; *) echo "cluster $v is not looked at: $(cut -c1-200 <<<"$got")" ;; esac; case $got in *"DID"*) echo "cluster $v takes the majority away" ;; esac
    done
    # what is known before the first server changes: the edges are not told anything the core cannot follow
    { row a all 1 1 voter 10.0.0.1:7100; row b all 2 2 voter 10.0.0.2:7100; row c all 3 3 voter 10.0.0.3:7100; row e edge 4 - - -; } | fleet
    FACTS=(['a|healthy']=1 ['b|healthy']=1 ['c|unreachable']=1); group 1 "1 2 3"; AWAY=3; fleet_names >"$net/plan"
    fs_core_ready && echo "the edges are changed, and then the core refuses"; has "$(cat "$net/said")" "$(tn T_roll_core_short 1 c a c c)" "why nothing is changed"
    echo e >"$net/plan"; fs_core_ready || echo "an edge cannot be changed while a core server is off"
    FACTS=(['a|healthy']=1 ['b|healthy']=1); fleet_names >"$net/plan"; fs_core_ready || echo "a server that is down goes first, and may come back"
    AWAY=''; fs_core_ready || echo "a core that is well cannot be changed"
    { row a all 1 1 voter 10.0.0.1:7100; row b all 2 2 voter 10.0.0.2:7100; } | fleet; group 1 "1 2"; fleet_names >"$net/plan"; fs_core_ready || echo "a core of two can never be changed"
    group 0 "1 2"; fs_core_ready || echo "a core that nobody leads cannot be changed"
    FACTS=()

    # an addition that failed: every member forgets the number, in whatever words it has it
    group 1 "1 2 3"; : >"$net/n.member"; : >"$net/n.ckey"; fs_uninstall() { echo "stop $2" >>"$net/did"; }
    has "$(fs_add_undo root@n n voter 3 10.0.0.3:7100)" "$(tf T_fleet_add_undo_nothing n)" "a member that is taken back"
    has "$(did)" "a cluster remove 3;a peers 1@a#k,2@b#k;b peers 1@a#k,2@b#k;" "what the others know of it"
    # it could not be taken out of the group: it keeps running, and nothing else is claimed
    for how in KEEP=1 MUTE=1 DOWN="a b"; do
        group 1 "1 2 3"; eval "${how%%=*}='${how#*=}'"
        got=$(fs_add_undo root@n n voter 3 10.0.0.3:7100); has "$got" "$(tf T_fleet_add_undo_stays n 3)" "a member the group keeps ($how)"
        case "$(did)$got" in *"stop n"* | *"$(tf T_fleet_add_undone n)"*) echo "a member the group counts is stopped ($how)" ;; esac
    done
    rm -f "$net/n.member"
    # a number the group knows is not given to another machine
    group 1 "1 2 3"; fs_member_add n 3 voter 10.0.0.9:7100 root@n && echo "a number that is taken is given out again"
    case $(did) in *"cluster add"*) echo "the address and key of member 3 are replaced" ;; esac; [ ! -e "$net/n.member" ] || echo "the undo would take out somebody else's member"
    group 1 "1 2"; MUTE=1; fs_member_start root@n n 3 voter 10.0.0.9:7100 h 3 2>/dev/null && echo "settings that cannot be read count as empty"
    # a member that no list knows, at the address that is about to be added
    group 1 "1 2 3"; fs_ghost_drop 10.0.0.3:7100 n; is "$?|$(did)" "0|a cluster remove 3;a peers 1@a#k,2@b#k;b peers 1@a#k,2@b#k;" "a member no list knows"
    group 1 "1 2 3"; fs_ghost_drop 10.0.0.2:7100 n; is "$?|$(did)" "3|" "a member the list knows"
    fs_claim_member 6 && is "$(next_cluster_node)" 7 "a number is taken before it is used"
    unset -f fs_uninstall; eval "$(sed -n '/^fs_uninstall() {/,/^}/p' "$S")"

    # numbers of edges: no server gets one that is taken, core members included
    FACTS=()
    { row a all 1 - - -; row e1 edge 2 - - -; row r relay 3 - - -; } | fleet
    is "$(next_edge_id) $(next_edge_id 2)|$(fleet_clashes)" "4 5|" "the numbers for two new members"
    FACTS['r|edge_id']=9
    is "$(next_edge_id)" 10 "the number a server has, whatever the list says"
    FACTS=()
    { row a all 1 1 voter 10.0.0.1:7100; row e1 edge 2 - - -; row b all 2 2 voter 10.0.0.2:7100; row w witness 3 3 witness 10.0.0.3:7100; row r relay 3 - - -; } | fleet
    is "$(fleet_clashes)" $'2\te1\tb' "an edge and a member with the same number"

    # what ssh says, in words; its lines end with CR LF, which wiped the reason off the screen
    why() { ssh_why "$1" "$2"; is "$SSH_KIND" "$3" "ssh: $2"; has "$SSH_WHY" "$4" "ssh: $2"; }
    why root@h $'ssh: connect to host h port 22: No route to host\r\n' away "$(tf T_fleet_ssh_no_route_why h)"
    why root@h $'ssh: Could not resolve hostname h: Name or service not known\r' name "$(tf T_fleet_ssh_name_why h)"
    why root@h "" away "$(tf T_fleet_ssh_away_why h)"
    why bob@h "sudo: a password is required" sudo "$(tf T_fleet_ssh_sudo_why h bob)"
    why root@h:2222 $'@ WARNING: REMOTE HOST IDENTIFICATION HAS CHANGED! @\r\nHost key verification failed.\r' changed "$(tf T_fleet_ssh_changed_why h)"
    has "$SSH_FIX" "ssh-keygen -R '[h]:2222'" "the way out of a changed host key"
    why root@h $'root@h: Permission denied (publickey).\r' key "$(tf T_fleet_ssh_key_why h root)"
    has "$SSH_FIX" "ssh-keygen -t ed25519" "no key here yet"
    mkdir -p "$net/.ssh"; echo "ssh-ed25519 AAAA me" >"$net/.ssh/id_ed25519.pub"
    ssh_why bob@h:2222 "Permission denied (publickey)"
    has "$SSH_FIX" "ssh-copy-id -i $net/.ssh/id_ed25519.pub -p 2222 bob@h" "how the key gets there"
    has "$SSH_FIX" "$(tf T_fleet_ssh_key_add /home/bob/.ssh/authorized_keys)"$'\n  ssh-ed25519 AAAA me' "the line for authorized_keys"
    why root@h $'something else\r\n\r\n' other "something else"

    # a login shell that prints something: noticed before anything is sent there
    (
        ssh_to() { printf '%b' "$OUT"; }
        OUT='0\n'; fs_connect root@h || echo "root is not taken for root"; OUT='0\r\n'; fs_connect root@h || echo "CR LF"
        OUT='Welcome to h\n0\n'; : >"$net/said"; fs_connect root@h && echo "a shell that prints a greeting is taken"
        has "$(cat "$net/said")" "$(tf T_fleet_ssh_noise_why h "Welcome to h")" "a shell that prints a greeting"
        OUT='1000\n'; fs_connect root@h && echo "somebody else is taken for root"
    )

    # a server that is off does not hold up the others, and what it said last is still known
    { row a all 1 - - -; row b edge 2 - - -; } | fleet
    node_ctl() { case " $DOWN " in *" $1 "*) read -r -t 5 _ <>"$net/never"; echo "ssh: connect to host $1 port 22: Connection timed out" >&2; return 255 ;; esac; printf 'ctl_proto=1\nversion=v2.0.0\nhealthy=1\n'; }
    mkfifo "$net/never"
    DOWN=''; fleet_refresh; is "$(fleet_fact b version)|$(fleet_fact b unreachable)" "v2.0.0|" "a server that answers"
    DOWN=b; fleet_ask; is "$ASK_OPEN" 2 "servers being asked"
    for i in {1..300}; do fleet_heard; [ "$ASK_OPEN" = 1 ] && break; read -r -t 0.01 _ <>"$net/never"; done
    is "$ASK_OPEN|$(fleet_fact b unreachable)" "1|" "the others are heard while one does not answer"
    fleet_ask; is "$ASK_OPEN" 2 "a server that has not answered is not asked again"
    echo >"$net/never"; fleet_refresh
    is "$(fleet_fact b unreachable)|$(fleet_fact b version)|$(fleet_fact b healthy)" "1|v2.0.0|0" "a server that is off now"
    has "$(fleet_fact b why)|$(fleet_fact b seen)" "$(tf T_fleet_ssh_away_why b)" "why it is off"
    [ "$(fleet_fact b seen)" -gt 1700000000 ] || echo "when it was last seen: $(fleet_fact b seen)"

    # one that is off does not stop the others: it is left out, and named at the end. BAD: a command that fails there
    node_there() { case " $DOWN " in *" $1 "*) return 1 ;; esac; }
    node_ctl() {
        local n=$1; shift
        case " $DOWN " in *" $n "*) return 255 ;; esac
        case "$*" in
        facts) printf 'ctl_proto=1\nversion=v1\nhealthy=1\njoin_link=openfsd://%s:6810#v-%s\nfleet_serial=%s\nfleet_sum=%s\n' "$n" "$n" "${SERIAL[$n]:-7}" "${SUM[$n]:-$(fleet_sum)}" ;;
        health) ;;
        "get "*) printf '%s\n' "${HAS[$n]:-}" ;;
        *) echo "$n $*" >>"$net/did"; [ "$n $*" != "$BAD" ] ;;
        esac
    }
    node_ssh() { case " $DOWN " in *" $1 "*) return 255 ;; esac; case $2 in *fleet-receive) cat >/dev/null; echo "$1 list" >>"$net/did"; [ -z "${ANSWER:-}" ] || echo "fleet_serial=$ANSWER" ;; "cat "*) cat "$net/list-of-$1" 2>/dev/null ;; *) echo "$1 $2" >>"$net/did" ;; esac; }
    declare -A SERIAL=() SUM=() HAS=()
    BAD='' SETTLE_SECONDS=1
    { row a all 1 - - -; row b edge 2 - - -; row c edge 3 - - -; } | fleet
    said() { grep -v '^==' "$RUN_LOG" | tail -n "$1" | tr '\n' ' '; }
    : >"$net/did"; DOWN=b; fleet_newest
    fleet_restart 2>/dev/null && echo "a restart that left one out is called complete"
    is "$(did)|$ROLL_SAID" "c restart;a restart;|$(tn T_roll_restarted_some 3 2 3) $(tn T_roll_done_left 1 b)" "a restart with one server off"
    DOWN=''; fleet_newest; fleet_restart 2>/dev/null || echo "a restart of all fails"; is "$(did)|$ROLL_SAID" "b restart;c restart;a restart;|$(tn T_roll_restarted_all 3 3)" "a restart"
    FLEET_ONLY=(c); fleet_restart 2>/dev/null; is "$(did)|$ROLL_SAID" "c restart;|$(tf T_roll_restarted_single c)" "a restart of one"; FLEET_ONLY=()
    BAD='c restart'; fleet_restart 2>/dev/null && echo "a restart that failed is called good"
    has "$(said 5)" "$(tf T_roll_stopped_restarted b) $(tf T_roll_stopped_failed c) $(tf T_roll_stopped_rest a) $(tf T_roll_go_on_failed "openfsdctl fleet restart c a")" "what is done after a failure in the middle"
    is "$(did)" "b restart;c restart;" "nothing after the server that failed"
    # a version that does not work: not the same one again
    got=$(echo "openfsd v9.0.0" >"$net/broken"; echo c >"$net/failed"; fs_roll_stopped T_roll_stopped_updated 'fleet update v9.0.0 '); rm -f "$net/broken"
    has "$got" "$(tf T_roll_stopped_broken "openfsd v9.0.0")" "a version that does not work"; case $got in *"update v9.0.0"*) echo "a version that does not work is suggested again" ;; esac
    BAD=''
    # every rolling command takes the newest list first: a server that was removed is left alone, one that is new is not left behind
    for cmd in "restart" "set p2p=on" "update v2.0.0"; do
        { row a all 1 - - -; row b edge 2 - - -; row c edge 3 - - -; } | fleet; { printf 'serial\t50\n'; row a all 1 - - -; row c edge 3 - - -; row d edge 4 - - -; } >"$net/list-of-a"
        FACTS=() SERIAL=([a]=50) SUM=([a]=9); did >/dev/null
        got=$(for f in fleet_restart fleet_set_all fleet_update; do eval "$f() { roll_plan; paste -sd' ' - <\"\$RUN/plan\"; }"; done; ask_first() { :; }; have() { :; }; cmd_fleet $cmd 2>&1)
        has "$got" "c d a" "fleet $cmd with an older list"
        got=$(ask_first() { :; }; FLEET_X=1; cmd_fleet ${cmd%% *} b $([ "${cmd#* }" = "$cmd" ] || echo "${cmd#* }") 2>&1) && echo "fleet $cmd on a server that was removed: $got"
    done
    SERIAL=() SUM=() FACTS=() FLEET_ONLY=(); did >/dev/null
    # a version that needs another one first: said before the first server is touched
    mkdir -p "$net/pack/openfsd" "$net/cache/v3.0.0"; echo '{"version":"v3.0.0","min_upgrade_from":"v2.5.0"}' >"$net/pack/openfsd/release.json"
    tar -czf "$net/cache/v3.0.0/openfsd-linux-x86_64.tar.gz" -C "$net/pack" openfsd
    { row a all 1 - - -; row b edge 2 - - -; } | fleet
    FACTS=(['a|version']=v2.6.0 ['a|arch']=x86_64 ['b|version']=v2.4.0 ['b|arch']=x86_64 ['a|healthy']=1 ['b|healthy']=1)
    fs_update_node() { echo "$1 to $2" >>"$net/did"; }
    (CACHE=$net/cache; fleet_update v3.0.0) 2>/dev/null && echo "a server that is too old for a version gets it"
    has "$(cat "$net/said")" "$(tf T_roll_too_old v3.0.0 v2.5.0 "b (v2.4.0)" v2.5.0)" "why not"
    is "$(did)" "" "nothing is updated"; FACTS['b|version']=v2.5.0; (CACHE=$net/cache; fleet_update v3.0.0) 2>/dev/null || echo "an update that every server can take fails: $(said 4)"
    is "$(did)|$(cat "$net/terrain")" "b to v3.0.0;a to v3.0.0;|b a" "an update, and then the terrain"
    # a bundle that does not say it: the release notes do
    rm "$net/pack/openfsd/release.json"; echo x >"$net/pack/openfsd/VERSION"; tar -czf "$net/cache/v3.0.0/openfsd-linux-x86_64.tar.gz" -C "$net/pack" openfsd; FACTS['b|version']=v2.4.0
    (CACHE=$net/cache ARCH=x86_64; rel_ask() { REL_JSON_CACHE='[{"tag_name":"v3.0.0","prerelease":false,"draft":false,"published_at":"","body":"min_upgrade_from: v2.5.0","assets":[{"name":"openfsd-linux-x86_64.tar.gz"}]}]'; }; fleet_update v3.0.0) 2>/dev/null && echo "what the release notes say of older versions is not looked at"
    has "$(cat "$net/said")" "$(tf T_roll_too_old v3.0.0 v2.5.0 "b (v2.4.0)" v2.5.0)" "the release notes"; is "$(did)" "" "nothing is updated"
    # the same on one server, with a bundle by hand; and a bundle that is packed here has only what is said of its own version
    (
        update_lock() { :; }; update_settle() { :; }; in_cluster() { return 1; }; pre_update_backup() { :; }; held() { echo "installs" >>"$net/did"; }
        bin_version() { [ $# = 0 ] && echo "$CUR" || echo v3.0.0; }; bundle_unpack() { mkdir -p "$net/unpacked/openfsd"; echo '{"version":"v3.0.0","min_upgrade_from":"v2.5.0"}' >"$net/unpacked/openfsd/release.json"; echo "$net/unpacked/openfsd"; }
        did >/dev/null
        CUR=v2.4.0; update_apply x && echo "a bundle that needs a newer version first is installed"; has "$UPDATE_WHY" "$(tf T_update_why_too_old v3.0.0 v2.5.0 v2.4.0)" "why not"; is "$(did)" "" "nothing is installed"
        (UPDATE_FORCE=1; update_apply x); CUR=v2.5.0; update_apply x || echo "a bundle that fits is refused: $UPDATE_WHY"; is "$(did)" "installs;installs;" "with --force, and over a version that is new enough"
        SHARE=$net/share BIN=$net/bin UNIT=$net/unit; mkdir -p "$SHARE"; : >"$BIN"; : >"$UNIT"; self_script() { echo "$UNIT"; }; echo '{"version":"v3.0.0","min_upgrade_from":"v2.5.0"}' >"$SHARE/release.json"
        for CUR in v3.0.0 v2.5.0; do bundle_make "$net/packed.tar.gz" >/dev/null || echo "no bundle"; is "$(tar -tzf "$net/packed.tar.gz" | grep -c release.json)" "$([ $CUR = v3.0.0 ] && echo 1 || echo 0)" "release.json in a bundle of $CUR"; done
    )
    # the newest version is what runs somewhere, also when it is not ours: an update that stopped on the way
    is "$(bin_version() { echo v2.0.0; }; installed() { :; }; FACTS=(['a|version']=v2.0.0 ['b|version']=v2.1.0); fleet_top)" v2.1.0 "the newest version in the network"
    eval "$(sed -n '/^fs_update_node() {/,/^}/p' "$S")"; FACTS=()
    # the core gets a key also when one of its members is off
    { row a all 1 1 voter 10.0.0.1:7100; row b all 2 2 voter 10.0.0.2:7100; row e edge 5 - - -; } | fleet
    rm -f "$net/left"; DOWN=a; fs_cores_accept KEY >/dev/null || echo "an edge cannot be added while one core server is off"
    is "$(did)|$(cat "$net/left")" "b list-add OPENFSD_EDGE_KEYS KEY;|a" "the key of a new edge"
    is "$(FACTS=(); DOWN=''; fleet_core_links)" "openfsd://a.example.org:6810#v-a,openfsd://b.example.org:6810#v-b" "the core's addresses when none can be asked"
    # ... which is said first, because nobody can log in while the others restart
    FACTS=(['a|unreachable']=1); fleet_add_ask edge; has "$FLEET_ASK" "$(tn T_fleet_add_ask 1 a)" "adding an edge while a core server is off"
    fleet_add_ask voter; is "$FLEET_ASK" "" "nothing restarts for a new member"
    did >/dev/null; (CORE_FORCE=1; DOWN=a; fs_cores_accept KEY >/dev/null); is "$(did)" "b list-add OPENFSD_EDGE_KEYS KEY --force;" "the user said yes"
    # removing one that is off
    FACTS=(); { row a all 1 - - -; row b edge 2 - - -; } | fleet; DOWN=b; did >/dev/null
    fleet_remove_node b 2>/dev/null && echo "a server that is off is removed without --force"
    is "$(did)|$(fleet_count)" "|2" "a server that is off stays"
    fleet_remove_node b force 2>/dev/null || echo "a server that is off cannot be removed"
    is "$(did)|$(fleet_names)" "a list-del OPENFSD_EDGE_KEYS v-b --no-restart;a list;|a" "removing a server that is off"
    has "$ROLL_SAID" "$(tf T_fleet_remove_done_key a)" "the key of a server that is off"; has "$(cat "$FLEET")" "gone	v-b" "the key that counts no more"
    { row a all 1 1 voter 10.0.0.1:7100; row c all 2 2 voter 10.0.0.2:7100; row b edge 3 - - -; } | fleet; did >/dev/null
    fleet_remove_node b force 2>/dev/null; is "$(did | tr ';' '\n' | sort | paste -sd';' -)" "a list;a list-del OPENFSD_EDGE_KEYS v-b;c list;c list-del OPENFSD_EDGE_KEYS v-b" "a redundant core restarts, so that the key opens nothing"
    { row a all 1 1 voter 10.0.0.1:7100; row c all 2 2 voter 10.0.0.2:7100; row b edge 3 - - -; } | fleet; did >/dev/null; DOWN="b c"
    fleet_remove_node b force 2>/dev/null; is "$(did)" "a list-del OPENFSD_EDGE_KEYS v-b --no-restart;a list;" "but not while one of its servers is off"
    # one that answers is stopped, but its key opens the core until that restarts: this is said too
    { row a all 1 - - -; row b edge 2 - - -; } | fleet; DOWN=''; fleet_remove_node b 2>/dev/null; did >/dev/null
    has "$ROLL_SAID" "$(tf T_fleet_remove_done b) $(tf T_fleet_remove_done_key a)" "the key of a server that was removed"
    # what is said before a server goes
    { row a all 1 - - -; row b edge 2 - - -; row r relay 3 - - -; } | fleet; DOWN=''; FACTS=(['b|fsd_clients']=42); echo a >"$net/node-name"
    fleet_remove_look a && echo "the only core can be removed"; has "$FLEET_NO" "$(tf T_fleet_remove_core a)" "the only core"
    fleet_remove_look b; has "$FLEET_ASK" "$(tn T_fleet_remove_clients 42 42)" "removing an edge"
    FACTS['b|unreachable']=1; fleet_remove_look b; has "$FLEET_ASK" "$T_fleet_remove_away_returns" "removing an edge that is off"
    fleet_remove_look r; has "$FLEET_ASK" "$T_fleet_remove_relay" "removing a relay"; has "$FLEET_ASK" "$T_fleet_remove_key_later" "the key of a relay"
    { row a all 1 1 voter 10.0.0.1:7100; row b core 2 2 voter 10.0.0.2:7100; row w witness - 3 witness 10.0.0.3:7100; } | fleet; FACTS=()
    fleet_remove_look a; has "$FLEET_ASK" "$T_fleet_remove_last_for_clients" "removing the last server for clients"
    has "$FLEET_ASK" "$T_fleet_remove_two_left" "removing one of three members"; has "$FLEET_ASK" "$T_fleet_remove_self" "removing this server"
    { row a all 1 1 voter 10.0.0.1:7100; row w witness - 3 witness 10.0.0.3:7100; } | fleet
    fleet_remove_look a && echo "the only full member can be removed"
    { cat "$FLEET" | sed -n 's/^node.//p' | sed 's/^/node\t/'; row e edge 9 - - -; } >"$net/with-edge"; fleet <"$net/with-edge"; fleet_remove_look w; has "$FLEET_ASK" "$T_fleet_edges_restart" "removing a member when there are edges"
    { row a all 1 1 voter 10.0.0.1:7100; row w witness - 3 witness 10.0.0.3:7100; } | fleet
    fleet_remove_look w || echo "a witness cannot be removed"; has "$FLEET_ASK" "$T_fleet_remove_one_left" "removing the witness of two"
    row a all 1 - - - | fleet; fleet_remove_look a && echo "the only server can be removed"
    rm -f "$net/node-name"
    # sync: what a server missed, and two managers that changed the list at the same time
    { row a all 1 - - -; row b edge 2 - - -; row c edge 2 - - -; } | fleet; DOWN=''
    HAS=([a]=v-b [b]=openfsd://a:6810#v-a [c]=openfsd://a:6810#v-a)
    fleet_sync 2>/dev/null || echo "sync fails"
    is "$(did | sed 's/a list;//;s/b list;//;s/c list;//')" "c set OPENFSD_EDGE_ID=3;a set OPENFSD_EDGE_KEYS=v-b,v-c;" "sync"
    is "$ROLL_SAID" "$T_fleet_sync_done" "sync"
    (node_ctl() { case "$*" in "b facts") printf 'ctl_proto=1\nversion=v1\ninstalled=1\nhealthy=0\nstate=stopped\nstate_kind=err\nhealth=stopped\n' ;; "a facts" | "c facts") printf 'ctl_proto=1\ninstalled=1\nactive=active\nhealthy=1\nstate=running\nstate_kind=ok\n' ;; esac; }
    fleet_sync 2>/dev/null && echo "sync is content with a server that is stopped"; has "$ROLL_SAID" "$(tf T_fleet_sync_but "$(tf T_fleet_sync_unwell b stopped)")" "sync with a server that is stopped")
    SERIAL=([b]=8 [c]=8) SUM=([b]=1 [c]=2)
    row a all 1 - - - | cat - <(row b edge 2 - - -) <(row c edge 2 - - -) | fleet
    { echo; row a all 1 - - -; row b edge 2 - - -; } >"$net/list-of-b"; { echo; row a all 1 - - -; row b edge 9 - - -; row c edge 3 - - -; } >"$net/list-of-c"
    fleet_sync 2>/dev/null; is "$?|${SYNC_CLASH[*]}" "2|b c" "two new lists that differ"
    is "$(fleet_differences b c | tr '\n' ';')" "$(tf T_fleet_differs_number b 2 b 9 c);$(tf T_fleet_differs_only c c);" "how they differ"
    did >/dev/null; SERIAL=([c]=9) SUM=([c]=2); FACTS=(); fleet_refresh; fleet_adopt; is "$(fleet_field b 5)" 9 "the newer list wins"
    # the older of two lists is the right one: what is written then is newer than all of them
    SERIAL=([b]=8 [c]=30) SUM=([b]=1 [c]=2); FACTS=(); fleet_sync b 2>/dev/null; [ "$(fleet_serial)" -gt 30 ] || echo "sync --from an older list: serial $(fleet_serial), others have 30"
    SERIAL=() SUM=() FACTS=()
    # a list that is not taken because the other one is newer
    s=$(fleet_serial); ANSWER=99 fleet_push; is "$?" 1 "pushing an older list"; has "$(cat "$net/said")" "$(tf T_fleet_list_newer_there "a, b")" "pushing an older list"
    FACTS=(['b|fleet_serial']=99); fleet_push && echo "an older openfsdctl with a newer list is not noticed"; FACTS=()
    fleet_push || echo "pushing the newest list fails"
    # a full disk: the list stays, and it is said
    cp "$FLEET" "$net/before"
    (printf() { builtin printf "$@" | head -c 40; return 1; }; fleet_set_field b 5 7) 2>/dev/null && echo "a list that was not written is called good"
    cmp -s "$FLEET" "$net/before" || echo "a full disk changes the list"
    : | fleet_write && echo "an empty list is written"; cmp -s "$FLEET" "$net/before" || echo "the list was emptied"
    # the key of an edge that left: also a core server that was off forgets it, but not one that came back
    fleet_nodes | FLEET_GONE=v-old fleet_write; HAS=([a]=v-b,v-old,by-hand,v-c); did >/dev/null; fs_mend a >/dev/null; is "$(did)" "a set OPENFSD_EDGE_KEYS=v-b,by-hand,v-c;" "the key of an edge that left"
    fleet_nodes | sed 's/v-b/v-old/' | fleet_write; case $(cat "$FLEET") in *gone*) echo "an edge that came back is locked out" ;; esac
    (node_ctl() { return 255; }; fs_mend a >/dev/null) ; is "$?" 1 "settings that cannot be read"
    # a machine before it joins
    { row a all 1 - - -; row b edge 2 - - -; } | fleet
    installed() { :; }; machine_mark() { echo this-one; }; bin_version() { echo v2.1.0; }
    vet() { # WANT NAME FACT=VALUE...: what fleet_vet says
        local want=$1 n=$2; shift 2
        TF=([systemd]=1 [os]=Debian [mark]=other); for kv in "$@"; do TF[${kv%%=*}]=${kv#*=}; done
        fleet_vet "$n" "${VET_ROLE:-edge}"; has "${VET_NO:+no: $VET_NO}${VET_ASK:+ask: $VET_ASK}." "$want" "a machine with $*"
    }
    vet "." x
    vet "no: $T_fleet_vet_self" x mark=this-one
    vet "no: $(tf T_fleet_vet_member b b b)" x v2_key=v-b
    vet "no: $(tf T_fleet_vet_name_taken b root@b)" b
    vet "no: $(tf T_fleet_vet_name "x y")" "x y"
    vet "no: $(tf T_fleet_vet_system Alpine)" x systemd=0 os=Alpine
    vet "no: $(tf T_fleet_vet_newer v2.2.0 v2.1.0)" x installed=1 version=v2.2.0
    vet "ask: $(tn T_fleet_vet_runs_own_clients 12 12) " x installed=1 version=v2.1.0 active=active fsd_clients=12
    has "$VET_ASK" "$T_fleet_vet_takes_clients" "a server with clients that joins"
    vet "ask: $T_fleet_vet_stopped" x installed=1 active=inactive own_data=1 role=all
    vet "." x installed=1 active=inactive role=edge
    vet "ask: $(tf T_fleet_vet_runs_group far)" x installed=1 version=v2.1.0 active=active cluster_id=far
    # a group of the same name is not ours yet: the names come from the names of the servers. The keys say it
    { row a all 1 1 voter 10.0.0.1:7100; row b all 2 2 voter 10.0.0.2:7100; } | fleet; FACTS=(['a|cluster_id']=lab)
    run=(installed=1 version=v2.1.0 active=active cluster_id=lab cluster_node=4 cluster_key=c-x cluster_members=1=10.0.0.1:7100=true,4=10.0.0.4:7100=true)
    for VET_ROLE in edge voter; do vet "ask: $(tf T_fleet_vet_runs_group lab)" x "${run[@]}" "cluster_peers=1@10.0.0.1:7100#k-1,4@10.0.0.4:7100#c-x"; done
    VET_ROLE=voter; vet "." x "${run[@]}" "cluster_peers=1@10.0.0.1:7100#c-a,2@10.0.0.2:7100#c-b,4@10.0.0.4:7100#c-x"
    VET_ROLE=edge; vet "ask: $T_fleet_vet_unfinished" x "${run[@]}" "cluster_peers=1@10.0.0.1:7100#c-a,4@10.0.0.4:7100#c-x"
    is "$VET_GHOST" 10.0.0.4:7100 "which member is taken out first"
    is "$(steps_run() { printf '%s\n' "${S_CMDS[1]}"; }; fleet_add root@x x edge h "")" "fs_ghost_drop 10.0.0.4:7100 x " "an edge that was a member"
    VET_ROLE='' VET_GHOST=''; FACTS=()
    { row a all 1 - - -; row b edge 2 - - -; } | fleet
    # one that did not get through: everything is as before, and a server that ran there runs again
    target_ctl() { echo "at $*" >>"$net/did"; case $2 in health) echo "$HEALTH_THERE"; [ -z "$HEALTH_THERE" ] ;; esac; }
    ssh_to() { echo "ssh $2" >>"$net/did"; case $2 in "cat "*) cat "$net/env-there" ;; esac; return 0; }
    echo v-n >"$net/n.v2key"; : >"$net/n.accepted"; : >"$net/n.installed"; : >"$net/n.aside"; did >/dev/null
    has "$(fs_add_undo root@n n edge "" "")" "$(tf T_fleet_add_undone_key n)" "taking a new edge back"
    has "$(did)" "a list-del OPENFSD_EDGE_KEYS v-n" "the key of an edge that did not get in"
    # what it was before goes aside, all of it, and comes back: here on a machine of its own
    (
        ETC=$net/m/etc DATA=$net/m/data; mkdir -p "$ETC" "$DATA/cluster"; active=0
        systemctl() { case $1 in is-active) return $active ;; stop) active=3 ;; esac; }
        sed() { [ "$1" = -i ] || { command sed "$@"; return; }; shift; command sed "$@" >"$net/sed" && cat "$net/sed" >"${@: -1}"; } # (macOS has another -i)
        printf '%s\n' OPENFSD_CLUSTER_ID=other OPENFSD_CLUSTER_NODE_ID=2 OPENFSD_ROLE=core OPENFSD_EDGE_KEYS=k OPENFSD_V2_KEY=/x/cluster/v2.key OPENFSD_HTTP_ADDR=:80 >"$ETC/openfsd.env"
        echo theirs >"$ETC/fleet.conf"; echo old-name >"$ETC/node-name"; echo raft >"$DATA/cluster/raft.db"
        before=$(cat "$ETC"/*)
        d=$(aside_sh); is "$(cat "$ETC/openfsd.env")|$(ls "$ETC")" "OPENFSD_HTTP_ADDR=:80|$(basename "$d")
node-name
openfsd.env" "what is left of another group"; [ ! -e "$DATA/cluster" ] || echo "the data of the other group stays in the way"
        mkdir "$DATA/cluster"; echo new >"$DATA/cluster/raft.db"; echo ours >"$ETC/fleet.conf"; echo x >"$ETC/openfsd.env"
        is "$(aside_back_sh "$d")|$(cat "$DATA/cluster/raft.db")" "ran|raft" "a member of another group that did not join"
        [ -d "$d" ] || echo "the folder goes before openfsd runs there again"
        echo later >"$ETC/node-name"; is "$(aside_back_sh "$d")|$(cat "$ETC/node-name")|$(cat "$DATA/cluster/raft.db")" "ran|later|raft" "once more: it knows how far it got"
        echo old-name >"$ETC/node-name"; rm "$d/back"; is "$(aside_back_sh "$d")|$(cat "$DATA/cluster/raft.db")" "ran|raft" "cut short before that: its data is not moved away again"
        rm -rf "$d"; is "$(cat "$ETC"/*)" "$before" "its settings, name and list"
        rm -rf "$ETC"/*; is "$(aside_sh)" "" "a machine without openfsd"
        echo a >"$ETC/openfsd.env"; mkdir "$DATA/cluster" 2>/dev/null; (mv() { return 1; }; aside_sh) && echo "a folder that cannot be moved is no error"; is "$(ls "$ETC")" openfsd.env "then nothing is changed"
    ) 2>&1
    ssh_to() { echo "ssh" >>"$net/did"; case $2 in *aside_back_sh\ /old) echo "$RAN" ;; esac; return 0; }
    echo /old >"$net/n.aside"; RAN=ran; has "$(fs_add_undo root@n n edge "" "")" "$(tf T_fleet_release_runs n)" "a server that was to join"
    RAN=''; has "$(fs_add_undo root@n n edge "" "")" "$(tf T_fleet_release_as_before n)" "a stopped server that was to join"
    (
        ssh_to() { echo "$2" | sed 's/.*aside_back_sh \/old$/files back/' >>"$net/did"; case $2 in *aside_back_sh\ /old) echo ran ;; *is-active*) return 3 ;; esac; return 0; }
        did >/dev/null; fs_group_release root@n n /old >/dev/null
        is "$(did | sed 's/.*files back/files back/')" "files back;systemctl enable -q openfsd; systemctl is-active -q openfsd;at root@n restart;rm -rf /old;" "its folder goes last"
        ssh_to() { case $2 in "test -d"*) return 1 ;; esac; }; has "$(fs_group_release root@n n /old)" "$(tf T_fleet_release_already n)" "a machine that was given back before"
    )
    ssh_to() { echo "ssh $2" >>"$net/did"; case $2 in "cat "*) cat "$net/env-there" ;; esac; return 0; }
    rm -f "$net"/n.*; is "$(fs_add_undo root@n n edge "" "")" "$(tf T_fleet_add_undo_nothing n)" "nothing done yet"
    # settings of the network for a new server; what it had of its own goes, and the demo traffic is not doubled
    node_ssh() { printf 'OPENFSD_V2_MAX_PER_IP=9\nOPENFSD_DEMO_PILOTS=20\nOPENFSD_METRICS_TOKEN=secret\nOPENFSD_V2_PUBLIC_HOST=a\n'; }
    printf 'OPENFSD_DEMO_PILOTS=5\nOPENFSD_SWEATBOX=on\nOPENFSD_P2P=on\nOPENFSD_V2_PUBLIC_HOST=n\n' >"$net/env-there"
    takes_stdin() { :; }; shared_from a root@n; is "$(printf '%s\n' "${SHARED[@]}" | sort | paste -sd' ' -)" "OPENFSD_DEMO_PILOTS= OPENFSD_METRICS_TOKEN=secret OPENFSD_P2P= OPENFSD_SWEATBOX= OPENFSD_V2_MAX_PER_IP=9" "the settings of the network"
    ( # a terrain file has its place on each machine; that there is to be none holds for all
        kept=$(cat "$net/env-there")
        shares() { # NETWORK'S OWN CHANGED
            local has=$1; node_ssh() { echo "OPENFSD_TERRAIN=$has"; }; { echo "$kept"; echo "OPENFSD_TERRAIN=$2"; } >"$net/env-there"
            shared_from a root@n; is "$(printf '%s\n' "${SHARED[@]}" | grep TERRAIN)" "$3" "terrain: the network has '$1', the new server '$2'"
        }
        shares off /srv/n.bin OPENFSD_TERRAIN=off; shares off off ''; shares /srv/a.bin off OPENFSD_TERRAIN=; shares /srv/a.bin /srv/n.bin ''; shares /srv/a.bin '' ''; shares '' /srv/n.bin ''
        echo "$kept" >"$net/env-there"
    )
    rm -f "$net/unsent"; takes_stdin() { return 1; }; shared_from a root@n; ROLL_SAID=ok; said_missing; has "$ROLL_SAID" "ok $(tn T_fleet_add_unsent 1 metrics_token)" "a secret that a new server did not get"; rm -f "$net/unsent" "$net/left"; case " ${SHARED[*]}" in *secret*) echo "a secret is copied to an older openfsdctl" ;; esac
    unset -f takes_stdin; eval "$(sed -n '/^takes_stdin() {/,/^}/p' install.sh)"
    # a value goes through standard input, never as an argument; an older openfsdctl gets no secret at all
    (
        target_ctl() { local t=$1; shift; case $1 in facts) echo "$CAN" ;; *) echo "$t $*" >>"$net/did"; case $* in *--stdin*) cat >>"$net/did" ;; esac ;; esac; }
        FACTS=(); did >/dev/null
        CAN=ctl_can=set-stdin; set_through root@n n --no-restart OPENFSD_METRICS_TOKEN=s3cret
        is "$(did)" "root@n set --no-restart --stdin;OPENFSD_METRICS_TOKEN=s3cret;" "a secret for another server"
        CAN=''; set_through root@n n OPENFSD_METRICS_TOKEN=s3cret && echo "a secret is an argument of an older openfsdctl"
        set_through root@n n OPENFSD_DB=postgres://u:pw@h/d && echo "a password is an argument of an older openfsdctl"
        is "$(did)" "" "nothing is sent"
        set_through root@n n OPENFSD_P2P=on; is "$(did)" "root@n set OPENFSD_P2P=on;" "a setting for an older openfsdctl"
    )
    # a new member is ready only when the group has it: the start is not waited for
    did >/dev/null; HEALTH_THERE=starting; target_set root@n n A=1 || echo "a member that waits for its group counts as failed"
    has "$(did)" "at root@n set --no-restart A=1;ssh systemctl enable -q openfsd; systemctl reset-failed openfsd 2>/dev/null; systemctl restart --no-block openfsd;" "how it is started"
    HEALTH_THERE="it does not start: bad key"; target_set root@n n A=1 && echo "a server that does not start counts as started"
    has "$(cat "$net/said")" "$(tf T_fleet_no_start n "bad key")" "why it does not start"
    # the number of a member that left is not used again
    { row a all 1 1 voter 10.0.0.1:7100; row b all 2 4 voter 10.0.0.2:7100; } | fleet
    rm -f "$FLEET.members"; fleet_nodes | grep -v '^b' | fleet_write; is "$(next_cluster_node)" 5 "the number of the next member"
    # ... also when an older openfsdctl wrote the list, which drops the counter: here, or on the server that did
    rm -f "$FLEET.members"; { printf 'serial\t8\nnetwork\ttest\nmembers\t6\n'; row a all 1 1 voter 10.0.0.1:7100; } | fleet_put
    row a all 1 1 voter 10.0.0.1:7100 | fleet; is "$(next_cluster_node)" 7 "a number that was taken before an older openfsdctl wrote the list"
    { printf 'serial\t9\nnetwork\ttest\n'; row a all 1 1 voter 10.0.0.1:7100; } | fleet_put; is "$(next_cluster_node) $(cat "$FLEET.members")" "7 6" "after another list"
    rm -f "$FLEET.members"; FACTS=(['a|cluster_high']=8); is "$(next_cluster_node)" 9 "a number that another server knows of"; FACTS=(); row a all 1 1 voter 10.0.0.1:7100 | fleet
    # a member that restarts: not while another is away, unless there are only two and both are well
    in_cluster() { :; }; echo OPENFSD_CLUSTER_NODE_ID=1 >"$ENVF"
    LEAD=1
    ocluster() { # the status that this member has; --node: that of the one that leads. SAYS: what goes wrong
        case $SAYS:$* in none:* | no-leader:*--node*) return 1 ;; empty:*--node*) echo '{}'; return ;; esac
        jq -n --arg up "$UP" --argjson l "$LEAD" '{leader:$l,members:[$up|split(" ")[]|split("=")|{id:.[0]|tonumber,raft:"voter",connected:(.[1]=="y")}]}'
    }
    SAYS=''
    UP="1=y 2=y 3=y"; cluster_spare_me || echo "one of three well members cannot restart"
    UP="1=y 2=y 3=n"; cluster_spare_me && echo "a member restarts while another is away"; has "$CLUSTER_WHY" "$(tn T_member_no_majority 1 "$(tf T_member_name 3)" 1)" "who is away"
    UP="1=y 2=y"; cluster_spare_me || echo "one of two well members cannot restart: $CLUSTER_WHY"
    UP="1=y 2=n"; cluster_spare_me && echo "the last member that is well restarts"
    UP="1=y"; : >"$net/said"; cluster_spare_me || echo "a core of one cannot restart"; has "$(cat "$net/said")" "$T_member_only_one" "a core of one"
    # what could not be read is not "safe": only a status that says there is no leader is
    UP="1=y 2=y 3=y"
    SAYS=none; cluster_spare_me && echo "a member that says nothing restarts"; has "$CLUSTER_WHY" "$(tf T_member_silent 1)" "no status"
    LEAD=2; for SAYS in no-leader empty; do cluster_spare_me && echo "a member restarts, though the leader says nothing ($SAYS)"; has "$CLUSTER_WHY" "$(tf T_member_leader_silent 2 1)" "no status from the leader"; done
    SAYS='' LEAD=0; cluster_spare_me || echo "a group without a leader keeps a member from restarting"
    (systemctl() { return 3; }; SAYS=none; cluster_spare_me) || echo "a member that is down cannot be started again"
    # nobody leads for the second or two of an election: the one that led may just have stopped
    (sleep() { echo 2 >"$net/elected"; }; rm -f "$net/elected"; UP="1=y 2=y 3=n"; eval "$(declare -f ocluster | sed '1s/ocluster/said_of/')"
        ocluster() { LEAD=$(cat "$net/elected" 2>/dev/null || echo 0) said_of "$@"; }; cluster_spare_me) && echo "a member restarts during an election, while another is away"
    # connected is what was, not what is: who answers after the question counts, however slowly
    heard() { : >"$net/slept"; ago=$1; (st() { jq -n --argjson i "$(grep -c . "$net/slept")" "{members: [{id: 1, raft: \"voter\", connected: true, last_ack_ms: 0}, {id: 2, raft: \"voter\", connected: true, last_ack_ms: ($ago)}, {id: 3, raft: \"learner\", connected: false}]}"; }; group_heard st | jq -r '.members[1].connected'); }
    is "$(heard 90) $(heard '$i * 1000 + 10') $(heard -1) $(heard 1700)" "true false false true" "who is there now"
    # a setting restarts a member by the same rule, and as "restart" it hands over first
    LEAD=1; echo OPENFSD_CLUSTER_NODE_ID=1 >"$ENVF"
    for f in cfg_begin cfg_commit cluster_step_down; do eval "$f() { echo $f >>\"$net/did\"; }"; done
    cfg_set() { echo "write $1" >>"$net/did"; }; cfg_unset() { cfg_set "$1"; }
    UP="1=y 2=y 3=n"; did >/dev/null
    cmd_set OPENFSD_P2P=on && echo "a setting restarts a member while another is away"; cmd_list_edit add OPENFSD_EDGE_KEYS k && echo "a key restarts a member while another is away"
    is "$(did)" "" "a refused setting"; cmd_set OPENFSD_P2P=on; has "$(cat "$net/said")" "$(tn T_member_no_majority 1 "$(tf T_member_name 3)" 1)" "why it is refused"; did >/dev/null
    cmd_set --no-restart OPENFSD_P2P=on; is "$(did)" "cfg_begin;write OPENFSD_P2P;" "a setting for later"
    cmd_list_edit add OPENFSD_EDGE_KEYS k --force; is "$(did)" "cfg_begin;write OPENFSD_EDGE_KEYS;cluster_step_down;cfg_commit;" "a key with --force"
    UP="1=y 2=y 3=y"; cmd_set OPENFSD_P2P=on; is "$(did)" "cfg_begin;write OPENFSD_P2P;cluster_step_down;cfg_commit;" "a setting of a member that leads"
    echo OPENFSD_P2P=on >>"$ENVF"; UP="1=y 2=y 3=n"; cmd_unset OPENFSD_P2P && echo "unset restarts a member while another is away"; is "$(did)" "" "a refused unset"
    # a member of the core that no list has: seen by the one that leads, and taken out by a sync unless it runs
    { row a all 1 1 voter 10.0.0.1:7100; row b all 2 2 voter 10.0.0.2:7100; } | fleet
    FACTS=(['a|cluster_leader']=2 ['a|cluster_members']=7=x=true ['b|cluster_leader']=2 ['b|cluster_members']="1=10.0.0.1:7100=true,2=10.0.0.2:7100=true,3=10.0.0.3:7100=false")
    is "$(fleet_ghosts)" "3 10.0.0.3:7100 false" "a member no list has"; has "$(fleet_problems)" "$(tf T_cli_problem_ghost_off 3 10.0.0.3:7100)" "what status says of it"
    has "$(ghost_text 3 10.0.0.3:7100 true)" "openfsdctl fleet add USER@10.0.0.3 --role voter" "one that runs"
    FACTS['a|cluster_cut']=1; has "$(fleet_problems)" "$(tf T_cli_problem_group_cut a)" "a group that was cut short"; FACTS=()
    # when a group can be made
    in_cluster() { return 1; }
    echo OPENFSD_ROLE=all >"$ENVF"
    echo a >"$net/node-name"; fleet_group_may && echo "a core that is redundant can be made so again"
    { row a all 1 - - -; row b edge 2 - - -; } | fleet; fleet_group_may || echo "a core cannot be made redundant: $FLEET_NO"
    echo OPENFSD_ROLE=edge >"$ENVF"
    echo b >"$net/node-name"; fleet_group_may && echo "a group can be made from an edge"; has "$FLEET_NO" "$(tf T_fleet_group_not_edge a)" "where a group is made"
    # a group that no list knows: cut short, it can be done again; made by hand, it is left alone
    in_cluster() { :; }; echo a >"$net/node-name"; row a all 1 - - - | fleet
    fleet_group_may && echo "a group that was made by hand is taken apart"; has "$FLEET_NO" "$(tf T_fleet_group_foreign @ @ | cut -d@ -f3)" "a group made by hand"
    echo old >"$ENVF.before-group"; fleet_group_may || echo "a group that was cut short cannot be made again: $FLEET_NO"
    row a all 1 1 voter 10.0.0.1:7100 | fleet; group_cut && echo "a group in the list counts as cut short"; rm -f "$ENVF.before-group"
    # the list gets all three members in one go
    row a all 1 - - - | fleet; for n in a b c; do echo "c-$n" >"$net/$n.ckey"; echo "v-$n" >"$net/$n.v2key"; done; : >"$ENVF.before-group"; echo OPENFSD_ROLE=all >"$ENVF"
    s=$(fleet_serial); fs_group_record a 10.0.0.1:7100 root@b b 10.0.0.2:7100 b.example.org root@c c 10.0.0.3:7100 "" witness 2 3
    is "$(($(fleet_serial) - s))|$(fleet_peers)|$(fleet_field c 3)$(fleet_field c 4)" "1|1@10.0.0.1:7100#c-a,2@10.0.0.2:7100#c-b,3@10.0.0.3:7100#c-c/witness|witness" "the group in the list"
    [ ! -e "$ENVF.before-group" ] || echo "a group that is done counts as cut short"
    # Back to one server, a minute or weeks after the group began. The accounts are the ones the group has now, and a
    # setting that was changed since then stays. giveup WHAT SETUP: what is left, as one line
    giveup() (
        RUN=$net/undo ETC=$net/undo DATA=$net/undo/data ENVF=$net/undo/env QUIET=1 RUN_LOG='' LOGF=/dev/null made=1 up=0 lead=1 there='' GP=()
        rm -rf "$RUN"; mkdir -p "$DATA/cluster" "$DATA/backups"
        echo from-before >"$DATA/openfsd.db"; echo from-the-group >"$DATA/cluster/store.db"
        printf 'OPENFSD_P2P=on\nOPENFSD_V2_KEY=/old.key\n' >"$ENVF.before-group"
        printf 'OPENFSD_P2P=off\nOPENFSD_CLUSTER_ID=lab\nOPENFSD_CLUSTER_NODE_ID=1\nOPENFSD_CLUSTER_PEERS=x\nOPENFSD_CLUSTER_LISTEN=y\nOPENFSD_V2_KEY=/new.key\n' >"$ENVF"
        root_fn() { "$@"; }; chown() { :; }; chgrp() { :; }; sleep() { :; }
        log() { echo "$*"; }
        in_cluster() { [ -n "$(env_or OPENFSD_CLUSTER_ID "")" ]; }
        readyz() { echo "{\"cluster\":{\"writable\":$([ $lead = 1 ] && echo true || echo false)}}"; }
        # AWAY: who does not answer. offb, offc: what openfsdctl says there when it is told to stop. mine: the last change in our log
        AWAY='' offb="off 5" offc="off 5" mine=5
        ocluster() { [ "$1" = status ] && echo "{\"leader\":$lead,\"applied\":5,\"commit\":5,\"last_index\":$mine,\"members\":[]}"; }
        cmd_backup() { [ $made = 1 ] && cp "$DATA/cluster/store.db" "$1"; }
        svc() { echo "svc $1"; }; health() { :; }; wait_healthy() { return $up; }
        ssh_to() { case " $AWAY " in *" ${1#root@} "*) return 255 ;; esac; }
        push_ctl() { [ -n "$new" ] && offb=$new; }; new=''
        target_ctl() { local v=off${1#root@}; echo "${1#root@}:${*:2}" >>"$RUN/there"; [ "$2" != group-off ] || echo "${!v}"; }
        for n in a b c; do echo "c-$n" >"$RUN/$n.ckey"; echo "v-$n" >"$RUN/$n.v2key"; done
        group_plan_write a 10.0.0.1:7100 root@b b 10.0.0.2:7100 b.example.org root@c c 10.0.0.3:7100 "" witness 2 3
        printf '%s\n' b c >"$ETC/group-started"; : >"$RUN/b.installed"; : >"$RUN/c.installed"
        eval "$2"
        "$1" root@b b root@c c 2>&1 </dev/null
        echo "status $? plan $(ls "$ETC" | grep -c 'group-plan\|group-started\|before-group') db $(cat "$DATA/openfsd.db") env $(sed 's/OPENFSD_//' "$ENVF" | paste -sd, -) kept $(cat "$DATA"/openfsd.db.before-group.* 2>/dev/null) there $(cat "$RUN/there" 2>/dev/null)"
    ) # (now_ says it to the file in RUN and to the output)
    got=$(giveup fs_group_giveup '' | tr '\n' ' ')
    has "$got" "status 0 plan 0 db from-the-group env P2P=off,V2_KEY=/old.key kept from-before" "one server again"
    has "$got" "b:group-off c-a c:group-off c-a" "the other two do not go on as the group"
    has "$got" "$(tf T_fleet_back_done_kept @ | cut -d@ -f1)$net/undo/data/openfsd.db.before-group." "what is said"
    got=$(giveup fs_group_giveup made=0 | tr '\n' ' '); has "$got" "$T_fleet_back_no_copy" "accounts that cannot be copied"
    has "$got" "status 1 plan 3 db from-before env P2P=off,CLUSTER_ID=lab" "nothing is given up without them"; has "$got" "b:group-on c-a c:group-on c-a" "and the group goes on"; case $got in *"svc stop"*) echo "the group is stopped all the same" ;; esac
    # Two of the three are a core without this server. It leaves only when one of the others is off for certain and has
    # nothing that is not here: by hand, and in the undo of a run, which nobody looks at. "No answer" is not "off"
    stays() { # WHAT SETUP REASON...: the group stays, with everything that is needed to go on, and says why and what is next
        got=$(giveup "$1" ": >\"\$RUN/seeded\"; $2" | tr '\n' ' ')
        case $got in *"status 0"* | *"svc stop"* | *"$T_fleet_group_undone"* | *"$(tf T_fleet_release_as_before b)"* | *"$T_fleet_back_done"* | *"$T_fleet_back_done_all"* | *"$(tf T_fleet_back_done_kept @ | cut -d@ -f1)"* | *"$(tf T_fleet_back_done_backup @ | cut -d@ -f1)"* | *"$(tf T_fleet_back_done_store @ | cut -d@ -f1)"* | *stop-disable*) echo "$1 ($2): two cores, and accounts are lost: $got" ;; esac
        has "$got" "plan $([ "${2%started*}" = "$2" ] && echo 3 || echo 2) db from-before env P2P=off,CLUSTER_ID=lab" "$1 ($2): what is left"
        has "$got" "$(tf T_fleet_stays b c @ | cut -d@ -f1)$3" "$1 ($2): why"
        has "$got" "$(tf T_fleet_stays_next b c 7100 b c)" "$1 ($2): what is next"
    }
    for v in fs_group_giveup fs_group_undo; do
        stays $v 'lead=0 AWAY="b c"' "$(tf T_fleet_stays_why_away b); $(tf T_fleet_stays_why_away c). $T_fleet_stays_no_logins"
        stays $v 'AWAY="b c"' "$(tf T_fleet_stays_why_away b); $(tf T_fleet_stays_why_away c). $(tf T_fleet_stays_next b c 7100 b c)"
        stays $v 'lead=0 offb=newer' "$(tf T_fleet_stays_why_newer b)"; case $got in *c:group*off*) echo "$v: a group that works without this server is stopped" ;; esac
        stays $v 'lead=0 AWAY=b offc=newer' "$(tf T_fleet_stays_why_away b); $(tf T_fleet_stays_why_newer c)"
        stays $v 'lead=2' "$T_fleet_stays_why_behind"; case $got in *group-off*) echo "$v: the others are stopped, though they are ahead" ;; esac
        stays $v 'lead=0 mine=6' "$T_fleet_stays_why_open"
        stays $v 'offb="off 9" AWAY=c' "$(tf T_fleet_stays_why_newer b); $(tf T_fleet_stays_why_away c)"; has "$got" "b:group-on c-a again" "$v: it runs again"
        stays $v 'offb="off ?" offc="off ?"' "$(tf T_fleet_stays_why_silent b)"
        stays $v 'offb=on AWAY=c' "$(tf T_fleet_stays_why_runs b)"
        stays $v 'offb=other AWAY=c' "$(tf T_fleet_stays_why_left b); $(tf T_fleet_stays_why_away c)"
        stays $v 'AWAY="b c"; rm "$ETC/group-started"' "$(tf T_fleet_stays_why_away b)"
        for how in AWAY=b 'lead=0 AWAY=c' 'offb="off ?"' 'AWAY="b c"; echo b >"$ETC/group-started"' 'offb="Usage: openfsdctl" new="off 5" AWAY=c' 'lead=0 AWAY="b c"; : >"$ETC/group-started"'; do
            got=$(giveup $v ": >\"\$RUN/seeded\"; $how" | tr '\n' ' '); has "$got" "db from-the-group env P2P=off,V2_KEY=/old.key" "$v ($how): one of the others is off, so this server can go"
        done
        has "$(giveup $v ": >\"\$RUN/seeded\"; AWAY=b" | grep group-off)" "c:group-off c-a" "$v: who leads stops the others whatever they have"
        has "$(giveup $v ": >\"\$RUN/seeded\"; lead=0" | grep group-off)" "b:group-off c-a 5" "$v: who does not lead says what it has"
    done
    unset -f stays
    # on the other two: stopped for good, and the last change that it has is noted
    (
        DATA=$net/off ENVF=$net/off/env; mkdir -p "$DATA/cluster"; echo log >"$DATA/cluster/raft.log"; ix=7
        if ! stat -c %n / >/dev/null 2>&1; then # on a Mac: group_mark's, in the words of its own stat
            mkdir "$net/off/bin"; printf '#!/bin/sh\nshift 2\nexec /usr/bin/stat -f "%%N %%i %%z %%m" "$@"\n' >"$net/off/bin/stat"; chmod +x "$net/off/bin/stat"; PATH=$net/off/bin:$PATH
        fi
        member() { printf 'OPENFSD_CLUSTER_ID=lab\nOPENFSD_CLUSTER_NODE_ID=2\nOPENFSD_CLUSTER_PEERS="1@10.0.0.1:7100#%s,2@10.0.0.2:7100#c-b/voter"\n' "$1" >"$ENVF"; }
        state() { echo "$1" >"$net/off/active"; echo "$2" >"$net/off/enabled"; }; now_is() { echo "$(cat "$net/off/active") $(cat "$net/off/enabled")"; }
        in_cluster() { [ -n "$(env_or OPENFSD_CLUSTER_ID "")" ]; }
        ocluster() { [ -n "$ix" ] && [ "$(cat "$net/off/active")" = active ] && echo "{\"last_index\":$ix}"; }
        systemctl() {
            case "$*" in
            "is-active "*) cat "$net/off/active"; [ "$(cat "$net/off/active")" = active ] ;;
            "is-enabled "*) [ "$(cat "$net/off/enabled")" = enabled ] ;;
            "kill -s STOP "*) frozen=1; [ "$BUSY" = 0 ] || { BUSY=$((BUSY - 1)); ix=$((ix + 1)); echo more >>"$DATA/cluster/raft.log"; } ;;
            "kill -s CONT "*) frozen=0 ;;
            "stop "*) [ -z "$LATE" ] || echo more >>"$DATA/cluster/raft.log"; [ -n "$STUCK" ] || echo inactive >"$net/off/active"; [ "$frozen" = 0 ] || echo "stopped while it was frozen: it goes on first" >&2 ;;
            "kill -s KILL "*) frozen=0 ;;
            "disable "*) echo disabled >"$net/off/enabled" ;; "enable "*) echo enabled >"$net/off/enabled" ;; "start "*) echo active >"$net/off/active" ;;
            esac
        }
        STUCK='' BUSY=0 LATE='' frozen=0; member c-a; state active enabled
        is "$(cmd_group_off c-a 6)|$(now_is)" "newer|active enabled" "a member with newer accounts is not stopped"
        is "$(cmd_group_off other 6)|$(now_is)" "other|active enabled" "a server of another network is left alone"
        is "$(ix=''; cmd_group_off c-a 6)|$(now_is)" "silent|active enabled" "one that does not say what it has"
        is "$(cmd_group_off c-a 7)|$(now_is)" "off 7|inactive disabled" "stopped, and off after a reboot too"
        command sleep 0.02; is "$(cmd_group_off c-a 7)" "off 7" "once more: what it had is noted"
        cmd_group_on c-a again; is "$(now_is)|$(ls "$DATA/cluster")" "active enabled|raft.log" "it runs again, also after a reboot"
        state inactive disabled; cmd_group_on c-a again; is "$(now_is)" "inactive disabled" "one that somebody else stopped stays so"; cmd_group_on c-a; is "$(now_is)" "active enabled" "a group that is finished after all"
        is "$(ix=''; cmd_group_off c-a)|$(now_is)" "off ?|inactive disabled" "stopped, but nobody knows what it had"
        cmd_group_on c-a; cmd_group_off c-a >/dev/null; command sleep 0.02; echo more >>"$DATA/cluster/raft.log"; is "$(cmd_group_off c-a 7)" "off ?" "it ran since then: the note does not count"
        # what it agrees on with the third one after it said what it has: it is asked again, or nobody knows
        state active enabled; is "$(BUSY=1; cmd_group_off c-a 7)|$(now_is)" "newer|active enabled" "a change between the question and the end"
        is "$(BUSY=3; cmd_group_off c-a)|$(now_is)" "off 10|inactive disabled" "three changes, one after the other"
        state active enabled; is "$(BUSY=99; cmd_group_off c-a 200)|$(now_is)" "silent|active enabled" "one that never comes to rest"
        state active enabled; is "$(LATE=1; cmd_group_off c-a 7)|$(now_is)" "off ?|inactive disabled" "a change while it stops"
        rm "$DATA/cluster"/*; is "$(cmd_group_off c-a)" "off 0" "one that never had anything"
        STUCK=1; state active enabled; is "$(cmd_group_off c-a)" on "one that does not stop"
    )
    # cut short before it was a member: its settings are its own, whatever is still beside them
    got=$(giveup fs_group_giveup 'printf "OPENFSD_P2P=off\n" >"$ENVF"' | tr '\n' ' '); has "$got" "status 0 plan 0 db from-before env P2P=off kept " "a try that never got to the group"
    # in the same run it is given up in any case, and what is where is said
    has "$(giveup fs_group_undo ': >"$RUN/seeded"; made=0' | tr '\n' ' ')" "$(tf T_fleet_back_done_store @ | cut -d@ -f1)$net/undo/data/cluster.failed." "a group that is given up without a backup"
    has "$(giveup fs_group_undo ': >"$RUN/seeded"; echo OPENFSD_DB=postgres://x >>"$ENVF"' | tr '\n' ' ')" "$(tf T_fleet_back_done_backup @ | cut -d@ -f1)$net/undo/data/backups/openfsd-cluster-" "a server that had its accounts in PostgreSQL"
    has "$(giveup fs_group_undo ': >"$RUN/seeded"' | tr '\n' ' ')" "$T_fleet_group_undone" "the undo of a run"
    got=$(giveup fs_group_undo ': >"$RUN/seeded"; up=1' | tr '\n' ' '); case $got in *"$T_fleet_group_undone"*) echo "a way back that did not work is called done" ;; esac
    has "$got" "make-group --cancel" "how it goes on when the way back did not work"
    unset -f giveup
    # ... and one that works, with all three there, is not given up when somebody does the same again: it is finished
    row a all 1 - - - | fleet; echo a >"$net/node-name"; for n in a b c; do echo "c-$n" >"$net/$n.ckey"; echo "v-$n" >"$net/$n.v2key"; done
    (root_fn() { "$@"; }; group_plan_write a 10.0.0.1:7100 root@b b 10.0.0.2:7100 b.example.org root@c c 10.0.0.3:7100 "" witness 2 3)
    printf 'OPENFSD_ROLE=all\n' | tee "$ENVF" >"$ENVF.before-group"; rm -f "$net"/{a,b,c}.*key "$net/recorded"
    try() { ( # ARGS of make-group
        installed() { :; }; cluster_caught_up() { [ "$WORKS" = 1 ]; }; readyz() { echo '{"cluster":{"writable":true}}'; }
        fleet_make_group() { echo "again with $3 and $7"; }; fleet_newest() { :; }; fleet_refresh() { :; }; fleet_push() { :; }; fs_group_ports() { :; }; ssh_to() { :; }; target_ctl() { echo "$*" >>"$net/told"; }
        target_look() { TF=([hostname]="${1#*@}" [mark]="$1" [primary_ip]=10.0.0.9); }; fleet_vet() { VET_NO='' VET_ASK=''; }
        cmd_fleet_group "$@") 2>&1 </dev/null; }
    is "$(cat "$net/group-started")" "" "nobody was told to start yet"
    (shared_from() { :; }; target_set() { return 1; }; as_root() { "$@"; }; echo p >"$net/peers"; fs_group_start_other root@b lab 2 h 10.0.0.2:7100 2 b); is "$(cat "$net/group-started")" b "from the first try on it may run"
    WORKS=1; has "$(try root@b root@x)" "$(tf T_cli_group_works b root@b c root@c)" "other servers than the ones it has"
    rm -f "$net/told"; has "$(try root@b root@c witness)" "$(tf T_fleet_group_done a b c)" "a group that works"
    is "$(cat "$net/terrain")" "b c" "the terrain of a new group"
    is "$(paste -sd, "$net/told")" "root@b group-on c-a,root@c group-on c-a" "openfsd starts with the machine on both again"
    is "$(fleet_peers)|$(ls "$net" | grep -c 'before-group\|group-plan')" "1@10.0.0.1:7100#c-a,2@10.0.0.2:7100#c-b,3@10.0.0.3:7100#c-c/witness|0" "the list after it"
    row a all 1 - - - | fleet; echo x >"$ENVF.before-group"; for n in a b c; do echo "c-$n" >"$net/$n.ckey"; echo "v-$n" >"$net/$n.v2key"; done
    (root_fn() { "$@"; }; group_plan_write a 10.0.0.1:7100 root@b b 10.0.0.2:7100 b.example.org root@c c 10.0.0.3:7100 "" witness 2 3)
    WORKS=0; has "$(try)" "again with root@b and root@c" "a group that does not work: the same servers once more"
    (group_cut) || echo "a try that was cut short before this server was a member is not seen"
    rm -f "$ENVF.before-group" "$net/group-plan" "$net/node-name"; unset -f try
    # an ssh that shares a connection ends at the terminal's Ctrl-C even when it is told to ignore it, and the command on the
    # other machine goes on. So a step runs it in a group of its own
    if command -v perl >/dev/null; then
        for how in own_group ''; do
            cat >"$net/ctrl-c.sh" <<EOF
OPENFSDCTL_SOURCE_ONLY=1 . "$S"; ctl_consts
RUN=$net LOGF=/dev/null
log_start() { RUN_LOG=$net/ctrl-c.log; : >"\$RUN_LOG"; }
[ -n "$how" ] || own_group() { "\$@"; }
far() { own_group perl -e '\$SIG{INT} = sub { exit 255 }; open F, ">$net/there"; close F; select undef, undef, undef, 0.7; exit 0'; }
steps_reset; step_add one far; step_add two true; S_AFTER=true
steps_run_plain x; echo "\${S_STATE[0]}" >"$net/ctrl-c.said"
EOF
            rm -f "$net/there" "$net/ctrl-c.said"
            (
                set -m # as a terminal has it: the signal goes to all of the group in front
                bash "$net/ctrl-c.sh" >/dev/null 2>&1 </dev/null &
                for _ in $(seq 100); do [ ! -e "$net/there" ] || break; command sleep 0.05; done
                command sleep 0.1; kill -INT -- -$!; wait $!
            ) 2>/dev/null
            is "$(cat "$net/ctrl-c.said")" "$([ -n "$how" ] && echo ok || echo fail)" "a step at Ctrl-C (${how:-as it was})"
        done
    fi
    # an address that only this computer has for a server stays here, whatever the others say
    { row a all 1 - - -; row b edge 2 - - -; } | fleet
    fleet_ssh_here a root@prod; is "$(fleet_ssh a) $(fleet_ssh b) $(fleet_field a 2)" "root@prod root@b root@a" "an address of our own"
    { printf 'serial\t99\nnetwork\ttest\n'; row new all 1 - - - | sed 's/v-new/v-a/'; } | fleet_put; is "$(fleet_ssh new)" root@prod "after a newer list, and another name"
    case $(cat "$FLEET") in *prod*) echo "it is in the list that the others get" ;; esac
    is "$(node_ssh() { unset -f node_ssh; eval "$(sed -n '/^node_ssh() {/,/^}/p' "$S")"; ssh_to() { echo "$1"; }; node_ssh "$@"; }; node_ssh new true)" root@prod "where the commands go"
    { row a all 1 - - -; row b edge 2 - - -; } | fleet; fs_note_ssh a root@new.example.org; is "$(fleet_ssh a)" root@new.example.org "an address that is changed for all"
    got=$( # fleet connect
        installed() { return 1; }; fs_connect() { :; }; fleet_push() { echo "PUSHED"; }; fleet_table() { :; }; fleet_refresh() { FACTS['a|unreachable']=1; }; log() { :; }
        ssh_to() { case $2 in *fleet.conf) cat "$net/theirs" ;; *" key") echo v-a ;; esac; }
        { printf 'serial\t99\nnetwork\ttest\n'; row a all 1 - - -; } >"$net/theirs"; echo >"$FLEET"
        cmd_fleet_connect root@prod 2>&1; echo "here $(fleet_ssh a), in the list $(fleet_field a 2)"
    )
    has "$got" "here root@prod, in the list root@a" "fleet connect"; case $got in *PUSHED*) echo "every server gets the address that only this computer has" ;; esac
    rm -f "$FLEET.here"; FACTS=()
    # Ctrl-C, or a lost connection, in the middle: the step ends, the next one does not begin, and things are put back
    for sig in INT HUP TERM PIPE; do
        rm -f "$net"/step.*
        (
            unset -f sleep log
            me=$BASHPID
            steps_reset
            step_add one sh -c "kill -$sig $me; sleep 0.2; touch $net/step.one"
            step_add two touch "$net/step.two"
            S_AFTER="touch $net/step.back"
            steps_run_plain x && echo "steps that were stopped count as done"
            exit 0
        ) >/dev/null 2>&1 </dev/null
        is "$(cd "$net" && ls step.* | paste -sd' ' -)" "step.back step.one" "steps stopped by $sig"
    done
    # the screens: what they say, and that a server that is off holds up nothing
    unset -f sleep log
    ui_glyphs; W=74 COLS=80 ROWS=24 ASK_OPEN=0 OPENFSD_CTL_CALLER='' NET_TOP='' NET_WRONG=''
    C_WARN='' C_OK='' C_ERR='' C_D='' C_0=''
    line() { local i; for i in "${!M_KEYS[@]}"; do [ "${M_KEYS[i]}" != "$1" ] || printf '%s|%s|%s' "${M_LABELS[i]}" "${M_RIGHT[i]}" "${M_DESCS[i]}" | tr -s ' '; done; }
    { row a all 1 1 voter 10.0.0.1:7100; row b all 2 2 voter 10.0.0.2:7100; row w witness - 3 witness 10.0.0.3:7100; row e edge 4 - - -; } | fleet
    good=(ctl_proto=1 installed=1 active=active healthy=1 state=running state_kind=ok "fleet_serial=$(fleet_serial)" "fleet_sum=$(fleet_sum)")
    FACTS=()
    facts_read a < <(printf '%s\n' "${good[@]}" version=v2.1.0 cluster_leader=1 fsd_clients=20)
    facts_read b < <(printf '%s\n' "${good[@]}" version=v2.0.0 cluster_leader=1 fsd_clients=1)
    facts_read w < <(printf '%s\n' "${good[@]}" version=v2.1.0 cluster_leader=1)
    facts_read e < <(printf '%s\n' unreachable=1 "short=no answer" "why=e does not answer." "fix=do this" "seen=$(now)" version=v2.1.0)
    net_items
    has "$M_INTRO" "$(tf T_servers_facts_both "$(tn T_servers_servers 4 4)" "$(tn T_servers_clients 21 21)" v2.1.0) $(tf T_servers_not_well e)" "what the Network screen says"
    has "$(line n:a)" "a $T_roles_core_leads 20 $G_DOT $T_fleet_state_healthy||" "the server that leads"
    has "$(line n:b)" "b $T_roles_core 1 $G_DOT $T_fleet_state_healthy|v2.0.0|$(tf T_servers_behind v2.0.0 v2.1.0)" "a server with another version"
    has "$(line n:w)" "w $T_roles_witness - $G_DOT $T_fleet_state_healthy|" "a witness"
    has "$(line n:e)" "e $T_roles_edge - $G_DOT $(tf T_fleet_state_last_seen "no answer" @ | cut -d@ -f1)" "a server that is off"
    has "$(line n:e)" "e does not answer. $T_servers_off_fix" "why it is off"
    FACTS['e|fix']=''; net_items; has "$(line n:e)" "$T_servers_off" "a server that is off, and nothing is known to do"; FACTS['e|fix']="do this"; net_items
    [ -z "$(line group)" ] || echo "a redundant core is offered to be made redundant"
    FACTS['b|fleet_serial']=1; net_items; has "$M_INTRO" "$T_servers_old_list" "two lists"
    FACTS['a|cluster_cut']=1; net_items; has "$M_INTRO" "$(tf T_servers_cut_on a "$T_servers_group")" "a try that was cut short"; FACTS['a|cluster_cut']=''
    node_items e; has " ${M_KEYS[*]} " " fix again edit remove " "what a server that is off offers"; has "$M_INTRO" "$(tf T_server_last_answer_version "$(when "${FACTS['e|seen']}")" v2.1.0)" "since when it is off"
    node_items a; has " ${M_KEYS[*]} " " facts perf logs restart backup edit remove " "what a core server offers"
    node_items b; has " ${M_KEYS[*]} " " update " "a server that is behind"
    FACTS['b|active']=inactive FACTS['b|healthy']=0 FACTS['b|state']=stopped FACTS['b|state_kind']=err FACTS['b|health']="stopped since 1 Jan 10:00"
    node_items b; case " ${M_KEYS[*]} " in *" restart "*) echo "a stopped server can be restarted, but it can only be started" ;; *" start "*) ;; *) echo "a stopped server cannot be started" ;; esac
    # what adding a server does to the others, and what one more vote is good for
    has "$(installed() { :; }; bin_version() { echo v2.1.0; }; add_says voter)" "$(tf T_add_says_core v2.1.0)$(edges_text)" "adding a voter"; [ -n "$(edges_text)" ] || echo "adding a voter does not say that the edges restart"
    is "$(installed() { :; }; bin_version() { echo v2.1.0; }; add_says witness; echo; add_says spare)" "$(tf T_add_says_witness v2.1.0)"$'\n'"$(tf T_add_says_core v2.1.0) $T_add_says_nothing" "adding a witness or a spare"
    is "$(ui_menu() { echo "$2"; }; { row a all 1 1 voter 10.0.0.1:7100; } | fleet; scr_role voter; { row a all 1 1 voter 10.0.0.1:7100; row b all 2 2 voter 10.0.0.2:7100; row c all 3 3 voter 10.0.0.3:7100; } | fleet; scr_role voter)" "$(tn T_roles_votes 1 1) $T_roles_votes_help"$'\n'"$(tn T_roles_votes 3 3) $T_roles_votes_help" "how many vote"
    # nobody can log in while a core of one or two restarts
    has "$(net_logins a)" "" "logins"; is "$(net_logins e)" "" "an edge that restarts"
    { row a all 1 1 voter 10.0.0.1:7100; row b all 2 2 voter 10.0.0.2:7100; } | fleet; has "$(net_logins a)" "$(tf T_servers_no_logins_two a)" "a core of two"
    # names and addresses that are offered
    TF=([hostname]=b.example.org [primary_ip]=10.0.0.9 [public_ip]=203.0.113.9); is "$(free_name)" b-2 "a name that is in use"
    is "$(target_host root@10.0.0.9)|$(target_host root@x.example.org:22)" "203.0.113.9|x.example.org" "the address for clients"
    is "$(target_caddr)" "10.0.0.9:7100" "the address in the core"
    row a all 1 - - - | sed 's/a.example.org/10.0.0.1/' | fleet; is "$(target_host root@10.0.0.9)" 10.0.0.9 "the address in a private network"
    # and of machines that have only IPv6
    TF=([hostname]=b.example.org [primary_ip]=2001:db8::9 [public_ip]=2001:db8::9); is "$(target_host 'root@[2001:db8::7]:22')|$(target_host root@2001:db8::7)|$(target_host root@b)" "2001:db8::7|2001:db8::7|2001:db8::9" "the IPv6 address for clients"
    is "$(target_caddr)" "[2001:db8::9]:7100" "the IPv6 address in the core"
    TF=([hostname]=b.example.org [primary_ip]=fd00::9 [public_ip]=2001:db8::9)
    row a all 1 1 voter '[fd00::1]:7100' | fleet; is "$(target_caddr)" "[fd00::9]:7100" "the private IPv6 address in the core"
    row a all 1 1 voter '[2001:db8::1]:7100' | fleet; is "$(target_caddr)" "[2001:db8::9]:7100" "the public IPv6 address in the core"
    for v in 10.0.0.5:7100 '[fd00::5]:7100'; do v_caddr "$v" >/dev/null || echo "$v is no address in the core"; done
    for v in fd00::5 '[fd00::5]' b.example.org:7100 '[b]:7100'; do ! v_caddr "$v" >/dev/null || echo "$v is an address in the core"; done
    for v in 'root@[2001:db8::7]:2222 root@2001:db8::7 2222' 'root@2001:db8::7 root@2001:db8::7 -' 'root@[2001:db8::7] root@2001:db8::7 -' 'root@b:2222 root@b 2222' 'root@b root@b -'; do
        read -r x y z <<<"$v"; ssh_args "$x"; p=-; for ((i = 0; i < ${#SSH_ARGS[@]}; i++)); do [ "${SSH_ARGS[i]}" != -p ] || p=${SSH_ARGS[i + 1]}; done; is "$SSH_DEST $p" "$y $z" "how ssh is told $x"
    done
    for v in ::1 fd12::1 FE80::1 10.1.2.3 100.64.0.1; do is_private_ip "$v" || echo "$v is not private"; done
    for v in 2001:db8::1 203.0.113.9 fd.example.org 100.128.0.1; do ! is_private_ip "$v" || echo "$v is private"; done
    is "$(in_url 2001:db8::1):80 $(in_url '[::1]'):80 $(in_url a.b):80 $(norm_host 'http://[2001:DB8::1]/x') $(norm_host '2001:db8::1')" "[2001:db8::1]:80 [::1]:80 a.b:80 2001:db8::1 2001:db8::1" "an address before a port"
    is "$(W_PUB=2001:db8::1 dns_text T_setup_https_why_nowhere T_setup_https_why_nowhere_unknown x.org)" "$(tf T_setup_https_why_nowhere x.org AAAA 2001:db8::1)" "the DNS record of an IPv6 address"
    is "$(getent() { [ "$1" != ahostsv4 ] || return 0; printf '%s\n' '::ffff:192.0.2.1 STREAM' '2001:db8::5 STREAM x' '2001:db8::6 DGRAM'; }; resolve_host x.org)" 2001:db8::5 "a name with IPv6 only"
    (W_PUB=203.0.113.9 W_LAN=10.0.0.9; ip() { echo '2: eth0    inet6 2001:db8::9/64 scope global'; }; own_ip 2001:db8::9 && own_ip 10.0.0.9 && own_ip ::1 && ! own_ip 2001:db8::99 && ! own_ip 2001:db8:: && ! own_ip '' && ! own_ip 192.0.2.1) || echo "which addresses are this machine's"
    is "$(as_root() { echo "$*"; }; fw_kind() { echo firewalld; }; conf_or() { :; }; as_root_kv() { :; }; log() { :; }; fw_open 7100/udp '[fd00::5]'; fw_open 7100/udp 10.0.0.5)" "firewall-cmd -q --permanent --add-rich-rule=rule family=ipv6 source address=fd00::5 port port=7100 protocol=udp accept
firewall-cmd -q --reload
firewall-cmd -q --permanent --add-rich-rule=rule family=ipv4 source address=10.0.0.5 port port=7100 protocol=udp accept
firewall-cmd -q --reload" "the firewall for one other server"
    v_new_node a >/dev/null && echo "a name in use is taken"; v_new_node c || echo "a new name is refused"
    exit 0
) >"$together/network" 2>&1 || fail "the tests of the network did not run to their end"
while IFS= read -r l; do fail "network: $l"; done <"$together/network"

# ---- a move from an older server, cut short anywhere: no database gets lost --------------
# The file work of a move (legacy_record, legacy_import, legacy_back) with stand-ins for the
# server and systemd. tests/upgrade/installer.sh does the same with real ones.
# shellcheck disable=SC2034 # used by the functions of install.sh
moving() ( # ours|own|none|rest: where the databases are, or the tests after those; each in a folder of its own
    part=$1 moves=$together/$1
    mkdir "$moves"
    HAS_SYSTEMD=0 QUIET=1 RUN_LOG='' LOGF=/dev/null RUN=$moves/run ETC=$moves/etc OLDD=$moves/etc/old-server
    DATA=$moves/data ENVF=$moves/etc/openfsd.env BIN=$moves/openfsd SVC_USER=$(id -un)
    UPD_LOCK=$moves/lock # the real one is in /run: only root can write it, and then it is this machine's own
    declare -A LG=()
    id() { echo 0; } # root_fn runs things right here, as for root
    chown() { :; }
    legacy_source() { printf '%s\n' "$SRC"; }
    # shellcheck disable=SC2016
    stand_in='#!/bin/sh\n# OPENFSD_V2_PUBLIC_HOST\n[ "$1" = migrate ] || exit 0\n[ -z "$MIGRATE_FAILS" ] || exit 1\necho new password_hash >"$3"\n'
    printf '%b' "$stand_in" >"$BIN"
    chmod +x "$BIN"
    export MIGRATE_FAILS=''
    at() { echo "$1" >>"$moves/points"; [ "$1" != "$CUT" ]; }
    state() { (cd "$moves" && grep -r . data old etc/openfsd.env 2>/dev/null | grep -v 'new-server\|incoming' | LC_ALL=C sort); }
    begin() { # LAYOUT
        rm -rf "${moves:?}"/{run,etc,data,old,points}
        mkdir -p "$moves"/{run,etc,data,old}
        echo SETTING=1 >"$ENVF"
        SRC=$moves/old/openfsd.db
        case $1 in
        ours) SRC=$DATA/openfsd.db ;; # the old server's database is where ours goes
        own) echo own password_hash >"$DATA/openfsd.db"; echo own-wal >"$DATA/openfsd.db-wal"; echo old >"$SRC" ;;
        none) echo old >"$SRC" ;;
        esac
        [ "$1" = ours ] && { echo old >"$SRC"; echo old-shm >"$SRC-shm"; }
        echo old-wal >"$SRC-wal"
        CUT=''
        before=$(state)
    }
    move() { legacy_record '' && legacy_import '' && keep_files "$ENVF" && echo SETTING=2 >"$ENVF" && echo new-wal >"$DATA/openfsd.db-wal"; }
    bad() { echo "$*" >>"$moves/failed"; }
    as_before() { [ "$(state)" = "$before" ] || bad "$1: not as it was before: $(state | tr '\n' ' ')"; }
    for layout in ${part#rest}; do
        begin $layout
        move || bad "$layout: the move does not work"
        [ "$(cat "$DATA/openfsd.db")" = 'new password_hash' ] || bad "$layout: the new database is not there"
        forward=$(sort -u "$moves/points")
        : >"$moves/points"
        legacy_back || bad "$layout: no way back"
        as_before "$layout, taken back at the end"
        back=$(sort -u "$moves/points")
        printf '%s\n' $forward $back >"$moves/passed"
        legacy_back && bad "$layout: a second way back does something"
        as_before "$layout, taken back twice"
        begin $layout
        MIGRATE_FAILS=1
        move && bad "$layout: a failed import is not noticed"
        MIGRATE_FAILS=''
        legacy_back || bad "$layout: no way back from a failed import"
        as_before "$layout, the import fails"
        for p in $forward; do
            begin $layout
            CUT=$p
            W_MOVER=999999999 # of an openfsdctl that is gone
            move && bad "$layout: not cut at $p"
            CUT='' W_MOVER=''
            rm -f "$RUN/old-stopped"
            legacy_settle || bad "$layout: no way back from $p"
            as_before "$layout, cut at $p"
        done
        for p in $back; do
            begin $layout
            move || bad "$layout: the move does not work"
            CUT=$p
            legacy_back && bad "$layout: the way back is not cut at $p"
            CUT=''
            legacy_back || bad "$layout: no way back from $p"
            as_before "$layout, the way back cut at $p"
        done
        # finished: the way back leaves the new server's database, except where the old one belongs
        begin $layout
        move && note place "$moves/unit" - && legacy_retire && legacy_back || bad "$layout: no way back after the move"
        case $layout in ours) want=old ;; *) want='new password_hash' ;; esac
        [ "$(cat "$DATA/openfsd.db")" = "$want" ] || bad "$layout: rollback leaves the wrong database"
        [ $layout = own ] && [ "$(cat "$DATA"/openfsd.db.before-import.*[0-9])" != 'own password_hash' ] && bad "own: the server's own database is not kept"
        [ $layout = ours ] && [ "$(cat "$DATA"/openfsd.db.new-server.*[0-9])" != 'new password_hash' ] && bad "ours: the new server's database is not kept"
    done
    [ "$part" = rest ] || exit 0
    # a move that another openfsdctl is making is left alone
    if [ -r /proc/self/stat ]; then
        begin own
        move
        (W_MOVER=1; legacy_settle) && bad "a move in progress is taken back by another openfsdctl"
        [ "$(cat "$DATA/openfsd.db")" = 'new password_hash' ] || bad "a move in progress is taken back"
    fi
    # in the EXIT trap a finished move is finished: "return" without a number gives the status from before the trap there
    begin ours
    if (trap 'legacy_undo; exit 0' EXIT; move && note place "$moves/unit" - && legacy_retire && exit 0; exit 1) 2>/dev/null; then :; fi
    [ "$(cat "$DATA/openfsd.db")" = 'new password_hash' ] && [ -f "$OLDD/parts" ] || bad "a finished move is taken back at exit"
    # a settings file is replaced whole or not at all
    begin own
    # uninstall --purge removes what is ours, and nothing that is, or may be, an older server's
    if (
        SHARE=$moves/share CACHE=$moves/cache UNIT=$moves/sys/openfsd.service DROPIN_DIR=$moves/sys/openfsd.service.d
        DROPIN=$DROPIN_DIR/10-openfsdctl.conf UPD_SERVICE=$moves/sys/u.service UPD_TIMER=$moves/sys/u.timer
        CTL=$moves/ctl NOT_OURS=$ETC/not-ours SVC_USER=openfsd COMPLETION=$moves/sys/completion CADDY_DIR=$moves/sys/caddy
        for v in DATA ETC OLDD NOT_OURS SHARE CACHE UNIT DROPIN_DIR DROPIN UPD_SERVICE UPD_TIMER UPD_LOCK CTL BIN COMPLETION CADDY_DIR; do
            case ${!v} in "$moves"/?*) ;; *) bad "purge: $v is not in the test's folder"; exit 0 ;; esac
        done
        svc() { :; }
        systemctl() { :; }
        fw_ours() { echo 8000/tcp; }
        fw_close() { echo "$1" >>"$moves/sys/closed"; }
        stat() { case $2 in %a) echo 700 ;; *) echo "$OWNER" ;; esac; }
        id() { [ "${1:-}" = -u ] && echo 0; return 0; } # there is a user of every name
        install() { # without the owner, which takes root and a real user
            local a=()
            while [ $# -gt 0 ]; do case $1 in -o | -g) shift ;; *) a+=("$1") ;; esac; shift; done
            command install "${a[@]}"
        }
        userdel() { echo "$1" >"$moves/user-gone"; }
        machine() { # what an installation of ours leaves
            begin none
            rm -rf "${moves:?}"/{share,cache,sys,user-gone}
            mkdir -p "$DROPIN_DIR" "$SHARE" "$CACHE" "$CADDY_DIR"
            printf 'example.com {\n}\nimport %s\n' "$CADDY_DIR/openfsd.caddy" >"$CADDY_DIR/Caddyfile"
            : >"$CADDY_DIR/openfsd.caddy"
            OWNER=openfsd
            echo 'EnvironmentFile=-/etc/openfsd/openfsd.env' >"$UNIT"
            printf '%b' "$stand_in" >"$BIN"
            chmod +x "$BIN"
            : >"$NOT_OURS"
            echo 'the new one: password_hash' >"$DATA/openfsd.db"
            echo key >"$DATA/openfsd-v2.key"
        }
        stays() { # WHAT: the data and the user are still there
            cmd_uninstall --purge --yes
            [ -s "$DATA/openfsd.db" ] || bad "purge, $1: THE DATABASE IS GONE"
            [ ! -e "$moves/user-gone" ] || bad "purge, $1: the user is gone"
        }
        machine
        cmd_uninstall --purge --yes
        [ ! -e "$DATA" ] && [ ! -e "$ETC" ] && [ ! -e "$SHARE" ] && [ ! -e "$UNIT" ] && [ ! -e "$BIN" ] && [ -e "$moves/user-gone" ] || bad "purge: something of ours is left: $(find "$moves" | tr '\n' ' ')"
        [ "$(cat "$moves/sys/closed")" = 8000/tcp ] && [ ! -e "$CADDY_DIR/openfsd.caddy" ] && [ "$(tr '\n' ' ' <"$CADDY_DIR/Caddyfile")" = "example.com { } " ] || bad "purge: the firewall or Caddy keeps what was opened for this server"
        machine; echo "folder $DATA" >"$NOT_OURS"; echo "user openfsd" >>"$NOT_OURS"
        stays "the folder was there before"
        machine; rm "$NOT_OURS"; echo 'an old one' >"$DATA/openfsd.db"
        stays "an old server's database under our user"
        machine; rm "$NOT_OURS"; echo '[Service]' >"$UNIT"
        stays "the unit is not ours"
        [ -e "$UNIT" ] || bad "purge: a unit that is not ours is gone"
        machine; OWNER=somebody
        stays "another owner"
        for l in olddb owner place; do
            machine; mkdir -p "$OLDD"; printf 'stamp\t1\n%s\tx\ty\n' $l >"$OLDD/parts.done"
            stays "an old server was put back ($l)"
        done
        machine; mkdir -p "$OLDD"; printf 'olddb\tx\ty\ndone\n' >"$OLDD/parts"; echo old >"$DATA/openfsd.db.old-server.1"
        cmd_uninstall --purge --yes
        [ -s "$DATA/openfsd.db.old-server.1" ] && [ -f "$OLDD/parts" ] && [ ! -e "$DATA/openfsd.db" ] || bad "purge after a finished move: the old server's part is gone, or ours is not"
        machine; rm "$NOT_OURS"
        cmd_uninstall --purge --yes
        [ ! -e "$DATA" ] && [ ! -e "$moves/user-gone" ] || bad "purge without a list of what was here: the user goes, or the data stays"
        # the list itself: written once, before the first installation, and not by a later one
        machine; rm "$NOT_OURS" "$UNIT" "$BIN"; rm -rf "$SHARE"
        note_not_ours
        [ "$(LC_ALL=C sort "$NOT_OURS" | tr '\n' ' ')" = "folder $DATA folder $ETC user openfsd " ] || bad "what was here before: $(cat "$NOT_OURS")"
        mkdir -p "$SHARE"; echo x >"$SHARE/x"
        note_not_ours
        grep -q "$SHARE" "$NOT_OURS" && bad "what was here before is written again"
        # the way back without room to keep the new program: the old one is in its place, and we say what to do
        machine
        rm "$BIN" "$UNIT"; rm -rf "$DROPIN_DIR"
        printf 'the old program\n' >"$BIN"
        mkdir -p "$SHARE/staged"; printf '%b' "$stand_in" >"$SHARE/staged/openfsd"
        legacy_record '' && legacy_take_places || bad "the new program does not take the old one's place"
        bin_is_ours "$BIN" || bad "the new program is not in its place"
        eval "real_$(declare -f put_file)"
        put_file() { case $2 in "$SHARE"/staged/*) return 1 ;; esac; real_put_file "$@"; }
        said=$(QUIET=0; legacy_back 2>&1) || bad "no way back without room for the new program: $said"
        case $said in *"$T_legacy_no_room_for_new"*) ;; *) bad "it does not say that openfsd has to be installed again: $said" ;; esac
        [ "$(cat "$BIN")" = 'the old program' ] && [ ! -e "$SHARE/staged" ] || bad "the old program is not back, or half of the new one is kept"
        [ "$(new_bin)" != "$BIN" ] || bad "the old program would be run as the new one"
        eval "$(declare -f real_put_file | sed '1s/real_//')"
        # another older server's database at our path, when a file is brought over: also under a name purge keeps
        machine; echo 'an old one' >"$DATA/openfsd.db"
        move && legacy_retire
        [ "$(cat "$DATA"/openfsd.db.old-server.*[0-9])" = 'an old one' ] || bad "an older server's database is kept under a name that purge removes"
        exit 0
    ); then :; else bad "the purge tests did not run to their end"; fi
    begin own
    printf() { return 1; }
    kv_set "$ENVF" A 1 2>/dev/null && bad "kv_set does not notice that it cannot write"
    kv_unset "$ENVF" A 2>/dev/null && bad "kv_unset does not notice that it cannot write"
    unset -f printf
    [ "$(cat "$ENVF")" = SETTING=1 ] || bad "a failed kv_set changed the file"
    exit 0
)
pids=()
for part in ours own none rest; do
    moving $part >"$together/$part.out" 2>&1 &
    pids+=($!)
done

# ---- together: what ran beside the rest ---------------------------------------------------
for part in ours own none rest; do
    wait "${pids[0]}" || { cat "$together/$part.out" >&2; fail "the moves ($part) did not run to their end"; }
    pids=("${pids[@]:1}")
    while read -r l; do fail "moving over: $l"; done < <(cat "$together/$part/failed" 2>/dev/null)
done
for p in record import import-done db-recorded aside-wal aside-shm aside-db new-db imported put-db put-wal put-shm back-files; do
    grep -qxF "$p" "$together"/*/passed || fail "moving over: the point $p is never passed"
done
if [ -n "$lint" ]; then wait "$lint" || { cat "$together/lint" >&2; fail "shellcheck $S deploy/dns/route53"; }; fi
rm -rf "${together:?}" /tmp/openfsdctl-run.$$.* # the second: of functions called here without main's EXIT trap

# ---- terrain: fetched once, checked, and never a reason for anything to fail --------------
# The hash is that of the data's own page, and other releases and tags take no notice of the one that holds it.
terrain_pin
# shellcheck disable=SC2016
grep -F -- '| `--bits 15` |' third_party/gmted2010/README.md | tr -d , | grep -F -- "| $T_SIZE |" | grep -qF -- "\`$T_SHA\`" ||
    fail "the terrain file's size or SHA-256 in $S is not the one in third_party/gmted2010/README.md"
need docs/install.md "$TERRAIN_TAG/$T_NAME" "the terrain file's address in the docs"
t_eq "$(grep -oE "[0-9a-f]{64}" docs/install.md | sort -u)" "$T_SHA" "the terrain file's SHA-256 in docs/install.md, and no other"
need src/main.c '"/terrain.bin"' "the name the server looks for"
need src/main.c '"/terrain.checked"' "the server's note of a checked terrain file"
for ch in stable beta dev; do
    t_eq "$(ARCH=x86_64 REL_JSON_CACHE="$(rels v2.0.0 v2.0.0-rc.1:pre v2.0.0-dev.3:pre | jq -c '[{tag_name:"airports-1",prerelease:true,draft:false,published_at:"2027-01-02T00:00:00Z",body:"",assets:[{name:"airports-1.bin"}]}, {tag_name:"terrain-1",prerelease:true,draft:false,published_at:"2027-01-01T00:00:00Z",body:"",assets:[{name:"openfsd-terrain.bin.gz"}]}] + .')" rel_newest $ch)" \
        v2.0.0 "a release with data is no version, on $ch"
done
next=$(if [ -f tools/next-version.sh ]; then NEXT=2.0.0 sh tools/next-version.sh dev 7 v1.0-beta.9 terrain-1 airports-1; else sh tools/dev-version.sh 7 v1.0-beta.9 terrain-1; fi)
t_eq "$next" v2.0.0-dev.7 "the tags of data are no version for the next build"
t_eq "$(it v2.0.0-dev.16 terrain-1 airports-1)" "2 dev" "the tags of data are no version for the image"

# ---- X-Plane's airports: the size that is said, the licence before anything else, the release's files -------
t_eq "$AIRPORTS_MB" "$(sed -n 's/.*airports-1\.bin", \([0-9]*\),$/\1/p' src/app/airports.c | awk '{ printf "%d", $1 / 1000000 + 0.5 }')" "the size of X-Plane's airports in $S and in src/app/airports.c"
grep -qF -- "\`$(sed -n '/PINS\[\] = {/,/^};/s/^ *"\([0-9a-f]\{64\}\)"},$/\1/p' src/app/airports.c | head -n 1)\`" third_party/xplane-airports/README.md ||
    fail "the SHA-256 of the airports in src/app/airports.c is not in third_party/xplane-airports/README.md"
need src/main.c '"--airports-licence"' "how the licence is shown"
apts=$(mktemp) || exit 2
(
    d=$(mktemp -d); trap 'rm -rf "$d"' EXIT
    is() { [ "$1" = "$2" ] || echo "$3: got '$1', want '$2'"; }
    ENVF=$d/env CONF=$d/conf DATA=$d/data BIN=$d/openfsd; : >"$ENVF"; : >"$CONF"
    as_root() { "$@"; }; is_witness() { false; }; node_role() { echo "${ROLE:-all}"; }
    here() { airports_here && echo yes || echo no; }
    printf '#!/bin/sh\nexit 2\n' >"$BIN"; chmod +x "$BIN"
    is "$(here)" no "a server from before the airports is not asked"
    printf '#!/bin/sh\n[ "$1" = --airports-licence ] && printf "THE LICENCE\\n\\fof 1991\\n"\n' >"$BIN"
    is "$(here)" yes "a new server is asked"
    is "$(ROLE=edge here)$(ROLE=core here)" nono "servers without a sweatbox are not asked"
    echo OPENFSD_SWEATBOX=off >"$ENVF"; is "$(here)" no "a server whose sweatbox is off is not asked"; : >"$ENVF"
    ui_menu() { menus+=("$3:${M_KEYS[*]}"); REPLY_KEY=${picks[0]}; picks=("${picks[@]:1}"); [ "$REPLY_KEY" != back ]; }
    ui_view() { viewed="$1|${VIEW_LINES[*]}"; }
    menus=() picks=(read accept-gpl-2.0) viewed=''; airports_ask t ""
    is "$REPLY|$viewed|${menus[*]}" "accept-gpl-2.0|$T_airports_licence_title|THE LICENCE of 1991|ask:ask read accept-gpl-2.0 off read:ask read accept-gpl-2.0 off" "the licence is read, then accepted; the bar is not on accepting"
    menus=() picks=(back); airports_ask t accept-gpl-2.0 && echo "back is an answer"
    # it is accepted only by who chose that, and what is asked again keeps the answer
    W_AIRPORTS=''; picks=(ask); wiz_airports; is "$W_AIRPORTS" ask "not now"
    # uninstall takes what was fetched, and nothing else
    mkdir -p "$DATA/airports" "$DATA/cluster/airports"; touch "$DATA/airports/airports-1.bin" "$DATA/airports/airports-2.bin.part" "$DATA/cluster/airports/airports-1.bin" "$DATA/cluster/airports/mine" "$DATA/openfsd.db"
    airports_remove; is "$(cd "$DATA" && find . -type f | sort | paste -sd' ' -)" "./cluster/airports/mine ./openfsd.db" "after uninstall"
    [ ! -d "$DATA/airports" ] || echo "uninstall leaves the empty folder"
    # tools/airports-pack.sh: only what servers expect, under a tag that no version is counted from
    if have python3; then
        python3 -I tools/airports.py --check tests/fixtures/sweatbox/made-up.airports.bin >"$d/said" || echo "airports.py --check"
        python3 -I tools/airports.py --fixture tests/fixtures/sweatbox --check >/dev/null || echo "tests/fixtures/sweatbox/made-up.airports.bin is not what tools/airports.py makes"
        mkdir -p "$d/repo/tools" "$d/repo/src/app" "$d/repo/third_party"
        cp tools/airports-pack.sh tools/airports.py "$d/repo/tools/"; cp -R third_party/xplane-airports "$d/repo/third_party/"
        here=$PWD; pack=$PWD/tests/fixtures/sweatbox/made-up.airports.bin
        cd "$d/repo" || exit 1
        tools/airports-pack.sh "$pack" no >/dev/null 2>&1 && echo "airports-pack works without a pin"
        printf 'static const airports_pin PINS[] = {\n    {"airports-7.bin", "%s", "%s",\n     "https://h.example/airports-7/airports-7.bin", %d,\n     "%s"},\n    {"airports-6.bin", "x", "y", "z", 1, "0"},\n};\n' \
            "$(sed 's/, [0-9-]*: .*//' "$d/said")" "$(sed 's/^.*, \([0-9-]*\): .*/\1/' "$d/said")" "$(($(wc -c <"$pack")))" "$(sha256_of "$pack")" >src/app/airports.c
        how=$(tools/airports-pack.sh "$pack" out 2>&1) || echo "airports-pack does not work: $how"
        is "$(cd out && LC_ALL=C ls | paste -sd' ' -)" "COPYING README.md SHA256SUMS airports-7.bin airports.py" "the release's files"
        cmp out/COPYING "$here/third_party/xplane-airports/COPYING"
        is "$(cd out && awk '{print $1 " " $2}' SHA256SUMS)" "$(cd out && for f in airports-7.bin COPYING README.md airports.py; do echo "$(sha256_of $f) $f"; done)" "SHA256SUMS"
        (cd out && python3 -I airports.py --unpack airports-7.bin apt.dat >/dev/null && cmp apt.dat "$here/tests/fixtures/sweatbox/made-up.apt.dat") || echo "the apt.dat does not come out of the release again"
        printf x >>"$d/other"; tools/airports-pack.sh "$d/other" no >/dev/null 2>&1 && echo "airports-pack takes a file that servers would refuse"
        export GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@example.org GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@example.org
        git init -q . && git add . && git -c commit.gpgsign=false commit -qm one && git tag v1.0.0
        git -c commit.gpgsign=false commit -q --allow-empty -m two
        eval "$(grep '^  git tag' <<<"$how")" || echo "airports-pack: the command for the tag does not work"
        git rev-parse -q --verify airports-7 >/dev/null || echo "airports-pack: no tag"
        case $(git describe --tags --always) in v1.0.0-1-g*) ;; *) echo "a version is counted from the airports' tag" ;; esac
    fi
    exit 0
) >"$apts" 2>&1 || fail "the tests of X-Plane's airports did not run to their end"
while read -r l; do fail "airports: $l"; done <"$apts"
rm -f "$apts"

ter=$(mktemp -d) || exit 2
cat >"$ter/github.py" <<'PY'
import http.server, os, sys, threading, time
top, test = sys.argv[1], int(sys.argv[2])
class H(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        with open(top + "/requests", "a") as f:
            f.write(self.path + "\n")
        mode = open(top + "/mode").read().strip()
        try:
            data = open(top + "/www/" + os.path.basename(self.path), "rb").read()
        except OSError:
            return self.send_error(404)
        self.send_response(200)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data[:len(data) // 2] if mode in ("short", "stall") else data)
        self.wfile.flush()
        if mode == "stall":
            time.sleep(8)
    def log_message(self, *a):
        pass
s = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
s.daemon_threads = True
def end_with_test(): # also when that was killed, and its trap did not run
    while os.getppid() == test:
        time.sleep(0.5)
    os._exit(0)
threading.Thread(target=end_with_test, daemon=True).start()
open(top + "/port.new", "w").write(str(s.server_port))
os.rename(top + "/port.new", top + "/port")
s.serve_forever()
PY
# shellcheck disable=SC2034,SC2329 # used by the functions of install.sh
(
    bad() { echo "$*" >>"$ter/failed"; }
    # shellcheck disable=SC1090
    eval "$(OPENFSDCTL_SOURCE_ONLY=1; . "./$S"; declare -f terrain_step terrain_due terrain_soon)" # not the stand-ins
    mkdir -p "$ter"/{www,run}
    cp tests/fixtures/radio/terrain-10.bin "$ter/ours"
    gz=$ter/www/openfsd-terrain.bin.gz
    gzip -n -c "$ter/ours" >"$gz"
    cp "$gz" "$ter/keep"
    echo ok >"$ter/mode"
    test_pid=$BASHPID # in the next line it would be python's
    python3 "$ter/github.py" "$ter" "$test_pid" &
    web_pid=$! # kept: "$!" is another one by the time of the trap
    echo "$web_pid" >"$ter/web_pid"
    trap 'kill "$web_pid" 2>/dev/null' EXIT
    for _ in $(seq 100); do [ -s "$ter/port" ] && break; sleep 0.1; done
    [ -s "$ter/port" ] || { echo "no server for the downloads (python3)"; exit 1; }

    HAS_SYSTEMD=0 QUIET=0 RUN_LOG='' LOGF=/dev/null RUN=$ter/run OLDD=$ter/old HEALTH=sick
    export HOME=$ter/home XDG_CACHE_HOME=$ter/home/.cache
    SVC_USER=$(command id -un) GH_DL=http://127.0.0.1:$(cat "$ter/port") WEB=$GH_DL
    id() { if [ "$1" = -u ]; then echo 0; else command id "$@"; fi; }
    sudo() { bad "sudo was called"; return 1; }
    systemctl() { return 0; }
    installed() { return 0; }
    terrain_pin() {
        TERRAIN_TAG=terrain-1 T_SECONDS=2 T_PACKED=74 T_NAME=openfsd-terrain.bin.gz
        T_SIZE=$(wc -c <"$ter/ours") T_SHA=$(sha256_of "$ter/ours")
    }
    terrain_free_mb() { echo "$FREE"; }
    curl() { command curl "$@" --retry 0; } # a try is enough
    server() { # NAME: a server of its own, nothing on it yet
        SHARE=$ter/$1/share UPD_LOCK=$ter/$1/update.lock
        DATA=$ter/$1/data CACHE=$ter/$1/cache ETC=$ter/$1/etc BIN=$ter/$1/bin/openfsd ENVF=$ter/$1/etc/openfsd.env CONF=$ter/$1/etc/ctl.conf
        FREE=50000 VERSION_HERE=v2.0.0
        mkdir -p "$DATA" "$ETC" "$SHARE" "${BIN%/*}"
        : >"$BIN"
    }
    bin_version() { echo "$VERSION_HERE"; }
    requests() { wc -l <"$ter/requests" 2>/dev/null | tr -d ' '; }
    # want RC FILE REQUESTS WHAT: what terrain_step gives, which file is there then, and how often GitHub was asked
    want() {
        local rc=0 n
        : >"$ter/requests"
        terrain_step >"$ter/said" 2>&1 || rc=$?
        [ "$rc" = "$1" ] || bad "$4: status $rc, not $1: $(cat "$ter/said")"
        there "$2" "$4"
        n=$(requests)
        [ "$n" = "$3" ] || bad "$4: asked $n times, not $3"
    }
    there() { # FILE WHAT
        case $1 in
        none) [ ! -e "$DATA/terrain.bin" ] || bad "$2: there is a file" ;;
        *) cmp -s "$ter/$1" "$DATA/terrain.bin" || bad "$2: the file is not $1" ;;
        esac
        [ -z "$(find "$DATA" "$CACHE" -name '*.part' -o -name 'terrain.gz' 2>/dev/null)" ] || bad "$2: working files are left"
    }
    said() { # WORDS WHAT: one sentence, on the screen and for the summary
        grep -qF -- "$1" "$ter/said" && grep -qF -- "$1" "$RUN/terrain-failed" || bad "$2: it does not say '$1': $(cat "$ter/said")"
        [ "$(grep -c '' "$RUN/terrain-failed")" = 1 ] || bad "$2: more than one line"
    }

    server one
    want 0 ours 1 "first installation"
    [ ! -e "$RUN/terrain-failed" ] || bad "first installation: it says that it failed"
    want 3 ours 0 "already there"
    echo other >"$DATA/terrain.bin"
    want 0 ours 1 "another file there"
    # what can go wrong: the file that is there stays, and nothing fails
    echo other >"$ter/other"
    for how in short:downloaded stall:downloaded cut:damaged wrong:damaged gone:downloaded net:downloaded; do
        echo other >"$DATA/terrain.bin"
        n=1
        case $how in
        short:*) echo short >"$ter/mode" ;;
        stall:*) echo stall >"$ter/mode" ;;
        cut:*) head -c 9000 "$ter/keep" >"$gz" ;;
        wrong:*) LC_ALL=C tr '\000' '\001' <"$ter/ours" | gzip -n >"$gz" ;; # as long as ours
        gone:*) rm "$gz" ;;
        net:*) cp "$ter/keep" "$gz"; GH_DL=http://127.0.0.1:1 n=0 ;;
        esac
        t0=$(now)
        want 3 other $n "$how"
        [ $(($(now) - t0)) -lt 7 ] || bad "$how: it waits too long"
        case $how in *:damaged) said "$T_terrain_damaged" "$how" ;; *) said "$T_terrain_no_download" "$how" ;; esac
        echo ok >"$ter/mode"
    done
    GH_DL=$WEB
    want 0 ours 1 "the next try"
    [ ! -e "$RUN/terrain-failed" ] || bad "the next try: it still says that it failed"

    # no room, then room
    server two
    FREE=273
    want 3 none 0 "no space"
    said "$(tf T_terrain_no_space 274 "$ter/two/cache" 273)" "no space"
    FREE=274
    want 0 ours 1 "just enough space"
    FREE=0
    want 3 ours 0 "no space, but it is there"
    FREE=50000
    # none wanted
    cfg_begin() { :; }
    cfg_commit() { echo restart >>"$ter/restarts"; }
    choose() { terrain_with "cmd_$1" "$2" >"$ter/said" 2>&1 || bad "$1 $2: $(cat "$ter/said")"; }
    rm "$DATA/terrain.bin"
    for v in OPENFSD_VOICE=off OPENFSD_V2_LISTEN=off OPENFSD_ROLE=core OPENFSD_ROLE=relay OPENFSD_TERRAIN=off OPENFSD_TERRAIN=/srv/mine.bin; do
        kv_set "$ENVF" "${v%%=*}" "${v#*=}"
        want 3 none 0 "$v"
        kv_unset "$ENVF" "${v%%=*}"
    done
    : >"${BIN%/*}/terrain.bin"
    want 3 none 0 "a file beside the program, which wins"
    rm "${BIN%/*}/terrain.bin"
    for v in OPENFSD_VOICE OPENFSD_TERRAIN; do
        choose set $v=off
        there none "$v off"
        choose unset $v
        there ours "$v not off any more"
        rm "$DATA/terrain.bin"
    done
    choose set OPENFSD_VOICE=on
    there ours "voice set to on"
    # where the server looks: beside the database, wherever that is
    rm "$DATA/terrain.bin"
    mkdir "$ter/two/srv"
    kv_set "$ENVF" OPENFSD_DB "$ter/two/srv/net.db"
    want 0 none 1 "the database elsewhere"
    cmp -s "$ter/ours" "$ter/two/srv/terrain.bin" || bad "the database elsewhere: the file is not beside it"
    kv_set "$ENVF" OPENFSD_DB postgres://db/net
    want 0 ours 1 "PostgreSQL"
    kv_unset "$ENVF" OPENFSD_DB

    # an update: only when the new server is up, and whatever comes of it, the update stands
    server three
    bundle_unpack() { echo "$ter/three/unpacked/openfsd"; }
    bin_version() { [ $# = 0 ] && echo "$VERSION_HERE" || echo v2.0.1; }
    pre_update_backup() { :; }
    pre_update_named() { :; }
    in_cluster() { return 1; }
    sys_stopping() { return 1; }
    on_disk() { :; }
    bundle_install() { echo install >>"$ter/order"; VERSION_HERE=v2.0.1; }
    svc() { echo "$1" >>"$ter/order"; }
    wait_healthy() { echo healthy >>"$ter/order"; return "$SICK"; }
    rollback_binary() { echo back >>"$ter/order"; }
    notice_settle() { :; }
    eval "real_$(declare -f terrain_download)"
    terrain_download() {
        echo fetch >>"$ter/order"
        ! have flock || flock -n "$UPD_LOCK" true || bad "an update holds its lock while it fetches the file"
        real_terrain_download "$@"
    }
    order() { # SICK NET RC ORDER WHAT
        local rc=0
        SICK=$1 GH_DL=$2 VERSION_HERE=v2.0.0
        : >"$ter/order"
        update_apply x >"$ter/said" 2>&1 || rc=$?
        [ "$rc $(paste -sd' ' - <"$ter/order")" = "$3 $4" ] || bad "$5: $rc $(paste -sd' ' - <"$ter/order")"
    }
    order 1 "$WEB" 1 "install restart healthy back" "an update that is taken back"
    there none "an update that is taken back"
    order 0 http://127.0.0.1:1 0 "install restart healthy fetch" "an update without a network"
    grep -q 'updated to v2.0.1' "$ter/said" || bad "an update without a network does not stand"
    order 0 "$WEB" 0 "install restart healthy fetch" "an update that fetches the file"
    there ours "an update that fetches the file"
    order 0 "$WEB" 0 "install restart healthy" "an update that keeps the file"
    there ours "an update that keeps the file"
    # the hourly check, for an update made by an openfsdctl that did not know of terrain: one attempt for each version
    # that comes to an end, good or bad; one that is cut short is made again, three times at most
    hours() { # N HOW FETCHES WHAT: N checks with downloads that end like this
        local h
        HOW=$2
        : >"$ter/order"
        : >"$ter/said"
        for ((h = 0; h < $1; h++)); do (HOUR=$BASHPID; terrain_due) >>"$ter/said" 2>&1 || [ "$HOW" = cut ] || bad "$4: the hourly check fails"; done
        [ "$(grep -c fetch "$ter/order")" = "$3" ] || bad "$4: $(grep -c fetch "$ter/order") downloads, not $3"
    }
    terrain_download() {
        echo fetch >>"$ter/order"
        case $HOW in
        cut) echo half >"$1"; kill -KILL "$HOUR" "$BASHPID" ;; # openfsdctl as a whole: a KILL, a power cut
        memory) echo half >"$1"; kill -KILL "$BASHPID" ;;       # only the part that downloads
        *) real_terrain_download "$@" ;;
        esac
    }
    another() { VERSION_HERE=$1; rm -f "$DATA/terrain.bin"; } # version
    another v2.0.2
    GH_DL=http://127.0.0.1:1
    hours 3 ends 1 "no network, in the hourly check"
    # a bad end counts for a day
    GH_DL=$WEB
    kv_set "$CONF" TERRAIN_AGAIN $(($(now) + 60))
    hours 1 ends 0 "less than a day after a bad end"
    there none "less than a day after a bad end"
    kv_set "$CONF" TERRAIN_AGAIN $(($(now) - 1))
    hours 3 ends 1 "a day after a bad end"
    there ours "a day after a bad end"
    is_set=$(conf_or TERRAIN_AGAIN none)
    [ "$is_set" = none ] || bad "a good end leaves the time of the next try: $is_set"
    # the setup leaves the file to the hourly check, and starts that at once
    systemctl() { echo "$*" >>"$ter/order"; }
    soon() { # NEEDED WHAT
        : >"$ter/order"
        HAS_SYSTEMD=1 terrain_soon || bad "$2: a failure"
        [ "$(grep -c 'start --no-block openfsd-update.service' "$ter/order")" = "$1" ] || bad "$2: $(cat "$ter/order")"
        [ "$1" = "$(find "$RUN" -name terrain-soon | grep -c .)" ] || bad "$2: the summary says otherwise"
    }
    soon 0 "a setup where the file is there"
    another v2.0.3
    soon 1 "a setup without the file"
    kv_set "$ENVF" OPENFSD_VOICE off
    soon 0 "a setup without voice"
    kv_unset "$ENVF" OPENFSD_VOICE
    systemctl() { return 0; }
    for how in cut memory; do
        another "v2.1.0-$how"
        hours 6 $how 3 "each attempt killed ($how)"
        [ "$(grep -cF "$(tf T_terrain_cut_short "sudo openfsdctl terrain")" "$ter/said")" = 1 ] || bad "each attempt killed ($how): it is not said once: $(cat "$ter/said")"
        [ ! -e "$DATA/terrain.bin" ] || bad "each attempt killed ($how): there is a file"
        another "v2.2.0-$how"
        hours 1 $how 1 "killed once ($how)"
        hours 3 ends 1 "the hours after one that was killed ($how)"
        there ours "the hours after one that was killed ($how)"
    done
    another v2.3.0
    hours 2 cut 2 "killed twice"
    : >"$ter/order"
    HOW=ends
    want 0 ours 1 "by an update, after two that were killed"
    # another openfsdctl is at it: that is no attempt that came to its end
    another v2.4.0
    flock() { return 1; }
    hours 1 ends 0 "another openfsdctl fetches it"
    cmd_terrain >/dev/null 2>&1 || bad "another openfsdctl fetches it: by hand, that is an error"
    unset -f flock
    hours 2 ends 1 "the hour after another openfsdctl"
    there ours "the hour after another openfsdctl"

    # a network: the node reaches nothing, the manager gives it what it has itself, else what it fetches
    node_ctl() {
        local n=$1
        shift
        (
            server "$n"
            GH_DL=$WEB
            [ "$n" != offline ] || GH_DL=http://127.0.0.1:1
            [ "$n" != old ] || { usage; return 2; }
            set -- "$@" '' ''
            cmd_"$1" "${@:2:1}" "${3/"$ter/manager"/"$ter/$n"}" # the same path on every real machine
        )
    }
    fleet_field() { echo "root@$1"; }
    fleet_self() { echo manager; }
    push_file() { mkdir -p "$ter/${1#root@}/cache" && cp "$2" "$ter/${1#root@}/cache/terrain.pushed" && echo push >>"$ter/order"; }
    give() { # NODE NET RC ORDER WHAT
        local rc=0
        server manager
        GH_DL=$2
        : >"$ter/order"
        fs_terrain "$1" >"$ter/said" 2>&1 || rc=$?
        [ "$rc $(paste -sd' ' - <"$ter/order")" = "$3 $4" ] || bad "$5: $rc $(paste -sd' ' - <"$ter/order"): $(cat "$ter/said")"
    }
    give offline http://127.0.0.1:1 3 "fetch fetch" "nobody reaches GitHub"
    [ ! -e "$ter/offline/data/terrain.bin" ] || bad "nobody reaches GitHub, and there is a file"
    give offline "$WEB" 0 "fetch push" "the manager fetches it, for a server that has tried"
    server offline
    there ours "the manager fetches it"
    [ ! -e "$CACHE/terrain.pushed" ] || bad "what the manager gave stays there"
    give offline "$WEB" 3 "" "the node has it"
    rm -r "$ter/offline" "$ter/manager/cache"
    cp "$ter/ours" "$ter/manager/data/terrain.bin"
    server offline
    HOW=ends
    kv_set "$CONF" TERRAIN_TRIED "$VERSION_HERE" # by its update just now
    give offline http://127.0.0.1:1 0 "push" "the manager has it"
    give online http://127.0.0.1:1 0 "fetch" "the node reaches GitHub"
    give old "$WEB" 3 "" "a node whose openfsdctl does not know of terrain"
    # several at once: one that is left out is not asked, and one that has it does not hide that another got it
    rm -rf "$ter/online" "$ter/offline"
    server manager
    : >"$ter/order"
    echo offline >"$RUN/left"
    fs_terrain online offline manager >"$ter/said" 2>&1 || bad "several servers: status $?"
    rm "$RUN/left"
    [ "$(paste -sd' ' - <"$ter/order")" = fetch ] && [ ! -d "$ter/offline" ] || bad "several servers: $(paste -sd' ' - <"$ter/order")"
    server online
    there ours "several servers"
    # uninstall: ours goes, a file of the owner's own stays
    server three
    cp "$ter/ours" "$DATA/terrain.bin"
    mkdir -p "$DATA/cluster"
    echo note >"$DATA/terrain.checked"
    echo note >"$DATA/cluster/terrain.checked"
    terrain_remove
    there none "uninstall"
    [ -z "$(find "$DATA" -name 'terrain.*')" ] || bad "uninstall leaves the server's note of the file"
    echo mine >"$DATA/terrain.bin"
    terrain_remove
    [ -e "$DATA/terrain.bin" ] || bad "uninstall deletes a file that is not ours"

    # what is published (tools/terrain-pack.sh): only what install.sh expects, the same bytes each time, under a tag
    # that no version is counted from
    mkdir -p "$ter/repo/tools" "$ter/repo/third_party/gmted2010"
    cd "$ter/repo" || exit 1
    cp "$OLDPWD/tools/terrain-pack.sh" tools/
    sed "s/^    T_SHA=.*/    T_SHA=$T_SHA/" "$OLDPWD/install.sh" >install.sh
    echo data >third_party/gmted2010/README.md
    how=$(tools/terrain-pack.sh "$ter/ours" a) || bad "terrain-pack does not work"
    tools/terrain-pack.sh "$ter/ours" b >/dev/null
    diff -r a b >/dev/null || bad "terrain-pack: not the same bytes the second time"
    [ "$(gzip -dc a/openfsd-terrain.bin.gz | sha256_of -)" = "$(sha256_of "$ter/ours")" ] || bad "terrain-pack: another file"
    tools/terrain-pack.sh "$ter/other" c >/dev/null 2>&1 && bad "terrain-pack takes a file that servers would refuse"
    export GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@example.org GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@example.org
    git init -q . && git add . && git -c commit.gpgsign=false commit -qm one && git tag v1.0.0
    git -c commit.gpgsign=false commit -q --allow-empty -m two
    eval "$(grep '^  git tag' <<<"$how")" || bad "terrain-pack: the command for the tag does not work"
    git rev-parse -q --verify terrain-1 >/dev/null || bad "terrain-pack: no tag"
    case $(git describe --tags --always) in v1.0.0-1-g*) ;; *) bad "a version is counted from the terrain's tag: $(git describe --tags --always)" ;; esac
    exit 0
) >"$ter/out" 2>&1 || { cat "$ter/out" >&2; fail "the terrain tests did not run to their end"; }
while read -r l; do fail "terrain: $l"; done < <(cat "$ter/failed" 2>/dev/null)
for _ in $(seq 30); do kill -0 "$(cat "$ter/web_pid")" 2>/dev/null || break; sleep 0.1; done
kill -0 "$(cat "$ter/web_pid")" 2>/dev/null && fail "the web server of the terrain tests still runs"
rm -rf "${ter:?}"

# ---- the language of openfsdctl ------------------------------------------------
lang=$(mktemp -d) || exit 2
while read -r l; do fail "language: $l"; done < <(
    # shellcheck disable=SC1090
    OPENFSDCTL_SOURCE_ONLY=1 . "./$S"
    is() { [ "$1" = "$2" ] || echo "$3: '$1' instead of '$2'"; }
    unset LC_ALL LC_MESSAGES LANG OPENFSDCTL_LANG
    text_load
    [ "$TEXT_LANGS" != en ] || { menu_reset; home_language; is "${#M_KEYS[@]}" 0 "one language: nothing to choose"; }
    # with three languages, as openfsd may have one day; the words of two are the English ones
    texts_list() { TEXT_LANGS='en de pt-BR' TEXT_NAMES=(English Deutsch 'Português (Brasil)'); }
    texts_de() { T_common_yes=Ja T_common_update_tell=Neu; }
    texts_pt_BR() { T_common_yes=Sim; }
    texts_list
    for l in de=de de_AT.UTF-8=de DE@euro=de pt=pt-BR pt_PT=pt-BR pt-br=pt-BR C=en C.UTF-8=en POSIX=en fr= = d=; do
        lang_find "${l%%=*}" || is "$R" "" "nothing found for ${l%%=*}"
        is "$R" "${l##*=}" "the language for '${l%%=*}'"
    done
    LANG_CONF=$lang/openfsdctl.conf CONF=/nowhere
    picks() { local OPENFSDCTL_LANG=$1 LC_ALL=$2 LC_MESSAGES=$3 LANG=$4; lang_pick; is "$R" "$5" "the language with OPENFSDCTL_LANG=$1 LC_ALL=$2 LC_MESSAGES=$3 LANG=$4${6:-}"; } 2>/dev/null
    picks '' '' '' '' en
    picks '' '' '' de_DE.UTF-8 de
    picks '' '' C de_DE.UTF-8 en
    picks '' C '' de_DE.UTF-8 en
    picks '' '' '' fr_FR.UTF-8 en
    picks pt C '' '' pt-BR
    lang_save pt-BR || echo "the choice is not saved"
    picks '' '' '' de_DE.UTF-8 pt-BR " and Portuguese chosen"
    picks de '' '' '' de " and Portuguese chosen"
    lang_save '' || echo "the choice is not removed"
    picks '' '' '' de_DE.UTF-8 de " and the terminal's chosen again"
    lang_use de
    is "$CTL_LANG $T_common_yes $T_common_no $UPDATE_TELL" "de Ja No Neu" "the words, English where there is no translation"
    lang_use en
    is "$T_common_yes" Yes "English again"
    is "$(CTL_LANG=de in_lang sh -c 'echo "$LC_ALL"')" de "the language openfsd is started with"
    ssh_to() { echo "$2"; }
    is "$(CTL_LANG=de target_ctl host facts)" "OPENFSD_CTL_CALLER=1 OPENFSDCTL_LANG=de $CTL facts " "what another server is asked"
    menu_reset
    home_language
    is "${M_KEYS[*]}" language "the choice on the home screen"
    echo ended >"$lang/ended"
)
[ -e "$lang/ended" ] || fail "the language tests did not run to their end"
rm -rf "${lang:?}"

# ---- the performance page: what is drawn from figures made up here --------------------------
perf=$(mktemp -d) || exit 2
perf_samples() { # HOW COUNT: what perf_feed says, a sample every half second
    awk -v how="$1" -v count="$2" 'BEGIN {
        for (s = 1; s <= count; s++) {
            print "begin"
            if (how == "down" && s > 3) { print ""; print "http 000"; print "end"; continue }
            if (how == "old") { print "404 not found"; print "http 404"; print "end"; continue }
            t = s / 2; busy = how == "behind" ? 0.95 : 0.2
            print "process_start_time_seconds 1800000000"; print "openfsd_ready 1"; print "openfsd_overloaded 0"
            np = split("other wait receive interest snapshot send voice fsd web" (how == "behind" ? "" : " sweatbox"), P, " ") # one of them is older
            for (i = 1; i <= np; i++) print "openfsd_loop_seconds_total{part=\"" P[i] "\"} " (P[i] == "wait" ? t * (1 - busy) : t * busy / (np - 1))
            print "openfsd_loop_passes_total " t * 1000
            if (how != "core") {
                print "openfsd_v2_connections 1234567"; print "openfsd_v2_sessions{role=\"pilot\"} 1234567"; print "openfsd_v2_sessions{role=\"atc\"} 40"
                print "openfsd_v2_sent_packets_total " t * 7654321; print "openfsd_v2_received_packets_total " t * 1200
                print "openfsd_v2_sent_bytes_total " t * 2e9; print "openfsd_v2_received_bytes_total " t * 90000
                print "openfsd_v2_tick_period_seconds 0.033333"; print "openfsd_v2_ticks_skipped_total " (how == "behind" ? s * 3 : 0)
                print "openfsd_v2_voice_enabled 1"; print "openfsd_v2_voice_transmitting 12"; print "openfsd_v2_voice_dropped_total{reason=\"late\"} " s
                print "openfsd_v2_receive_kernel_drops_total " s * 5
                print "now_us " t * 1000000
                printf "tick_parts"; for (i = 1; i <= np; i++) printf " %s", P[i]; print ""
                for (i = 1; i <= 15 && !(how == "asleep" && s > 3); i++) { # nobody is connected any more: no ticks
                    n = (s - 1) * 15 + i; k = how == "behind" || how == "asleep" ? 41000 : 900 + n % 7 * 100
                    print "tick", n, n * 33333, 33333, 40, k, 100, 2000, 5000, 100, 33333 * (1 - busy), 700, 900, 1500, 300, 2000, 50, 20 (np > 9 ? " 400" : "")
                }
            } else print "now_us " t * 1000000
            for (i = -1; i < 4; i++) print "cpu" (i < 0 ? "" : i), s * 60 * (i < 0 ? 4 : 1), 0, 0, s * 40 * (i < 0 ? 4 : 1), 0, 0, 0, 0
            print "load 1.23 1.10 0.90 2/345 6789"; print "mem 8000000 5000000"; print "proc 4321 " s * 120 " 123456 17"; print "http 200"; print "end"
        }
    }'
}
perf_views() { # HOW COUNT COLUMNS ROWS [VAR=VALUE...]: draws them into $perf/HOW.COLUMNS
    local how=$1 n=$2 w=$3 h=$4 d
    shift 4
    d=$perf/$how.$w$*
    mkdir -p "$d"
    echo "$w $h 1 1" >"$d/ctl"
    perf_samples "$how" "$n" | env TERM=xterm-256color LC_ALL=C.UTF-8 "$@" bash -c 'OPENFSDCTL_SOURCE_ONLY=1 . "$1"; ctl_consts; text_load; eval "${PERF_WORDS:-}"; ui_locale; ui_glyphs; ui_colors; perf_draw "$2"' x "$S" "$d" >"$d/said" 2>"$d/err"
    # (into a file: several run at once, each in a shell of its own)
    [ ! -s "$d/err" ] || echo "$how at $w columns: $(head -n 1 "$d/err")" >>"$perf/failed"
    [ "$(cut -d' ' -f1 "$d/said" | sort -u | tr -d '\n')" = 123456 ] || echo "$how at $w columns: not every view was drawn" >>"$perf/failed"
}
# mawk may refuse a program in which a function's argument has the name of a function
while read -r l; do fail "performance: in perf_awk, $l"; done < <(perf_awk | sed -n 's/^function \([a-z0-9_]*\)(\([^)]*\)).*/\1,\2/p' | tr -d ' ' |
    awk -F, '{ f[$1] = 1; for (i = 2; i <= NF; i++) a[$1 "," $i]++ } END { for (k in a) { split(k, p, ","); if (p[2] in f) print p[1] "() has an argument with the name of the function " p[2] "()"; if (a[k] > 1) print p[1] "() has the argument " p[2] " twice" } }')
perf_plain() { LC_ALL=C sed $'s/\e\\[[0-9;]*m//g' "$@"; }
for size in "36 7" "76 17" "96 33" "136 40" "236 60"; do
    # shellcheck disable=SC2086
    set -- $size
    for how in well behind; do perf_views $how 8 "$1" "$2" & done
    for how in down core old; do perf_views $how 8 "$1" "$2" & done
    perf_views asleep 26 "$1" "$2" &
    perf_views well 8 "$1" "$2" NO_COLOR=1 LC_ALL=C LANG=C &
    wait
done
for d in "$perf"/*/; do
    read -r w h _ <"$d/ctl"
    for f in "$d"v*; do
        # a byte of 0x80 to 0xbf goes on with a character: every other one is a column
        perf_plain "$f" | LC_ALL=C tr -d '\200-\277' | LC_ALL=C awk -v w="$w" -v h="$h" 'length($0) > w { bad = NR ": " length($0) " columns" } /nan|inf[^o]|-[0-9.]+ (ms|%)/ { bad = NR ": " $0 } END { if (NR > h) bad = NR " rows"; if (bad) { print bad; exit 1 } }' >"$perf/bad" ||
            fail "performance: ${f#"$perf/"}, row $(cat "$perf/bad")"
    done
done
grep -q $'\e' "$perf"/well.96NO_COLOR*/v* && fail "performance: colours with NO_COLOR"
LC_ALL=C grep -q $'[\x80-\xff]' "$perf"/well.96NO_COLOR*/v* && fail "performance: characters that are not ASCII without UTF-8"
perf_has() { grep -qF -- "$2" < <(perf_plain "$perf/$1".[ab] | tr -s '\n ' ' ') || fail "performance: $1 does not say \"$2\""; }
perf_has well.96/v1 "$(tf T_perf_well_ticks "1.20 ms" "33.3 ms" "80 %")"
perf_has well.96/v1 "$T_perf_processor 120 %" # of one core, which has 100 ticks in a sample
perf_has well.96/v2 "$(tf T_perf_limit "33.3 ms")"
perf_has well.96/v2 "$T_perf_none_left_out"
perf_has well.96/v3 "$T_perf_main_thread 20 %"
perf_has well.96/v3 "$T_perf_part_sweatbox"
perf_has well.96/v4 "${T_perf_lost_kernel_other#%s }" # how many depends on when it was drawn
perf_has well.96/v5 "${T_perf_drop_late_other#%s }"
perf_has well.96/v6 "$(tf T_perf_one_core 4)"
perf_has well.76/v2 "$T_perf_part_other" # the whole legend, on two lines
perf_has well.76/v4 "${T_perf_lost_kernel_other#%s }"
perf_has behind.96/v1 "$(tf T_perf_behind_other 21)"
perf_has behind.96/v2 "$(tf T_perf_left_out 21)"
perf_has down.96/v1 "$T_perf_silent_before"
perf_has old.96/v1 "$T_perf_old"
perf_has core.96/v1 "$(tf T_perf_well "80 %")"
perf_has core.96/v2 "$T_perf_no_ticks"
perf_has asleep.96/v1 "$(tf T_perf_well "80 %")" # slow ticks from before the sleep say nothing about now
# a translation with its arguments in another order, and its own words
PERF_WORDS="T_perf_well_ticks='%s %% frei, %s von %s' T_perf_well_ticks_o='3 1 2' T_perf_view_work=Arbeit" perf_views words 8 96 33
while read -r l; do fail "performance: $l"; done < <(cat "$perf/failed" 2>/dev/null)
perf_has words.96/v1 "80 % % frei, 1.20 ms von 33.3 ms"
perf_has words.96/v1 "3 Arbeit"
rm -rf "${perf:?}"

if [ "$fails" -gt 0 ]; then
    printf 'ctl-check: %d failure(s)\n' "$fails" >&2
    exit 1
fi
echo "ctl-check: ok"
