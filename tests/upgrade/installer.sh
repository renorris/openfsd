#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Upgrade drill for the installer: a real older server in each form people
# run, replaced by `install.sh install --yes`, checked as its users would, and
# brought back. Also moves that fail at each point: the old server must run
# again, unchanged.
#
#   tests/upgrade/installer.sh BUNDLE OLD_DIR SCENARIO...
#
# FOR A THROWAWAY MACHINE ONLY: it installs, removes and purges openfsd, and
# makes services and users. Linux with systemd, as root, with python3, jq,
# curl, sqlite3; the docker, postgres and mysql scenarios need docker.
# HOWS="fail KILL INT back" picks how cut_* cuts a move short (default: all).
# BUNDLE is from `make dist`. OLD_DIR has the older release's programs, fsd
# and fsdweb, out of its images.
# shellcheck disable=SC2120 # the optional arguments of small helpers
set -uo pipefail
here=$(cd "$(dirname "$0")/../.." && pwd)
[ $# -ge 3 ] && [ "$(id -u)" = 0 ] || { sed -n '6,21p' "$0" >&2; exit 2; }
# started in the background, Ctrl-C would be ignored here and in all we start, and could not be tested
[ -n "${DRILL_SIGNALS:-}" ] || DRILL_SIGNALS=1 exec env --default-signal "$0" "$@"
bundle=$(readlink -f "$1") old=$(readlink -f "$2")
shift 2
work=$(mktemp -d)
state=$work/state
WEB=http://127.0.0.1:8000 FSD=127.0.0.1:6809
CTL=/usr/local/bin/openfsdctl
export OPENFSD_NO_IP_LOOKUP=1
probe() { python3 "$here/tests/upgrade/probe.py" "$@" || fail "probe $1"; }
step() { printf '\n== %s: %s\n' "$scenario" "$*"; }
fail() {
    printf 'installer drill: FAILED: %s: %s\n' "${scenario:-}" "$*" >&2
    tail -n 40 "$work/install.out" "$(ls -t /tmp/openfsd-install.* 2>/dev/null | head -n1)" 2>/dev/null >&2
    journalctl -u openfsd -n 15 --no-pager -o cat >&2
    exit 1
}
wait_for() { for _ in $(seq 120); do "$@" >/dev/null 2>&1 && return 0; sleep 0.5; done; fail "waited for: $*"; }
web_up() { curl -fsS -m 3 -o /dev/null "${1:-$WEB}/api/v1/data/status.txt"; }
fsd_up() { python3 -c "import socket,sys; h,p=sys.argv[1].rsplit(':',1); s=socket.create_connection((h,int(p)),3); s.settimeout(3); sys.exit(s.recv(3)!=b'\$DI')" "${1:-$FSD}"; }
is_new() { curl -fsS -m 3 "${1:-$WEB}/healthz" >/dev/null 2>&1; }
sums() { sha256sum "$@" 2>/dev/null; }

# install [ARGS...]: the installer without questions; how long it took and how long nobody could log in
install_new() {
    local t0 t1 down
    # one FSD connection attempt every 100 ms: the time without a server
    (while :; do if fsd_up >/dev/null 2>&1; then echo "$(date +%s%N) up"; else echo "$(date +%s%N) down"; fi; sleep 0.1; done) >"$work/up" 2>/dev/null &
    local watcher=$!
    t0=$(date +%s%N)
    bash "$here/install.sh" install --yes --bundle "$bundle" --no-auto-update "$@" >"$work/install.out" 2>&1 </dev/null
    local rc=$?
    t1=$(date +%s%N)
    kill $watcher 2>/dev/null
    wait $watcher 2>/dev/null
    sed 's/^/  | /' "$work/install.out"
    down=$(awk '$2=="down"{if(!f)f=$1; l=$1} END{if(f)printf "%.1f", (l-f)/1e9; else print 0}' "$work/up")
    printf 'install.sh: status %s after %s s; no FSD server for about %s s\n' "$rc" "$(((t1 - t0) / 1000000000))" "$down"
    return $rc
}
seed_old() { # ADMIN-PASSWORD [WEB]
    probe seed "$state" "${2:-$WEB}" "$1"
    probe check "$state" "${2:-$WEB}" "$FSD"
    probe add "$state" "${2:-$WEB}" 1 "$1" # the last change before the move
}
old_password() { sed -n 's/^.*Password: //p' | tail -n 1 | tr -d '[:space:]'; }
# Nothing secret stays in /tmp once the installer is gone: password hashes, a database's password, tokens
no_leftovers() {
    local f
    f=$(grep -rlaE --exclude-dir="$(basename "$work")" -e '\$2[aby]\$[0-9]{2}\$' -e '(PGPASSWORD|MYSQL_PWD|DATABASE_SOURCE_NAME)=|JWT_SECRET_KEY"' -e "$(printf '%s' "$PGPW" | sed 's/[^A-Za-z0-9]/./g')" /tmp 2>/dev/null)
    [ -z "$f" ] || fail "secrets are left in $f"
    compgen -G '/tmp/openfsdctl-run.*' && fail "working files are left"
    return 0
}
check_new() { # [WEB]
    no_leftovers
    [ "$(systemctl is-active openfsd)" = active ] || fail "the new service is not running"
    is_new "${1:-$WEB}" || fail "it is not the new server that answers"
    probe check "$state" "${1:-$WEB}" "$FSD"
    grep -q 'openfsd://fsd.example.org:6810#' "$work/install.out" || fail "the old server's address is not used"
    grep -q 'legacy-rollback' "$work/install.out" || fail "the summary does not say how to go back"
    grep -q 'OPENFSD_FSD_LEGACY=127.0.0.1:6809' "$work/install.out" || fail "the summary does not say how to close 6809"
    grep -q 'officially unsupported' "$work/install.out" || fail "the summary does not say that the old port is unsupported"
}
check_old() { # [WEB]
    no_leftovers
    wait_for web_up "${1:-$WEB}"
    wait_for fsd_up
    is_new "${1:-$WEB}" && fail "the new server still answers"
    probe check "$state" "${1:-$WEB}" "$FSD"
}
go_back() { "$CTL" legacy-rollback --yes || fail "legacy-rollback"; }
wipe() {
    systemctl stop openfsd fsd fsdweb >/dev/null 2>&1
    [ -x "$CTL" ] && "$CTL" uninstall --purge --yes >/dev/null 2>&1
    pkill -9 -x fsd; pkill -9 -x fsdweb
    rm -rf /etc/systemd/system/{fsd,fsdweb,openfsd}.service /etc/systemd/system/openfsd.service.d /etc/openfsd /var/lib/openfsd /srv/old /usr/local/share/openfsd /usr/local/bin/openfsd /tmp/openfsd-install* /tmp/openfsdctl*
    systemctl daemon-reload
    systemctl reset-failed >/dev/null 2>&1
    if command -v docker >/dev/null; then
        for p in openfsd ofspg ofsmy; do docker ps -aq --filter "label=com.docker.compose.project=$p" | xargs -r docker rm -f -v >/dev/null; docker volume ls -q --filter "label=com.docker.compose.project=$p" | xargs -r docker volume rm >/dev/null; done
    fi
    rm -f "$state"
} 2>/dev/null

# ---- the old servers ----
OLD_DSN='openfsd.db?_pragma=busy_timeout(5000)&_pragma=journal_mode(WAL)'
old_files() { # USER
    id "$1" >/dev/null 2>&1 || useradd --system --no-create-home "$1"
    mkdir -p /srv/old
    cp "$old/fsd" "$old/fsdweb" /srv/old/
    chown -R "$1:" /srv/old
}
old_unit() { # NAME PROGRAM ENV...
    local n=$1 p=$2
    shift 2
    { printf '[Unit]\nDescription=my %s\n[Service]\nUser=%s\nWorkingDirectory=/srv/old\nExecStart=/srv/old/%s\nRestart=always\n' "$n" "${UNIT_USER:-fsduser}" "$p"
        printf 'Environment="%s"\n' "$@"
        printf '[Install]\nWantedBy=multi-user.target\n'; } >"/etc/systemd/system/$n.service"
    systemctl daemon-reload
    systemctl enable --now "$n" >/dev/null 2>&1
}
old_units() { # FSD-UNIT-NAME
    DSN=$OLD_DSN
    old_files fsduser
    old_unit "$1" fsd "DATABASE_SOURCE_NAME=$DSN" DATABASE_AUTO_MIGRATE=true
    wait_for fsd_up
    old_unit fsdweb fsdweb "DATABASE_SOURCE_NAME=$DSN" FSD_HTTP_SERVICE_ADDRESS=http://127.0.0.1:13618
    wait_for web_up
    seed_old "$(journalctl -u "$1" --no-pager -o cat | old_password)"
}
old_compose() {
    mkdir -p "$work/openfsd"
    cp "$here/tests/fixtures/legacy/v1.0-docker-compose.yml" "$work/openfsd/docker-compose.yml"
    docker compose --project-directory "$work/openfsd" up -d --quiet-pull >/dev/null 2>&1
    wait_for web_up
    wait_for fsd_up
    seed_old "$(docker logs openfsd_fsd 2>&1 | old_password)"
}
old_processes() {
    DSN=$OLD_DSN
    old_files fsduser
    # as from a shell script: no service manager, a relative path, in the background
    (cd /srv/old && DATABASE_SOURCE_NAME=$DSN DATABASE_AUTO_MIGRATE=true setsid setpriv --reuid=fsduser --regid=fsduser --clear-groups ./fsd >/srv/old/fsd.log 2>&1 </dev/null &)
    wait_for fsd_up
    (cd /srv/old && DATABASE_SOURCE_NAME=$DSN FSD_HTTP_SERVICE_ADDRESS=http://127.0.0.1:13618 setsid setpriv --reuid=fsduser --regid=fsduser --clear-groups ./fsdweb >/dev/null 2>&1 </dev/null &)
    wait_for web_up
    seed_old "$(old_password </srv/old/fsd.log)"
}

# Old servers on PostgreSQL. The released v1.0 fails to make its tables there (people made them by hand, and their
# accounts), so the tables are made here, with the rows of a real v1.0 server on SQLite.
PGPW='p@ss:w/ord%21 #1'
rows_for_postgres() { # SQLITE-FILE
    cat <<'SQL'
CREATE TABLE users (cid serial PRIMARY KEY, password char(60) NOT NULL, first_name varchar(255), last_name varchar(255), network_rating smallint NOT NULL);
CREATE TABLE config (key varchar NOT NULL, value varchar NOT NULL);
CREATE UNIQUE INDEX config_key_uindex ON config (key);
SQL
    sqlite3 "$1" "SELECT 'INSERT INTO users VALUES (' || cid || ',' || quote(CAST(password AS TEXT)) || ',' || quote(first_name) || ',' || quote(last_name) || ',' || network_rating || ');' FROM users"
    sqlite3 "$1" "SELECT 'INSERT INTO config VALUES (' || quote(key) || ',' || quote(value) || ');' FROM config"
}
seed_rows() { # accounts and settings of a real v1.0 server, which is gone afterwards; SQL in $work/rows.sql
    old_units fsd
    systemctl disable --now fsd fsdweb >/dev/null 2>&1
    rm -f /etc/systemd/system/fsd.service /etc/systemd/system/fsdweb.service
    systemctl daemon-reload
    rows_for_postgres /srv/old/openfsd.db >"$work/rows.sql"
    rm -rf /srv/old
}
old_postgres_compose() {
    seed_rows
    mkdir -p "$work/pg"
    cat >"$work/pg/docker-compose.yml" <<EOF
services:
  db:
    image: postgres:17-alpine
    environment: {POSTGRES_USER: fsd, POSTGRES_PASSWORD: '$PGPW', POSTGRES_DB: fsdnet}
    healthcheck: {test: ["CMD", "pg_isready", "-h", "127.0.0.1", "-U", "fsd", "-d", "fsdnet"], interval: 1s, retries: 60}
  fsd:
    image: ghcr.io/renorris/openfsd:fsd-latest
    container_name: openfsd_fsd
    restart: unless-stopped
    ports: ["6809:6809/tcp"]
    environment: &env
      DATABASE_DRIVER: postgres
      DATABASE_SOURCE_NAME: 'postgres://fsd:p%40ss%3Aw%2Ford%2521%20%231@db:5432/fsdnet?sslmode=disable'
      DATABASE_AUTO_MIGRATE: "false"
  web:
    image: ghcr.io/renorris/openfsd:web-latest
    container_name: openfsd_web
    restart: unless-stopped
    ports: ["8000:8000/tcp"]
    environment: {<<: *env, FSD_HTTP_SERVICE_ADDRESS: "http://fsd:13618"}
EOF
    docker compose -p ofspg --project-directory "$work/pg" up -d --wait db >/dev/null 2>&1 || fail "PostgreSQL does not start"
    docker compose -p ofspg --project-directory "$work/pg" exec -T db psql -q -v ON_ERROR_STOP=1 -U fsd fsdnet <"$work/rows.sql" || fail "the rows"
    docker compose -p ofspg --project-directory "$work/pg" up -d >/dev/null 2>&1
    wait_for web_up
    wait_for fsd_up
    probe check "$state" "$WEB" "$FSD"
}
old_postgres_units() { # PostgreSQL as a service of this machine
    seed_rows
    systemctl start postgresql
    wait_for runuser -u postgres -- psql -c 'select 1'
    runuser -u postgres -- psql -q -c "DROP DATABASE IF EXISTS fsdnet" -c "DROP ROLE IF EXISTS fsd" -c "CREATE ROLE fsd LOGIN PASSWORD '$PGPW'" -c "CREATE DATABASE fsdnet OWNER fsd" 2>/dev/null
    PGPASSWORD=$PGPW psql -q -v ON_ERROR_STOP=1 -h 127.0.0.1 -U fsd fsdnet <"$work/rows.sql" || fail "the rows"
    old_files fsduser
    # the other way to write a connection: words, with quotes (% doubled for systemd)
    printf "DATABASE_DRIVER=postgres\nDATABASE_SOURCE_NAME=\"host=127.0.0.1 port=5432 user=fsd password='%s' dbname=fsdnet sslmode=disable\"\nFSD_HTTP_SERVICE_ADDRESS=http://127.0.0.1:13618\n" "$PGPW" >/srv/old/env
    chmod 0600 /srv/old/env
    for p in fsd fsdweb; do
        printf '[Service]\nUser=fsduser\nWorkingDirectory=/srv/old\nEnvironmentFile=/srv/old/env\nExecStart=/srv/old/%s\nRestart=always\n[Install]\nWantedBy=multi-user.target\n' $p >/etc/systemd/system/$p.service
    done
    systemctl daemon-reload
    systemctl enable --now fsd fsdweb >/dev/null 2>&1
    wait_for web_up
    wait_for fsd_up
    probe check "$state" "$WEB" "$FSD"
}
old_mysql_compose() { # version 0.1, as its docker-compose.yml had it
    mkdir -p "$work/my"
    cat >"$work/my/docker-compose.yml" <<'EOF'
services:
  db:
    image: docker.io/mysql:8.4
    restart: unless-stopped
    environment: {MYSQL_ROOT_PASSWORD: super$$ecret"pass, MYSQL_DATABASE: openfsd, MYSQL_ROOT_HOST: '%'}
    healthcheck: {test: ["CMD", "mysqladmin", "ping", "-h", "127.0.0.1"], start_period: 5s, interval: 2s, timeout: 15s, retries: 60}
  openfsd:
    image: docker.io/renorris/openfsd:latest
    restart: unless-stopped
    depends_on: {db: {condition: service_healthy}}
    ports: ["6809:6809/tcp", "8080:8080/tcp"]
    environment: {GOMAXPROCS: 1, DOMAIN_NAME: example.org, FSD_DOMAIN_NAME: fsd.example.org, MOTD: "Welcome: hello\nDublin", MYSQL_USER: root, MYSQL_PASS: super$$ecret"pass, MYSQL_NET: tcp, MYSQL_ADDR: "db:3306", MYSQL_DBNAME: openfsd}
EOF
    docker compose -p ofsmy --project-directory "$work/my" up -d >"$work/my/up.log" 2>&1 || { cat "$work/my/up.log"; fail "version 0.1 does not start"; }
    wait_for fsd_up
    wait_for curl -fsS -m 3 -o /dev/null http://127.0.0.1:8080/api/v1/data/status.txt
    local l
    l=$(docker compose -p ofsmy --project-directory "$work/my" logs --no-log-prefix openfsd)
    pw() { sed -n "s/^.*$1 PASSWORD: *//p" <<<"$l" | tail -n 1 | tr -d '[:space:]'; }
    probe seed01 "$state" http://127.0.0.1:8080 100000 "$(pw PRIMARY)" "$(pw FSD)"
}
# watch_secrets PATTERN: note every command line that has it while the installer runs
watch_secrets() {
    (while :; do ps -eo args | grep -F -- "$1" | grep -v -e 'grep -F' -e installer.sh >>"$work/leaks"; sleep 0.05; done) 2>/dev/null &
    secrets_pid=$!
}
no_secrets() { # PATTERN...
    kill $secrets_pid
    local p
    for p in "$@"; do
        grep -F -- "$p" "$work/leaks" && fail "a password was in a command line"
        grep -rlF -- "$p" "$work/install.out" /tmp/openfsd-install.* /var/log/openfsdctl.log /etc/openfsd/openfsd.env /etc/openfsd/openfsdctl.conf /etc/openfsd/history 2>/dev/null && fail "a password was written down"
    done
    rm -f "$work/leaks"
}

# install_ui KEYS... -- [ARGS]: the one-line command in a terminal, by hand (see screens.py)
install_ui() {
    local -a keys=()
    while [ "$1" != -- ]; do keys+=("$1"); shift; done
    shift
    python3 "$here/tests/upgrade/screens.py" "$work/screens" "${keys[@]}" -- \
        bash -c 'f=$1; shift; cat "$f" | bash -s -- install --bundle "$@"' - "$here/install.sh" "$bundle" "$@" >"$work/install.out" 2>&1
    local rc=$?
    sed 's/^/  # /' "$work/screens"
    sed 's/^/  | /' "$work/install.out"
    return $rc
}
MOVE='Move over now=>enter'

# ---- the moves ----
# One key press is all a move takes, whatever the old server was: screens.py fails when anything else is asked.
one_key() { # WHAT [WEB]
    step "$1: one key press"
    install_ui "$MOVE" -- || fail "$1"
    check_new "${2:-$WEB}"
    grep -q 'officially' "$work/screens" || fail "the first screen does not say that the old port is unsupported"
    # the console says it as long as the port is open, and how many use it
    exec 9<>/dev/tcp/127.0.0.1/6809
    python3 "$here/tests/upgrade/screens.py" "$work/screens" 'Port 6809=>q' -- "$CTL" >/dev/null || fail "the console"
    exec 9>&-
    tr -s ' \r\n' ' ' <"$work/screens" | grep -o 'Port 6809 is open for plaintext FSD.\{0,60\}officially unsupported.\{0,20\} 1 connected' ||
        { cat "$work/screens"; fail "the console does not say that the old port is open"; }
    "$CTL" set OPENFSD_FSD_LEGACY=127.0.0.1:6809 >/dev/null 2>&1 || fail "the command to close it"
    ss -Hltn 'sport = :6809' | awk '$4 != "127.0.0.1:6809"{bad=1} END{exit bad}' || fail "the port is still open"
    python3 "$here/tests/upgrade/screens.py" "$work/screens" 'Running since=>q' -- "$CTL" >/dev/null || fail "the console"
    grep -q 'Port 6809' "$work/screens" && fail "the console says that the port is open, and it is not"
    quiet go_back
}
s_one_key() {
    old_units fsd
    one_key "services"
    wipe; old_processes
    one_key "programs"
    wipe; old_in_our_place
    one_key "a service with our name and our database's place"
    step "and Quit leaves everything as it was"
    install_ui 'Move over now=>esc' -- || fail "quit"
    grep -q 'was not touched' "$work/install.out" || fail "it does not say that nothing happened"
    check_old
    local at
    for at in 'Bring over' 'Check that it answers'; do
        step "the connection is lost while the old server is down ($at)"
        rc=0
        install_ui "$MOVE" "== $at=>hangup" -- || rc=$?
        [ $rc = 129 ] || fail "the connection was not cut (status $rc)"
        for _ in $(seq 60); do pgrep -f 'install --bundle' >/dev/null || break; sleep 1; done
        pgrep -af 'install --bundle' && fail "the installer still runs"
        check_old
    done
    step "moved, back, and moved again from openfsdctl"
    install_ui "$MOVE" -- >/dev/null || fail "install"
    quiet go_back
    python3 "$here/tests/upgrade/screens.py" "$work/screens" "$MOVE" -- "$CTL" install --bundle "$bundle" >"$work/install.out" 2>&1 || { cat "$work/screens"; fail "moving again"; }
    check_new
}
s_one_key_docker() {
    old_compose
    one_key "Docker Compose, SQLite"
    if [ -z "${NO_DATABASES:-}" ]; then
        wipe; old_postgres_compose
        one_key "Docker Compose, PostgreSQL"
        wipe; old_mysql_compose
        one_key "version 0.1, MySQL" http://127.0.0.1:8080
    fi
}
# Everything typed on the question screens arrives in the new server (name, address, website, ports, extras).
s_questions() {
    old_units fsd
    # each answer is chosen from the list, which comes back after it
    install_ui 'Move over now=>down,enter' 'Ready=>down,enter' 'Name your server=>clear,NEW-NAME,enter' \
        'Ready=>down,down,enter' 'How will people reach=>down,down,down,enter' 'The address people use=>clear,sim.example.net,enter' \
        'Ready=>down,down,down,down,enter' 'How should clients connect=>down,enter' 'Ready=>enter' -- || fail "install"
    ss -Hltn 'sport = :6809' | awk '$4 != "127.0.0.1:6809"{bad=1} END{exit bad}' || fail "port 6809 is open to others"
    probe check "$state" "$WEB" - FSD_SERVER_IDENT=NEW-NAME FSD_SERVER_HOSTNAME=sim.example.net API_SERVER_BASE_URL=
    grep -qx 'OPENFSD_FSD_LEGACY=127.0.0.1:6809' /etc/openfsd/openfsd.env || fail "the old port is open"
    grep -qx 'OPENFSD_V2_PUBLIC_HOST=sim.example.net' /etc/openfsd/openfsd.env || fail "the address typed is not used"
    grep -qE '^OPENFSD_(BACKUP_INTERVAL|DEMO_PILOTS)=' /etc/openfsd/openfsd.env && fail "backups are off or demo traffic is on, and nobody chose that"
    if [ "$(ufw status 2>/dev/null | head -n 1)" = 'Status: active' ]; then
        grep -q '^6810/udp' < <(ufw status) || fail "the firewall was not opened"
        grep -q 'opens its ports in ufw' "$work/screens" || fail "the first screen does not say that the firewall is opened"
    else
        echo "(no ufw here: the firewall is not tested)"
    fi
    quiet go_back
    check_old
    step "a new server, all questions"
    wipe
    install_ui 'Welcome=>enter' 'Name your server=>clear,DUBLIN,enter' 'How will people reach=>enter' \
        'Administrator password=>long enough,enter' 'password, again=>long enough,enter' 'Extras=>down,space,enter' 'Airports for the sweatbox=>enter' 'Ready=>enter' -- || fail "install"
    grep -q 'Updates  *by hand' "$work/screens" || fail "the list does not show the answers"
    curl -fsS -m 5 -H 'Content-Type: application/json' -d '{"cid":1,"password":"long enough"}' "$WEB/api/v1/auth/login" >/dev/null || fail "the password chosen does not work"
    ss -Hltn 'sport = :6809' | awk '$4 != "127.0.0.1:6809"{bad=1} END{exit bad}' || fail "a new server opened port 6809 and nobody chose that"
}
s_postgres_docker() {
    step "Docker Compose with PostgreSQL"
    old_postgres_compose
    step "install"
    watch_secrets "$PGPW"
    install_new || fail "install"
    no_secrets "$PGPW" 'p%40ss'
    check_new
    [ -z "$(docker ps -q --filter name=openfsd_)" ] || fail "an old container still runs"
    [ -n "$(docker ps -q --filter name=ofspg-db)" ] || fail "the database was stopped too"
    step "back"
    go_back
    check_old
    step "PostgreSQL is down: refused, and the old server is left alone"
    docker stop ofspg-db-1 >/dev/null
    local id
    id=$(docker inspect -f '{{.State.StartedAt}}' openfsd_fsd)
    install_new && fail "it says it worked"
    grep -q 'nothing was changed' "$work/install.out" || fail "it does not say that nothing was changed"
    [ "$(docker inspect -f '{{.State.StartedAt}}' openfsd_fsd)" = "$id" ] || fail "the old server was restarted"
    docker start ofspg-db-1 >/dev/null
}
s_postgres_units() {
    step "services with PostgreSQL on this machine"
    old_postgres_units
    step "install"
    watch_secrets "$PGPW"
    install_new || fail "install"
    no_secrets "$PGPW"
    check_new
    step "back"
    go_back
    check_old
    systemctl stop postgresql
}
s_mysql() {
    step "version 0.1 with MySQL, in Docker Compose"
    old_mysql_compose
    probe check01 "$state" http://127.0.0.1:8080 "$FSD"
    step "install"
    watch_secrets 'ecret"pass'
    install_new || fail "install"
    no_secrets 'ecret"pass'
    check_new http://127.0.0.1:8080
    grep -q 'with the FSD password' "$work/install.out" || fail "it does not say which password counts"
    grep -q '^Our server was updated.*password you use in your pilot or controller client' "$work/install.out" || fail "there is no sentence for the members, on a line of its own"
    [ "$(sqlite3 /var/lib/openfsd/openfsd.db "SELECT value FROM config WHERE key='WELCOME_MESSAGE'")" = $'Welcome: hello\nDublin' ] || fail "the message of the day did not come over"
    step "back"
    go_back
    wait_for fsd_up
    probe check01 "$state" http://127.0.0.1:8080 "$FSD"
}
s_by_hand() {
    step "an old server that ran on another machine: its database's address, then an export file"
    old_postgres_units
    systemctl disable --now fsd fsdweb >/dev/null 2>&1
    rm -rf /etc/systemd/system/fsd.service /etc/systemd/system/fsdweb.service /srv/old
    systemctl daemon-reload
    install_new --server-name NEWNET --host 192.0.2.10 >/dev/null || fail "install"
    # accounts and settings are the old server's; the address stays this server's, its join link has it
    sed -i 's/"FSD_SERVER_HOSTNAME": "[^"]*"/"FSD_SERVER_HOSTNAME": "192.0.2.10"/' "$state"
    local from
    PGPASSWORD=wrong "$CTL" migrate-legacy postgres://fsd@127.0.0.1/fsdnet && fail "a wrong password works"
    [ "$(systemctl is-active openfsd)" = active ] || fail "the server was stopped for nothing"
    PGPASSWORD=$PGPW PGHOST=127.0.0.1 PGUSER=fsd sh "$here/tools/legacy-export.sh" postgres fsdnet >"$work/export.jsonl" || fail "the export"
    for from in postgres://fsd@127.0.0.1/fsdnet "$work/export.jsonl"; do
        PGPASSWORD=$PGPW "$CTL" migrate-legacy "$from" || fail "$from"
        probe check "$state" "$WEB" "$FSD"
        ls /var/lib/openfsd/openfsd.db.before-import.* >/dev/null || fail "the database this server had is not kept"
    done
    step "the password typed in, not in the command"
    python3 "$here/tests/upgrade/screens.py" "$work/screens" "Password of that database=>$PGPW,enter" -- "$CTL" migrate-legacy postgres://fsd@127.0.0.1/fsdnet >"$work/quiet" 2>&1 || { cat "$work/quiet"; fail "the password typed in"; }
    grep -qF "$PGPW" "$work/quiet" && fail "the password is on the screen"
    probe check "$state" "$WEB" "$FSD"
    systemctl stop postgresql
}
s_units() {
    step "two services of the operator's own (fsd, fsdweb)"
    old_units fsd
    step "install"
    install_new || fail "install"
    check_new
    [ "$(systemctl is-enabled fsd 2>/dev/null)" = disabled ] || fail "the old service still starts at boot"
    step "back"
    go_back
    check_old
    [ "$(systemctl is-enabled fsd fsdweb | sort -u)" = enabled ] || fail "the old services do not start at boot again"
    step "and over again"
    install_new || fail "install the second time"
    check_new
}
s_same_name() {
    step "the operator's service has our name, openfsd.service"
    old_units openfsd
    local unit
    unit=$(sums /etc/systemd/system/openfsd.service)
    step "install"
    install_new || fail "install"
    check_new
    step "back: the operator's own unit file is in its place"
    go_back
    check_old
    [ "$(sums /etc/systemd/system/openfsd.service)" = "$unit" ] || fail "the unit file is not the operator's"
}
s_processes() {
    step "plain programs"
    old_processes
    step "install"
    install_new || fail "install"
    check_new
    pgrep -x 'fsd|fsdweb' >/dev/null && fail "an old program still runs"
    step "back"
    go_back
    check_old
    [ "$(ps -o user= -C fsd | sort -u)" = fsduser ] || fail "the old program runs as another user"
}
s_docker() {
    step "Docker Compose, SQLite"
    old_compose
    step "install"
    install_new || fail "install"
    check_new
    [ -z "$(docker ps -q --filter label=com.docker.compose.project=openfsd)" ] || fail "an old container still runs"
    step "back"
    go_back
    check_old
}
# The command in the README, with what GitHub has before the first release, during a release candidate, and after:
# the newest release is found and installed by its own installer, whatever version this script is.
s_one_line() {
    local gh=$work/github real tags want t
    real=$(command -v curl)
    mkdir -p "$gh/bin"
    cat >"$gh/bin/curl" <<EOF
#!/usr/bin/env bash
# GitHub's releases from files; everything else for real
a=()
for x in "\$@"; do case \$x in
    https://api.github.com/repos/*/releases\\?*) x=file://$gh/releases.json ;;
    https://github.com/*/releases/download/*) x=file://$gh/\${x##*/releases/download/} ;;
esac; a+=("\$x"); done
exec $real "\${a[@]}"
EOF
    chmod +x "$gh/bin/curl"
    mkdir -p "$work/b" && tar -xzf "$bundle" -C "$work/b"
    while read -r want tags; do
        step "GitHub has $tags"
        wipe
        rm -rf "$gh"/v*
        for t in $tags; do
            mkdir -p "$gh/$t"
            # each release's installer says who it is
            sed -i "s/^    CTL_VERSION=.*/    CTL_VERSION=\"$t\"/" "$work/b/openfsd/install.sh"
            tar -czf "$gh/$t/$(basename "$bundle")" -C "$work/b" openfsd
            (cd "$gh/$t" && sha256sum -- * >../sums && mv ../sums SHA256SUMS)
            jq -n -c --arg t "$t" --arg a "$(basename "$bundle")" '{tag_name: $t, prerelease: ($t | test("-")), draft: false, published_at: "", body: "", assets: [{name: $a}]}'
        done | jq -s -c . >"$gh/releases.json"
        # shellcheck disable=SC2002 # as people type it
        cat "$here/install.sh" | PATH="$gh/bin:$PATH" bash -s -- --yes --server-name NEWNET --host 192.0.2.10 >"$work/install.out" 2>&1 || { cat "$work/install.out"; fail "install"; }
        grep "installer of openfsd" "$work/install.out"
        grep -qx "going on with the installer of openfsd $want" "$work/install.out" || fail "not the installer of $want"
        grep -q "^    CTL_VERSION=\"$want\"" "$CTL" || fail "openfsdctl is not the one of $want"
        [ "$(systemctl is-active openfsd)" = active ] || fail "it does not run"
        compgen -G '/tmp/openfsd-installer.*' && fail "files left in /tmp"
        done_with=$want
    done <<'EOF'
v2.0.0-dev.15 v2.0.0-dev.9 v2.0.0-dev.15 v2.0.0-dev.10
v2.0.0-rc.1 v2.0.0-dev.15 v2.0.0-rc.1 v2.0.0-rc.1.dev.3
v2.0.0 v2.0.0-rc.1 v2.0.0 v2.1.0-dev.4 v2.1.0-rc.1
EOF
    [ "${done_with:-}" = v2.0.0 ] || fail "not all cases ran"
    step "the newest release cannot move a server over safely: refused before anything is touched"
    wipe
    old_units fsd
    sed -i 's/^legacy_settle()/other()/' "$work/b/openfsd/install.sh"
    tar -czf "$gh/v2.0.0/$(basename "$bundle")" -C "$work/b" openfsd
    (cd "$gh/v2.0.0" && rm SHA256SUMS && sha256sum -- * >../sums && mv ../sums SHA256SUMS)
    PATH="$gh/bin:$PATH" bash "$here/install.sh" --yes >"$work/install.out" 2>&1 && fail "it says it worked"
    grep -q 'the service fsd.*cannot move it over safely yet' "$work/install.out" || { cat "$work/install.out"; fail "it does not say why"; }
    [ -e "$CTL" ] || [ -e /etc/systemd/system/openfsd.service ] && fail "something was installed"
    check_old
}
s_fresh() {
    step "a new machine"
    install_new --server-name NEWNET --host 192.0.2.10 || fail "install"
    local pw
    pw=$(sed -n 's/.*CID 1, password \([^ ]*\) .*/\1/p' "$work/install.out")
    [ -n "$pw" ] || fail "no administrator password shown"
    probe closed "$(hostname -I | awk '{print $1}'):6809"
    python3 - "$state" "$pw" <<'PY'
import json, sys
json.dump({"users": [{"cid": 1, "password": sys.argv[2], "rating": 12, "first": None}],
           "settings": {"FSD_SERVER_IDENT": "NEWNET", "FSD_SERVER_HOSTNAME": "192.0.2.10"}}, open(sys.argv[1], "w"))
PY
    probe check "$state" "$WEB" "$FSD"
    grep -q legacy-rollback "$work/install.out" && fail "it speaks of an old server"
    true
}
# ---- moves that fail: the old server must run, with its database unchanged ----
s_fail_damaged() {
    step "the old database is damaged: refused while the old server runs"
    old_units fsd
    local pid
    pid=$(systemctl show fsd -p MainPID --value)
    # a damaged copy, given as the database to bring over
    head -c 9000 /srv/old/openfsd.db >"$work/damaged.db"
    install_new --migrate "$work/damaged.db" && fail "a damaged database was taken"
    grep -qi 'nothing was changed' "$work/install.out" || fail "it does not say that nothing was changed"
    [ "$(systemctl show fsd -p MainPID --value)" = "$pid" ] || fail "the old server was stopped"
    check_old
}
# after_stop COMMAND...: run it the moment the installer has stopped the old server
after_stop() {
    (while ! grep -qsE '^[^ ]+ stopped the (service|container|program)' /tmp/openfsd-install.*; do sleep 0.02; done; "$@") >/dev/null 2>&1 &
}
fill() { dd if=/dev/zero of=/var/lib/openfsd/full bs=4k; }
s_fail_import() {
    step "the disk fills up after the old server stopped: the import fails"
    old_units fsd
    mkdir -p /var/lib/openfsd
    mount -t tmpfs -o size=3m tmpfs /var/lib/openfsd
    after_stop fill
    install_new && fail "it says it worked"
    grep -q 'Bring over its accounts and settings.*failed' "$work/install.out" || fail "it is not the import that failed"
    grep -hE '^(== |migrate: |.*ERROR|[^ ]+ (stopped|bringing|the old server))' /tmp/openfsd-install.* | sed 's/^/  log: /'
    grep -q 'the old server runs again' /tmp/openfsd-install.* || fail "no word that the old server is back"
    check_old
    [ "$(systemctl is-enabled fsd fsdweb | sort -u)" = enabled ] || fail "the old services do not start at boot"
    [ "$(systemctl is-active openfsd)" != active ] || fail "the new server runs too"
    umount /var/lib/openfsd
}
s_fail_import_docker() {
    step "the same with containers"
    old_compose
    mkdir -p /var/lib/openfsd
    mount -t tmpfs -o size=3m tmpfs /var/lib/openfsd
    after_stop fill
    install_new && fail "it says it worked"
    grep -q 'Bring over its accounts and settings.*failed' "$work/install.out" || fail "it is not the import that failed"
    check_old
    [ "$(docker inspect -f '{{.HostConfig.RestartPolicy.Name}}' openfsd_fsd)" = unless-stopped ] || fail "the restart policy is gone"
    umount /var/lib/openfsd
}
s_fail_start() {
    step "the new server does not start: a setting it refuses"
    old_units openfsd
    mkdir -p /etc/openfsd
    echo 'OPENFSD_FLIGHT_PLAN_RELINK=never' >/etc/openfsd/openfsd.env
    install_new && fail "it says it worked"
    grep -q 'Start openfsd failed' "$work/install.out" || fail "it is not the start that failed"
    check_old
}
s_fail_killed() {
    local sig
    for sig in INT HUP TERM; do
        step "interrupted (SIG$sig) after the old server stopped"
        wipe
        old_processes
        # shellcheck disable=SC2016
        after_stop bash -c 'pkill -'$sig' -f "install.sh install --yes"'
        install_new
        [ $? = 130 ] || fail "it was not interrupted"
        check_old
    done
}
s_fail_port() {
    step "another program has a port the new server needs"
    old_units fsd
    local pid
    pid=$(systemctl show fsd -p MainPID --value)
    python3 -c 'import socket,time; s=socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.bind(("0.0.0.0", 6810)); time.sleep(600)' &
    local holder=$!
    install_new && fail "it says it worked"
    kill $holder
    grep -q 'port 6810 is in use by python3' "$work/install.out" || fail "it does not say who has the port"
    [ "$(systemctl show fsd -p MainPID --value)" = "$pid" ] || fail "the old server was stopped"
    check_old
}

# ---- cut short between every two steps ----
#
# install.sh runs $OPENFSD_TEST_AT between its steps. This one notes the point, compares the databases byte for byte
# (as they were when the servers had stopped, with what is there before they start again), and stops the move at $STOP.
make_hook() {
    cat >"$work/at" <<'HOOK'
#!/usr/bin/env bash
echo "$1" >>"$DRILL/points"
echo "$1" >>"$DRILL/run"
# the -shm has no data: it is where SQLite's readers note their locks and positions, our import too
sums() { for f in $WATCH; do for s in "" -wal; do [ -e "$f$s" ] && sha256sum "$f$s"; done; [ -e "$f-shm" ] && echo "$f-shm is there"; done; }
case $1 in
stopped) sums >"$DRILL/bytes" ;;
back-files) if [ -s "$DRILL/bytes" ]; then sums | cmp -s - "$DRILL/bytes" && echo same >>"$DRILL/compared" || { sums | diff "$DRILL/bytes" - >>"$DRILL/compared"; echo "differ at $STOP" >>"$DRILL/compared"; }; fi ;;
esac
[ "$1" = "$STOP" ] || exit 0
[ "$HOW" = fail ] && exit 1
if [ "$HOW" = full ]; then dd if=/dev/zero of="$FULL/full" bs=4k 2>/dev/null; exit 0; fi
# the installer and its subshells, from the inside out
p=$PPID all=
while [ "$p" -gt 1 ] && grep -qE 'install.sh|openfsdctl' < <(tr '\0' ' ' <"/proc/$p/cmdline"); do all="$all $p"; p=$(awk '/^PPid/{print $2}' "/proc/$p/status"); done
kill -"$HOW" $all
sleep 1
exit 1
HOOK
    chmod +x "$work/at"
    export DRILL=$work OPENFSD_TEST_AT=$work/at STOP=none HOW=fail
}
cut_status() { # STATUS "HOW at POINT": it ended the way it was meant to
    case $2:$1 in fail*:1 | INT*:130 | KILL*:137) ;; *) cat "$work/quiet"; fail "$2: status $1" ;; esac
}
points() { awk '!seen[$0]++' "$work/points"; }
# After each way back. A move that ends before the servers were stopped has nothing to compare.
same_bytes() { # WHAT
    if grep -qx stopped "$work/run"; then
        [ "$(tail -n 1 "$work/compared" 2>/dev/null)" = same ] || { cat "$work/run" "$work/bytes" "$work/compared"; fail "$1: a database is not what it was, byte for byte"; }
    elif [ -e "$work/compared" ]; then
        fail "$1: compared without having stopped anything"
    fi
    rm -f "$work/compared" "$work/bytes" "$work/run"
}
nothing_left() { # no database lost: each one there ever was is at some name
    [ ! -e /etc/openfsd/old-server/parts ] || grep -qx "done" /etc/openfsd/old-server/parts || fail "$1: the record of a move is still open"
}
quiet() { ("$@") >"$work/quiet" 2>&1 || { cat "$work/quiet"; fail "$*"; }; }

# The old server's database is exactly where the new server's goes, and its unit has our name.
old_in_our_place() {
    id fsduser >/dev/null 2>&1 || useradd --system --no-create-home fsduser
    mkdir -p /srv/old /var/lib/openfsd
    cp "$old/fsd" "$old/fsdweb" /srv/old/
    chown -R fsduser: /srv/old /var/lib/openfsd
    DSN='/var/lib/openfsd/openfsd.db?_pragma=busy_timeout(5000)&_pragma=journal_mode(WAL)'
    old_unit openfsd fsd "DATABASE_SOURCE_NAME=$DSN" DATABASE_AUTO_MIGRATE=true
    wait_for fsd_up
    old_unit fsdweb fsdweb "DATABASE_SOURCE_NAME=$DSN" FSD_HTTP_SERVICE_ADDRESS=http://127.0.0.1:13618
    wait_for web_up
    seed_old "$(journalctl -u openfsd --no-pager -o cat | old_password)"
}
# A new server with accounts of its own, and the database of an older one that is not running.
own_and_old() {
    old_units fsd
    mv "$state" "$work/old-state"
    systemctl disable --now fsd fsdweb >/dev/null 2>&1
    rm -f /etc/systemd/system/fsd.service /etc/systemd/system/fsdweb.service
    systemctl daemon-reload
    STOP=none install_new --fresh --server-name OWN --host 192.0.2.10 >/dev/null || fail "install of the server that is there first"
    probe seed "$state" "$WEB" "$(sed -n 's/.*CID 1, password \([^ ]*\) .*/\1/p' "$work/install.out")" 4
    cp /etc/openfsd/openfsd.env "$work/own.env"
}
s_cut_old_in_our_place() {
    step "every step cut short: the old server's database is where ours goes"
    make_hook
    old_in_our_place
    export WATCH=/var/lib/openfsd/openfsd.db
    local unit forward back p how
    unit=$(sums /etc/systemd/system/openfsd.service)
    old_again() { # WHAT
        same_bytes "$1"
        quiet check_old
        nothing_left "$1"
        [ "$(sums /etc/systemd/system/openfsd.service)" = "$unit" ] || fail "$1: the unit file is not the operator's"
        [ "$(stat -c %U /var/lib/openfsd)" = fsduser ] || fail "$1: the folder is not the operator's"
    }
    rm -f "$work/points"
    quiet install_new
    check_new
    forward=$(points)
    rm -f "$work/points"
    quiet go_back
    back=$(points)
    old_again "back"
    "$CTL" legacy-rollback --yes >/dev/null 2>&1 && fail "a second legacy-rollback did something"
    quiet check_old
    echo "points of a move: $(echo $forward)"
    echo "points of the way back: $(echo $back)"
    for how in ${HOWS:-fail KILL INT back}; do
        [ "$how" = back ] && continue
        for p in $forward; do
            STOP=$p HOW=$how install_new >"$work/quiet" 2>&1
            cut_status $? "$how at $p"
            if [ "$how" = KILL ]; then
                # nothing could put it back: the next run does, and then moves over
                quiet install_new
                quiet check_new
                # the first comparison is of the run that took the killed move back, the second is below
                ! grep -q differ "$work/compared" 2>/dev/null || fail "KILL at $p, then again: a database is not what it was"
                quiet go_back
            fi
            old_again "$how at $p"
            echo "ok: $how at $p"
        done
    done
    case " ${HOWS:-back} " in *" back "*) ;; *) return 0 ;; esac
    for p in $back; do
        quiet install_new
        STOP=$p HOW=KILL "$CTL" legacy-rollback --yes >"$work/quiet" 2>&1 && fail "KILL at $p: it says it worked"
        quiet go_back
        old_again "KILL at $p on the way back"
        echo "ok: KILL at $p on the way back, then again"
    done
}
s_cut_own_database() {
    step "every step cut short: the new server has a database of its own"
    make_hook
    own_and_old
    export WATCH="/var/lib/openfsd/openfsd.db /srv/old/openfsd.db"
    local forward p how
    own_again() { # WHAT
        same_bytes "$1"
        wait_for web_up
        probe check "$state" "$WEB" "$FSD" >/dev/null
        nothing_left "$1"
        cmp -s /etc/openfsd/openfsd.env "$work/own.env" || fail "$1: the settings are not what they were"
        [ "$(systemctl is-active openfsd) $(systemctl is-enabled openfsd)" = "active enabled" ] || fail "$1: the server's service is not as it was"
    }
    rm -f "$work/points"
    # the last step fails: all points are passed, and all of it is taken back
    STOP=retired HOW=fail "$CTL" migrate-legacy /srv/old/openfsd.db >"$work/quiet" 2>&1 && fail "it says it worked"
    own_again "fail at the last step"
    forward=$(points | sed '/^retired$/q')
    echo "points: $(echo $forward)"
    for how in ${HOWS:-fail KILL INT}; do
        for p in $forward; do
            STOP=$p HOW=$how "$CTL" migrate-legacy /srv/old/openfsd.db >"$work/quiet" 2>&1
            cut_status $? "$how at $p"
            # at the first point nothing has been stopped or changed: there is nothing to go back from
            if [ "$how" = KILL ] && [ "$p" != record ]; then quiet "$CTL" legacy-rollback --yes; fi
            own_again "$how at $p"
            echo "ok: $how at $p"
        done
    done
    step "and one that works: the database this server had is kept"
    systemctl stop openfsd
    sums /var/lib/openfsd/openfsd.db | cut -d' ' -f1 >"$work/own.sum"
    systemctl start openfsd
    wait_for web_up
    quiet "$CTL" migrate-legacy /srv/old/openfsd.db
    # accounts and settings are the old server's; the address stays this server's, its join link has it
    sed -i 's/"FSD_SERVER_HOSTNAME": "[^"]*"/"FSD_SERVER_HOSTNAME": "192.0.2.10"/' "$work/old-state"
    probe check "$work/old-state" "$WEB" "$FSD"
    grep -qxF "$(cat "$work/own.sum")" < <(sums /var/lib/openfsd/openfsd.db.before-import.* | cut -d' ' -f1) || fail "the database this server had is not kept as it was"
    "$CTL" legacy-rollback --yes >/dev/null 2>&1 && fail "legacy-rollback without an older server did something"
    probe check "$work/old-state" "$WEB" "$FSD"
}
# full_at POINT FOLDER COMMAND...: the disk of FOLDER is full from that point on
full_at() {
    local p=$1 f=$2
    shift 2
    FULL=$f STOP=$p HOW=full "$@" >"$work/quiet" 2>&1 && { cat "$work/quiet"; fail "$f full at $p: it says it worked"; }
    rm -f "$f/full"
}
on_small_disk() { # FOLDER: what is in it now moves to a small disk
    mkdir -p "$work/hold"
    cp -a "$1/." "$work/hold/"
    mount -t tmpfs -o size=8m tmpfs "$1"
    chown --reference="$work/hold" "$1"
    cp -a "$work/hold/." "$1/"
    rm -rf "$work/hold"
}
s_full_disk() {
    step "disks that fill up: the old server's database is where ours goes"
    make_hook
    old_in_our_place
    export WATCH=/var/lib/openfsd/openfsd.db
    local f p
    systemctl stop openfsd fsdweb
    on_small_disk /var/lib/openfsd
    mkdir -p /etc/openfsd
    on_small_disk /etc/openfsd
    systemctl start openfsd fsdweb
    for f in /var/lib/openfsd /etc/openfsd; do
        for p in recorded stopped import-done; do
            # past the import only the record and the settings need room
            [ "$f $p" = "/var/lib/openfsd import-done" ] && continue
            full_at $p "$f" install_new
            same_bytes "$f full at $p"
            quiet check_old
            nothing_left "$f full at $p"
            echo "ok: $f full at $p"
        done
    done
    step "and with room again"
    quiet install_new
    check_new
    quiet go_back
    same_bytes back
    check_old
    systemctl stop openfsd fsdweb
    umount /etc/openfsd /var/lib/openfsd
}
s_full_disk_own() {
    step "disks that fill up: the new server has a database of its own"
    make_hook
    own_and_old
    export WATCH="/var/lib/openfsd/openfsd.db /srv/old/openfsd.db"
    systemctl stop openfsd
    local f p
    on_small_disk /var/lib/openfsd
    on_small_disk /etc/openfsd
    systemctl start openfsd
    for f in /var/lib/openfsd /etc/openfsd; do
        for p in recorded stopped; do
            full_at $p "$f" "$CTL" migrate-legacy /srv/old/openfsd.db
            same_bytes "$f full at $p"
            # without a free byte this server cannot run; then the installer has to say so
            if [ "$(systemctl is-active openfsd)" != active ]; then
                grep -q 'the server does not run: .*openfsdctl start' "$work/quiet" || { cat "$work/quiet"; fail "$f full at $p: it does not say that the server is down"; }
                grep -q 'runs as before' "$work/quiet" && fail "$f full at $p: it says that all is well"
                "$CTL" start >/dev/null 2>&1 || fail "$f full at $p: openfsdctl start, with room again"
            fi
            wait_for web_up
            probe check "$state" "$WEB" "$FSD" >/dev/null
            nothing_left "$f full at $p"
            cmp -s /etc/openfsd/openfsd.env "$work/own.env" || fail "the settings are not what they were"
            echo "ok: $f full at $p"
        done
    done
    systemctl stop openfsd
    umount /etc/openfsd /var/lib/openfsd
}
s_refused_setting() {
    step "a setting the new server refuses: the old server's database is where ours goes"
    make_hook
    old_in_our_place
    export WATCH=/var/lib/openfsd/openfsd.db
    mkdir -p /etc/openfsd
    echo 'OPENFSD_FLIGHT_PLAN_RELINK=never' >/etc/openfsd/openfsd.env
    install_new >"$work/quiet" 2>&1 && fail "it says it worked"
    grep -q 'Start openfsd failed' "$work/install.out" || fail "it is not the start that failed"
    same_bytes "refused setting"
    check_old
    wipe
    step "the same, over a new server with a database of its own"
    own_and_old
    export WATCH="/var/lib/openfsd/openfsd.db /srv/old/openfsd.db"
    # the running server does not read it before it is started again
    echo 'OPENFSD_FLIGHT_PLAN_RELINK=never' >>/etc/openfsd/openfsd.env
    "$CTL" migrate-legacy /srv/old/openfsd.db >"$work/quiet" 2>&1 && fail "it says it worked"
    same_bytes "refused setting"
    cp "$work/own.env" /etc/openfsd/openfsd.env
    systemctl reset-failed openfsd
    systemctl restart openfsd
    wait_for web_up
    probe check "$state" "$WEB" "$FSD"
}
s_uninstall_after_rollback() {
    step "uninstall --purge after going back: the old server's files have our names"
    make_hook
    old_in_our_place
    export WATCH=/var/lib/openfsd/openfsd.db
    quiet install_new
    quiet go_back
    same_bytes back
    "$CTL" uninstall --purge --yes || fail "uninstall"
    check_old
    [ "$(systemctl is-enabled openfsd)" = enabled ] || fail "the old service does not start at boot"
    step "uninstall --purge while the old server is replaced: its database stays"
    quiet install_new
    "$CTL" uninstall --purge --yes || fail "uninstall"
    ls /var/lib/openfsd/openfsd.db.old-server.* >/dev/null || fail "the old server's database is gone"
    install -m 0755 "$here/install.sh" "$CTL"
    quiet go_back
    same_bytes "back after uninstall"
    check_old
}
s_purge_same_user() {
    make_hook
    local layout how
    # its user has our user's name, and its database is where ours goes; and with its own unit names, or our unit's too
    for layout in fsd openfsd; do
        for how in recorded imported settings back; do
            step "unit $layout.service, user openfsd, $([ $how = back ] && echo "moved and back" || echo "a move that fails at $how"), then uninstall --purge"
            wipe
            userdel openfsd 2>/dev/null
            useradd --system --no-create-home openfsd
            mkdir -p /srv/old /var/lib/openfsd
            cp "$old/fsd" "$old/fsdweb" /srv/old/
            chown openfsd: /srv/old /var/lib/openfsd
            DSN='/var/lib/openfsd/openfsd.db?_pragma=busy_timeout(5000)&_pragma=journal_mode(WAL)' UNIT_USER=openfsd
            old_unit $layout fsd "DATABASE_SOURCE_NAME=$DSN" DATABASE_AUTO_MIGRATE=true
            wait_for fsd_up
            old_unit fsdweb fsdweb "DATABASE_SOURCE_NAME=$DSN" FSD_HTTP_SERVICE_ADDRESS=http://127.0.0.1:13618
            UNIT_USER=''
            wait_for web_up
            seed_old "$(journalctl -u $layout --no-pager -o cat | old_password)"
            export WATCH=/var/lib/openfsd/openfsd.db
            if [ $how = back ]; then
                quiet install_new
                quiet check_new
                quiet go_back
            else
                STOP=$how HOW=fail install_new >"$work/quiet" 2>&1
                cut_status $? "fail at $how"
            fi
            same_bytes "$layout, $how"
            local pid
            pid=$(systemctl show $layout -p MainPID --value)
            "$CTL" uninstall --purge --yes || fail "uninstall"
            [ "$(systemctl show $layout -p MainPID --value)" = "$pid" ] || fail "the old server was stopped"
            id openfsd >/dev/null || fail "the old server's user is gone"
            systemctl restart $layout fsdweb
            check_old
            [ "$(systemctl is-enabled $layout)" = enabled ] || fail "the old service does not start at boot"
        done
    done
    wipe
    userdel openfsd 2>/dev/null
    step "and a server that is all ours: nothing is left"
    install_new --server-name NEWNET --host 192.0.2.10 >/dev/null || fail "install"
    "$CTL" uninstall --purge --yes || fail "uninstall"
    ls -d /var/lib/openfsd /etc/openfsd /usr/local/share/openfsd /usr/local/bin/openfsd* /etc/systemd/system/openfsd* 2>/dev/null && fail "something is left"
    id openfsd >/dev/null 2>&1 && fail "the user is left"
    true
}

trap 'umount /etc/openfsd /var/lib/openfsd 2>/dev/null; wipe; rm -rf "$work"' EXIT
for scenario in "$@"; do
    unset OPENFSD_TEST_AT
    umount /etc/openfsd /var/lib/openfsd 2>/dev/null
    wipe
    "s_${scenario//-/_}" || fail "scenario"
    printf 'ok: %s\n' "$scenario"
done
printf '\ninstaller drill: ok (%s)\n' "$*"
