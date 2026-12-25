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
# grep -q ends at the first match, and with pipefail the pipe then fails although the line was there
grep -nE '[^|]\| *(as_root )?grep -[a-zA-Z]*q' "$S" tests/upgrade/*.sh && fail "a pipe into grep -q: use grep -q ... < <(...)"

# Whoever reads about the classic port here also reads that it is unsupported (AGENTS.md)
grep -nE '[Cc]lassic|port 6809|port \$\(fsd_port_list' "$S" | grep -vE '^[0-9]+: *#' | grep -vi 'unsupported' && fail "the classic FSD port without \"officially unsupported\" on the same line"
grep -niE '(classic|old port|6809).*\(?recommended' "$S" && fail "the classic FSD port is recommended"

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
        OPENFSD_BUILD_FALLBACK | OPENFSD_CTL_CALLER | OPENFSD_VERSION | OPENFSD_TEST_AT) continue ;; esac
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
t_eq "$(fits "$old_inst" v2 --yes --fresh)" "openfsd v2 does not have --fresh yet; it comes with a later release" "an option an older installer lacks"
t_eq "$(fits "$old_inst" v2 --yes)" "" "an older installer without that option"
sed 's/^legacy_settle()/other()/' "$S" >"$old_inst"
t_eq "$(fits "$old_inst" v2 --yes)" "" "an older installer on a machine without an older server"
case $(N=1 fits "$old_inst" v2 --yes) in *'(Docker containers)'*'cannot move it over safely yet'*) ;; *) fail "a move with an installer that may lose the accounts is not refused" ;; esac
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
Dublin|FSD_SERVER_IDENT=X|FSD_SERVER_HOSTNAME=fsd.example.org|API_SERVER_BASE_URL=https://example.org|WELCOME_MESSAGE=Welcome: hello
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

# ---- a move from an older server, cut short anywhere: no database gets lost --------------
# The file work of a move (legacy_record, legacy_import, legacy_back) with stand-ins for the
# server and systemd. tests/upgrade/installer.sh does the same with real ones.
moves=$(mktemp -d) || exit 2
# shellcheck disable=SC2034 # used by the functions of install.sh
(
    HAS_SYSTEMD=0 QUIET=1 RUN_LOG='' LOGF=/dev/null RUN=$moves/run ETC=$moves/etc OLDD=$moves/etc/old-server
    DATA=$moves/data ENVF=$moves/etc/openfsd.env BIN=$moves/openfsd SVC_USER=$(id -un)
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
    points=' '
    for layout in ours own none; do
        begin $layout
        move || bad "$layout: the move does not work"
        [ "$(cat "$DATA/openfsd.db")" = 'new password_hash' ] || bad "$layout: the new database is not there"
        forward=$(sort -u "$moves/points")
        : >"$moves/points"
        legacy_back || bad "$layout: no way back"
        as_before "$layout, taken back at the end"
        back=$(sort -u "$moves/points")
        points+="$forward $back "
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
    for p in record import import-done db-recorded aside-wal aside-shm aside-db new-db imported put-db put-wal put-shm back-files; do
        case $(echo $points) in *"$p"*) ;; *) bad "the point $p is never passed" ;; esac
    done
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
        CTL=$moves/ctl NOT_OURS=$ETC/not-ours SVC_USER=openfsd
        for v in DATA ETC OLDD NOT_OURS SHARE CACHE UNIT DROPIN_DIR DROPIN UPD_SERVICE UPD_TIMER CTL BIN; do
            case ${!v} in "$moves"/?*) ;; *) bad "purge: $v is not in the test's folder"; exit 0 ;; esac
        done
        svc() { :; }
        systemctl() { :; }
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
            mkdir -p "$DROPIN_DIR" "$SHARE" "$CACHE"
            OWNER=openfsd
            echo 'EnvironmentFile=-/etc/openfsd/openfsd.env' >"$UNIT"
            printf '%b' "$stand_in" >"$BIN"
            chmod +x "$BIN"
            : >"$NOT_OURS"
            echo 'the new one: password_hash' >"$DATA/openfsd.db"
            echo key >"$DATA/openfsd-v2.key"
        }
        stays() { # WHAT: the data and the user are still there
            cmd_uninstall --purge
            [ -s "$DATA/openfsd.db" ] || bad "purge, $1: THE DATABASE IS GONE"
            [ ! -e "$moves/user-gone" ] || bad "purge, $1: the user is gone"
        }
        machine
        cmd_uninstall --purge
        [ ! -e "$DATA" ] && [ ! -e "$ETC" ] && [ ! -e "$SHARE" ] && [ ! -e "$UNIT" ] && [ ! -e "$BIN" ] && [ -e "$moves/user-gone" ] || bad "purge: something of ours is left: $(find "$moves" | tr '\n' ' ')"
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
        cmd_uninstall --purge
        [ -s "$DATA/openfsd.db.old-server.1" ] && [ -f "$OLDD/parts" ] && [ ! -e "$DATA/openfsd.db" ] || bad "purge after a finished move: the old server's part is gone, or ours is not"
        machine; rm "$NOT_OURS"
        cmd_uninstall --purge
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
        case $said in *'install openfsd again'*) ;; *) bad "it does not say that openfsd has to be installed again: $said" ;; esac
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
) >"$moves/out" 2>&1 || { cat "$moves/out" >&2; fail "the moves did not run to their end"; }
while read -r l; do fail "moving over: $l"; done < <(cat "$moves/failed" 2>/dev/null)
rm -rf "${moves:?}" /tmp/openfsdctl-run.$$.* # the second: of functions called here without main's EXIT trap

if [ "$fails" -gt 0 ]; then
    printf 'ctl-check: %d failure(s)\n' "$fails" >&2
    exit 1
fi
echo "ctl-check: ok"
