#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# openfsd installer and management console.
#
# Install (Linux, as a user with sudo, or as root):
#
#   curl -fsSL https://raw.githubusercontent.com/renorris/openfsd/beta/install.sh | sudo bash
#
# That address always answers. It installs the newest release; before the first one, the newest release candidate or
# development build; and it leaves the installing to the installer inside that release (ins_hand_over).
#
# The same file is installed as /usr/local/bin/openfsdctl. Run `sudo openfsdctl` for
# the console (settings, users, clients online, logs, backups, updates, and the
# servers of a multi-node network), or `openfsdctl help` for its commands.
#
# Everything below is inside functions and `main` runs on the last line, so a
# download cut short runs nothing. docs/install.md describes what this does; keep
# it in step with the server (AGENTS.md, `make ctl-check`).

# The one exception: a shell that cannot even read the rest (macOS comes with bash 3.2) stops here, with a sentence
# instead of a syntax error somewhere below. Written for any shell; it only ever stops.
case ${BASH_VERSION:-none} in
none | [123].* | 4.[01].*)
    echo "openfsdctl needs bash 4.2 or newer; this is ${BASH_VERSION:+bash }${BASH_VERSION:-another shell}." >&2
    case $(uname -s) in
    Darwin) echo "On a Mac: brew install bash (brew comes from https://brew.sh). Then open a new terminal window and run it with: bash install.sh" >&2 ;;
    *) echo "Run it with bash: sudo bash install.sh (or: curl ... | sudo bash)" >&2 ;;
    esac
    exit 1
    ;;
esac
case :${SHELLOPTS:-}: in *:posix:*) set +o posix ;; esac # started as sh: bash all the same

# ----------------------------------------------------------------------------
# Constants
# ----------------------------------------------------------------------------

ctl_consts() {
    # The node command interface between a manager and the nodes it runs
    # commands on. Bump on any incompatible change to a node command or its
    # output; a manager refuses nodes with a newer one and upgrades older ones.
    CTL_PROTO=1
    CTL_VERSION="@VERSION@" # stamped by `make dist` and the release workflow
    case $CTL_VERSION in @*) CTL_VERSION=checkout ;; esac

    REPO=${OPENFSD_REPO:-renorris/openfsd}
    # the source to build when no release fits: this script's own release,
    # else the branch of the release candidates (main once v2 is released)
    case $CTL_VERSION in v[0-9]*) REF=${OPENFSD_REF:-$CTL_VERSION} ;; *) REF=${OPENFSD_REF:-beta} ;; esac
    GH_API="https://api.github.com/repos/$REPO"
    GH_DL="https://github.com/$REPO/releases/download"

    BIN=/usr/local/bin/openfsd
    CTL=/usr/local/bin/openfsdctl
    COMPLETION=/usr/share/bash-completion/completions/openfsdctl
    OWN_CGROUP=/proc/self/cgroup
    SHARE=/usr/local/share/openfsd
    ETC=/etc/openfsd
    ENVF=$ETC/openfsd.env
    CONF=$ETC/openfsdctl.conf
    NOT_OURS=$ETC/not-ours # what was here before the first installation
    OLDD=$ETC/old-server # what was stopped when an older server was replaced
    DATA=/var/lib/openfsd
    CACHE=/var/cache/openfsd
    UNIT=/etc/systemd/system/openfsd.service
    DROPIN_DIR=/etc/systemd/system/openfsd.service.d
    DROPIN=$DROPIN_DIR/10-openfsdctl.conf
    UPD_SERVICE=/etc/systemd/system/openfsd-update.service
    UPD_TIMER=/etc/systemd/system/openfsd-update.timer
    LOGF=/var/log/openfsdctl.log
    UPD_LOCK=/run/openfsdctl-update.lock
    CADDY_DIR=/etc/caddy
    SVC_USER=openfsd
    CLUSTER_PORT=7100

    # said in more than one place
    UPDATE_TELL="The server restarts; everyone online is connected again within seconds. If the new version does not work, the old one comes back by itself."
    NEEDS_TERMINAL="the setup needs a terminal. Without one: sudo openfsdctl install --yes with options, or sudo openfsdctl set NAME=VALUE"
    APPLIES_LATER="it applies from the next restart: sudo openfsdctl restart"
    UPDATE_BUSY="openfsd is being updated right now. Try again in a few minutes"

    if [ -w /etc ] || [ -d "$ETC" ] || [ "$(id -u)" = 0 ]; then
        FLEET=$ETC/fleet.conf
    else
        FLEET=${XDG_CONFIG_HOME:-$HOME/.config}/openfsdctl/fleet.conf
    fi
}

# ----------------------------------------------------------------------------
# Small utilities
# ----------------------------------------------------------------------------

have() { command -v "$1" >/dev/null 2>&1; }

now() { date +%s; }
span() { # SECONDS in words: 90 s, 5 min, 3 h, 2 days
    local s=$1
    if [ "$s" -lt 100 ]; then printf '%s s' "$s"; elif [ "$s" -lt 6000 ]; then printf '%s min' $((s / 60)); elif [ "$s" -lt 172800 ]; then printf '%s h' $((s / 3600)); else printf '%s days' $((s / 86400)); fi
}
when() { # SECONDS SINCE 1970: this machine's time, "25 Dec 15:26" (with the year when it is another one)
    local f='%-d %b %H:%M'
    [ "$(date +%Y)" = "$(date -d "@$1" +%Y 2>/dev/null || date -r "$1" +%Y 2>/dev/null)" ] || f='%-d %b %Y %H:%M'
    LC_ALL=C date -d "@$1" "+$f" 2>/dev/null || LC_ALL=C date -r "$1" "+$f" 2>/dev/null # GNU, or macOS
}
epoch() { [ -n "$1" ] && date -d "$1" +%s 2>/dev/null; } # any date text of systemd or ours; status 1 when it is none

# log MSG...: append to the operation log (best effort) and, outside the
# full-screen console, to stderr.
log() {
    local line
    line="$(date '+%Y-%m-%dT%H:%M:%S') $*"
    if [ -n "${RUN_LOG:-}" ]; then printf '%s\n' "$line" >>"$RUN_LOG" 2>/dev/null; fi
    if [ -w "$(dirname "$LOGF")" ] || [ -w "$LOGF" ]; then printf '%s\n' "$line" >>"$LOGF" 2>/dev/null; fi
    if [ "${UI_ACTIVE:-0}" != 1 ] && [ "${QUIET:-0}" != 1 ]; then printf '%s\n' "$*" >&2; fi
    return 0
}

# $RUN: this run's working files. Some are secrets (an older server's accounts and its database's password, the first
# administrator's password), so they go when the script ends, and what a killed one left goes the next time.
run_dir() { # [new]
    local d pid
    [ "${1:-}" = new ] && run_clean
    [ -z "${RUN:-}" ] || return 0
    for d in /tmp/openfsdctl-run.*; do
        pid=${d#/tmp/openfsdctl-run.} pid=${pid%%.*}
        [ -d /proc/self ] && [ -O "$d" ] && [ ! -d "/proc/$pid" ] && rm -rf "$d"
    done
    RUN=$(mktemp -d "/tmp/openfsdctl-run.$$.XXXXXX") || die "cannot write to /tmp"
}
# $RUN_LOG: what the steps of this run print. It is for finding out what went wrong, so it goes at the end of a
# console session in which nothing did (LOG_KEEP), and stays otherwise.
log_start() { RUN_LOG=${RUN_LOG:-$(mktemp /tmp/openfsdctl.XXXXXX)}; }
log_clean() {
    [ "${LOG_KEEP:-0}" = 0 ] || return 0
    case ${RUN_LOG:-} in /tmp/openfsdctl.??????) rm -f "$RUN_LOG"; RUN_LOG='' ;; esac
}
run_clean() {
    case ${RUN:-} in
    /tmp/openfsdctl-run.*) rm -rf "$RUN" 2>/dev/null || as_root rm -rf "$RUN" 2>/dev/null ;; # root_fn's are root's
    esac
    unset RUN
    rm -rf /tmp/openfsd-*."$$".* "$PROG_TMP"/openfsd-*."$$".* 2>/dev/null
}
# prog_dir NAME: prints a new folder in which programs can run: with the working files, or beside the installed program
# where /tmp is mounted noexec. run_clean removes it.
PROG_TMP=/usr/local/share
prog_dir() {
    local b d
    for b in "${RUN:-/tmp}" "$PROG_TMP"; do
        d=$(mktemp -d "$b/$1.$$.XXXXXX" 2>/dev/null) || continue
        if printf '#!/bin/sh\n' >"$d/try" && chmod 0700 "$d/try" && "$d/try" 2>/dev/null; then
            rm -f "$d/try"
            printf '%s\n' "$d"
            return 0
        fi
        rm -rf "$d"
    done
    log "no program can be started from /tmp or $PROG_TMP on this machine (is the disk full, or are both mounted noexec?)"
    return 1
}

# held CMD...: for what must not be cut in half, such as a restart with new settings, whose way back is a part of it.
# Ctrl-C, a lost connection and TERM do nothing until it is through. They are ignored, not caught, so that what it runs
# is spared too: a terminal sends Ctrl-C to every program in front. A small watcher tells who presses it (not with
# bash 4.2, which cannot); it ends with us, because it reads from us. In the console the steps say so themselves.
TTY_DEV=/dev/tty
held() {
    local rc old fd=''
    if [ "${HELD:-0}" = 1 ]; then "$@"; return; fi
    old=$(trap -p INT TERM HUP PIPE)
    if [ "${UI_ACTIVE:-0}" != 1 ] && { : >>"$TTY_DEV"; } 2>/dev/null; then
        # (in braces: exec itself would send everything we say from here on to /dev/null)
        { exec {fd}> >(
            exec 9>&- # the lock of the updates is ours, and it can outlive us by a moment
            trap 'trap "" INT; printf "\n%s\n" "One moment: this goes on to its end, or the server would be left half changed." >>"$TTY_DEV"' INT
            while read -r -t 1 _ || [ $? -gt 128 ]; do :; done
        ); } 2>/dev/null
    fi
    trap '' INT TERM HUP PIPE
    HELD=1 HELD_FD=$fd
    "$@"
    rc=$?
    HELD=0 HELD_FD=''
    [ -z "$fd" ] || exec {fd}>&-
    trap - INT TERM HUP PIPE
    eval "$old"
    return $rc
}
# apart CMD...: (in a subshell of its own) CMD goes on after us, so it gets neither the lock of the updates nor what tells
# held's watcher that we are gone, and signals work for it
apart() {
    exec 9>&-
    [ -z "${HELD_FD:-}" ] || exec {HELD_FD}>&-
    trap - INT TERM HUP PIPE
    exec "$@"
}

wrong() { DIE_RC=2 die "$@"; } # a name or a value that cannot be: status 2, as for wrong options
die() {
    [ "${UI_ACTIVE:-0}" = 1 ] && [ "$BASHPID" = "$$" ] && ui_stop # a step that fails leaves the screen alone
    printf '%serror:%s %s\n' "${C_ERR:-}" "${C_0:-}" "$*" >&2
    exit "${DIE_RC:-1}"
}

# Run as root: directly when we are root, else through sudo (asking for the
# password outside the full-screen console when sudo needs it).
as_root() {
    if [ "$(id -u)" = 0 ]; then
        "$@"
    elif [ -n "${NO_ROOT:-}" ]; then # cli_elevate: only looking, and not allowed more
        "$@" 2>/dev/null
    elif sudo -n true 2>/dev/null; then
        sudo -n "$@"
    elif [ "${UI_ACTIVE:-0}" = 1 ]; then
        ui_suspend
        printf 'openfsdctl needs administrator rights for this.\n'
        sudo -v
        ui_resume
        sudo -n "$@"
    else
        sudo "$@"
    fi
}

need_root() {
    [ "$(id -u)" = 0 ] && return 0
    have sudo || die "run this as root (sudo is not installed)"
    # sudo -v asks for a password also where none is needed
    if [ "${UI_ACTIVE:-0}" != 1 ]; then sudo -n true 2>/dev/null || sudo -v || die "administrator rights are needed"; fi
}

# Run a command as the service user (for files under /var/lib/openfsd).
as_svc() {
    if [ "$(id -un)" = "$SVC_USER" ]; then
        "$@"
    elif have runuser; then
        as_root runuser -u "$SVC_USER" -- "$@"
    elif have setpriv; then
        as_root setpriv --reuid="$SVC_USER" --regid="$SVC_USER" --init-groups -- "$@"
    else
        local q
        q=$(printf '%q ' "$@")
        as_root su -s /bin/sh -c "$q" "$SVC_USER"
    fi
}

# JSON string literal for $1 (jq when present, else a careful escape).
# Passwords and tokens reach jq in its environment: the arguments of a process can be read by everyone on the machine.
json_str() {
    if have jq; then
        S=$1 jq -n 'env.S'
        return
    fi
    local s=$1
    s=${s//\\/\\\\}
    s=${s//\"/\\\"}
    s=${s//$'\n'/\\n}
    s=${s//$'\r'/\\r}
    s=${s//$'\t'/\\t}
    printf '"%s"' "$s"
}

# A value inside double quotes in a curl config file.
curlq() {
    local s=$1
    s=${s//\\/\\\\}
    s=${s//\"/\\\"}
    s=${s//$'\n'/\\n}
    s=${s//$'\r'/\\r}
    s=${s//$'\t'/\\t}
    printf '"%s"' "$s"
}

# Version comparison for vMAJOR.MINOR.PATCH[-pre] (and v1.0-beta.9 style).
# ver_cmp A B prints -1, 0 or 1. Anything that is not a version (a checkout's
# git describe, "dev") sorts below every release.
ver_norm() {
    local v=${1#v} core pre
    case $v in
    *[!0-9A-Za-z.+-]* | "") printf '0.0.0 ~\n'; return ;;
    esac
    case $v in
    *-g[0-9a-f]* | *-dirty | dev | *@*) printf '0.0.0 ~\n'; return ;;
    esac
    core=${v%%[-+]*}
    pre=''
    [ "$core" != "$v" ] && pre=${v#"$core"} && pre=${pre#[-+]}
    case $core in
    *[!0-9.]* | "") printf '0.0.0 ~\n'; return ;;
    esac
    printf '%s %s\n' "$core" "${pre:-~~}"
}
ver_cmp() {
    local a b ac ap bc bp i x y
    a=$(ver_norm "$1")
    b=$(ver_norm "$2")
    ac=${a% *} ap=${a#* } bc=${b% *} bp=${b#* }
    local IFS=.
    # shellcheck disable=SC2206
    local A=($ac) B=($bc)
    unset IFS
    for i in 0 1 2 3; do
        x=${A[$i]:-0} y=${B[$i]:-0}
        x=$((10#$x)) y=$((10#$y))
        if [ "$x" -lt "$y" ]; then echo -1; return; fi
        if [ "$x" -gt "$y" ]; then echo 1; return; fi
    done
    # "~~" (a release) sorts after any prerelease; "~" (not a version) before all.
    if [ "$ap" = "$bp" ]; then echo 0; return; fi
    if [ "$ap" = "~" ]; then echo -1; return; fi
    if [ "$bp" = "~" ]; then echo 1; return; fi
    if [ "$ap" = "~~" ]; then echo 1; return; fi
    if [ "$bp" = "~~" ]; then echo -1; return; fi
    if [ "$(printf '%s\n%s\n' "$ap" "$bp" | sort -V | head -n1)" = "$ap" ]; then echo -1; else echo 1; fi
}
ver_lt() { [ "$(ver_cmp "$1" "$2")" = -1 ]; }
ver_is_release() { [ "$(ver_norm "$1")" != "0.0.0 ~" ]; }

sha256_of() {
    if have sha256sum; then sha256sum "$1" | cut -d' ' -f1; else shasum -a 256 "$1" | cut -d' ' -f1; fi
}

# A random password: 16 characters from [A-Za-z0-9].
rand_pw() {
    local s
    # (not "tr </dev/urandom | head": where SIGPIPE is ignored, tr never ends)
    s=$(head -c 600 /dev/urandom | LC_ALL=C tr -dc 'A-Za-z0-9' | head -c 16)
    printf '%s' "$s"
}

# Download URL to FILE (curl, else wget).
fetch() {
    if have curl; then
        curl -fsSL --retry 3 --connect-timeout 10 -o "$2" "$1"
    else
        wget -q -O "$2" "$1"
    fi
}
fetch_stdout() {
    if have curl; then curl -fsSL --retry 2 --connect-timeout 10 "$1"; else wget -q -O - "$1"; fi
}

trim() {
    local s=$1
    s=${s#"${s%%[![:space:]]*}"}
    s=${s%"${s##*[![:space:]]}"}
    printf '%s' "$s"
}

# ----------------------------------------------------------------------------
# Settings files: /etc/openfsd/openfsd.env (the server's environment, read by
# systemd) and /etc/openfsd/openfsdctl.conf (this tool's own settings). Both
# are KEY=VALUE lines; values with characters outside a safe set are written
# in double quotes. Lines we do not know are kept as they are.
# ----------------------------------------------------------------------------

kv_quote() {
    case $1 in
    *[!A-Za-z0-9._:/@,=+%~^-]* | "")
        local s=${1//\\/\\\\}
        s=${s//\"/\\\"}
        printf '"%s"' "$s"
        ;;
    *) printf '%s' "$1" ;;
    esac
}

kv_get() { # FILE KEY -> value; status 1 when unset
    local f=$1 k=$2 line v found=1
    [ -r "$f" ] || return 1
    while IFS='' read -r line || [ -n "$line" ]; do
        case $line in
        "$k="*)
            v=${line#"$k="}
            if [ "${v#\"}" != "$v" ] && [ "${v%\"}" != "$v" ]; then
                v=${v#\"}
                v=${v%\"}
                v=${v//\\\"/\"}
                v=${v//\\\\/\\}
            elif [ "${v#\'}" != "$v" ] && [ "${v%\'}" != "$v" ]; then
                v=${v#\'}
                v=${v%\'}
            fi
            found=0
            ;;
        esac
    done <"$f"
    [ $found = 0 ] && printf '%s' "$v"
    return $found
}

# kv_set FILE KEY VALUE: replace (or append) the line; atomic rename.
kv_set() {
    local f=$1 k=$2 v=$3 tmp line done=0 bad=0
    tmp=$(mktemp "${f}.XXXXXX") || return 1
    if [ -f "$f" ]; then
        while IFS='' read -r line || [ -n "$line" ]; do
            case $line in
            "$k="*)
                if [ $done = 0 ]; then printf '%s=%s\n' "$k" "$(kv_quote "$v")" || bad=1; fi
                done=1
                ;;
            *) printf '%s\n' "$line" || bad=1 ;;
            esac
        done <"$f" >"$tmp" || bad=1
    fi
    if [ $done = 0 ]; then printf '%s=%s\n' "$k" "$(kv_quote "$v")" >>"$tmp" || bad=1; fi
    kv_done "$tmp" "$f" $bad
}

kv_unset() {
    local f=$1 k=$2 tmp line bad=0
    [ -f "$f" ] || return 0
    tmp=$(mktemp "${f}.XXXXXX") || return 1
    while IFS='' read -r line || [ -n "$line" ]; do
        case $line in
        "$k="*) ;;
        *) printf '%s\n' "$line" || bad=1 ;;
        esac
    done <"$f" >"$tmp" || bad=1
    kv_done "$tmp" "$f" $bad
}
# kv_done NEW FILE BAD: only a file that was written completely takes the old one's place
kv_done() {
    if [ "$3" = 0 ] && chmod "${KV_MODE:-0640}" "$1" && mv -f "$1" "$2"; then return 0; fi
    rm -f "$1"
    echo "cannot write $2 (is the disk full?): it is as it was" >&2
    return 1
}

env_get() { kv_get "$ENVF" "$1"; }
env_or() { local v; v=$(kv_get "$ENVF" "$1") && [ -n "$v" ] && { printf '%s' "$v"; return; }; printf '%s' "$2"; }
conf_get() { kv_get "$CONF" "$1"; }
conf_or() { local v; v=$(kv_get "$CONF" "$1") && [ -n "$v" ] && { printf '%s' "$v"; return; }; printf '%s' "$2"; }

# Comma-separated list helpers (edge keys, core links, peers).
list_has() { case ",$1," in *",$2,"*) return 0 ;; esac; return 1; }
list_add() {
    if [ -z "$1" ]; then printf '%s' "$2"; elif list_has "$1" "$2"; then printf '%s' "$1"; else printf '%s,%s' "$1" "$2"; fi
}
list_del() {
    local out='' item IFS=,
    for item in $1; do
        [ "$item" = "$2" ] && continue
        [ -n "$item" ] && out=${out:+$out,}$item
    done
    printf '%s' "$out"
}

# ----------------------------------------------------------------------------
# Terminal UI
#
# A small full-screen toolkit on plain ANSI escapes: no dialog, whiptail or
# ncurses. Input and output go through fd 3 (/dev/tty), so it works when the
# script itself arrives on stdin (curl | bash). Without a terminal, or with
# --yes, nothing here is drawn and the defaults are taken.
# ----------------------------------------------------------------------------

# Lengths are counted in characters only when the locale exists on this machine, and ssh passes on the caller's.
ui_locale() {
    local s='é' l
    declare -gA CW=()
    G_UTF=0
    case "${LC_ALL:-${LC_CTYPE:-${LANG:-}}}" in *[Uu][Tt][Ff]-8* | *[Uu][Tt][Ff]8*) G_UTF=1 ;; esac
    [ ${#s} = 1 ] && return
    for l in C.UTF-8 C.utf8 en_US.UTF-8 en_US.utf8 UTF-8; do
        { unset LC_ALL; LC_CTYPE=$l; } 2>/dev/null
        [ ${#s} = 1 ] && return
    done
    G_UTF=0
}

ui_glyphs() {
    if [ "${G_UTF:-0}" = 1 ]; then
        G_H='─' G_V='│' G_TL='╭' G_TR='╮' G_BL='╰' G_BR='╯' G_SEL='▸' G_OK='✔' G_NO='✖' G_DOT='●'
        G_ODOT='○' G_ON='◉' G_OFF='◯' G_WARN='▲' G_ELL='…' G_DIAMOND='◆' G_ARROW='›' G_CUT='…' G_BULLET='•' G_NL='⏎'
        K_UD='↑↓' K_EN='⏎'
        G_SPIN=(⠋ ⠙ ⠹ ⠸ ⠼ ⠴ ⠦ ⠧ ⠇ ⠏)
    else
        G_H='-' G_V='|' G_TL='+' G_TR='+' G_BL='+' G_BR='+' G_SEL='>' G_OK='+' G_NO='x' G_DOT='*'
        G_ODOT='o' G_ON='[x]' G_OFF='[ ]' G_WARN='!' G_ELL='...' G_DIAMOND='*' G_ARROW='>' G_CUT='>' G_BULLET='*' G_NL='|'
        K_UD='up/down' K_EN='enter'
        G_SPIN=('|' '/' '-' '\')
    fi
}

# The 256-colour values are readable on black and on white (contrast 2.9 or more on both).
ui_colors() {
    C_0='' C_B='' C_D='' C_ACC='' C_ACC2='' C_OK='' C_WARN='' C_ERR='' C_SEL=''
    if [ -n "${NO_COLOR:-}" ] || [ "${TERM:-dumb}" = dumb ]; then return; fi
    local e=$'\e'
    C_0="${e}[0m" C_B="${e}[1m" C_D="${e}[2m"
    case "${COLORTERM:-}${TERM:-}" in
    *truecolor* | *24bit* | *256*)
        C_ACC="${e}[38;5;32m" C_ACC2="${e}[38;5;99m" C_OK="${e}[38;5;34m" C_WARN="${e}[38;5;136m"
        C_ERR="${e}[38;5;167m" C_SEL="${e}[48;5;24m${e}[38;5;231m" C_D="${e}[38;5;244m"
        ;;
    *)
        C_ACC="${e}[36m" C_ACC2="${e}[35m" C_OK="${e}[32m" C_WARN="${e}[33m" C_ERR="${e}[31m" C_SEL="${e}[7m"
        ;;
    esac
}

ui_open() {
    UI_TTY=0
    [ "${ASSUME_YES:-0}" = 1 ] && return 1
    { exec 3<>/dev/tty; } 2>/dev/null || return 1
    [ -t 3 ] || return 1
    UI_TTY=1
}

# The size of the window. Asks the terminal only at the start and after a resize.
ui_size() {
    [ "${UI_RESIZED:-1}" = 1 ] || [ -z "${ROWS:-}" ] || return 0
    UI_RESIZED=0 UI_LAST=()
    local s
    s=$(stty size <&3 2>/dev/null) || s="24 80"
    ROWS=${s% *} COLS=${s#* }
    [ "$ROWS" -gt 0 ] 2>/dev/null || ROWS=24
    [ "$COLS" -gt 0 ] 2>/dev/null || COLS=80
    W=$((COLS - 4))
    [ $W -gt 100 ] && W=100
    [ $W -lt 36 ] && W=36 # smaller than what is drawn at all (ui_draw)
    MARGIN=$((COLS > W ? (COLS - W) / 2 : 0))
    printf -v PAD '%*s' "$MARGIN" ''
    printf -v UI_HR '%*s' "$W" ''
    UI_HR=${UI_HR// /$G_H}
}

ui_start() {
    [ "$UI_TTY" = 1 ] || return 1
    [ "${UI_ACTIVE:-0}" = 1 ] && return 0
    UI_STTY=$(stty -g <&3)
    stty -echo -icanon min 1 time 0 susp undef <&3 # ctrl-z would leave the shell on our screen
    printf '\e[?1049h\e[?25l\e[?7l' >&3            # ?7l: a line that is too long is cut, it cannot scroll the screen
    UI_ACTIVE=1 UI_RESIZED=1
    trap 'UI_RESIZED=1' WINCH
    ui_size
}

ui_stop() {
    [ "${UI_ACTIVE:-0}" = 1 ] || return 0
    printf '\e[?7h\e[?25h\e[?1049l' >&3
    [ -n "${UI_STTY:-}" ] && stty "$UI_STTY" <&3
    UI_ACTIVE=0
}
ui_suspend() { ui_stop; }
ui_resume() { ui_start; }

# ---- text ------------------------------------------------------------------
#
# Widths are columns on the screen, not characters or bytes. The helpers whose
# names end in _ leave their result in a variable (N, R, WRAP) instead of
# printing it: a screen is drawn many times, and each $(...) starts a process.

vlen_() { # TEXT -> N: columns on the screen (colours 0, CJK and emoji 2, combining marks 0)
    local s=$1 r c i
    case $s in *$'\e'*) s=${s//$'\e'\[*([0-9;])m/} ;; esac # (the patterns are slow, and most text is plain)
    N=${#s}
    case $s in *[![:ascii:]]*) r=${s//[[:ascii:]]/} ;; *) return 0 ;; esac
    for ((i = 0; i < ${#r}; i++)); do
        c=${r:i:1}
        [ -n "${CW[$c]:-}" ] || cw_ "$c"
        N=$((N + CW[$c] - 1))
    done
}
cw_() {
    local c w=1
    printf -v c %d "'$1"
    if ((c >= 0x300 && c <= 0x36f || c >= 0x200b && c <= 0x200f || c >= 0xfe00 && c <= 0xfe0f)); then w=0
    elif ((c >= 0x1100 && c <= 0x115f || c >= 0x2e80 && c <= 0xa4cf || c >= 0xac00 && c <= 0xd7a3 || c >= 0xf900 && c <= 0xfaff || c >= 0xfe30 && c <= 0xfe6f || c >= 0xff00 && c <= 0xff60 || c >= 0xffe0 && c <= 0xffe6 || c >= 0x1f300 && c <= 0x1f64f || c >= 0x1f680 && c <= 0x1f6c5 || c >= 0x1f900 && c <= 0x1f9ff || c >= 0x20000 && c <= 0x3fffd)); then w=2; fi
    CW[$1]=$w
}
cut_() { # TEXT COLUMNS -> R, N: at most that wide, colours kept
    local s=$1 w=$2 out='' seg i c n=0
    while [ -n "$s" ]; do
        if [ "${s:0:2}" = $'\e[' ]; then
            seg=${s%%m*}m
            out+=$seg s=${s:${#seg}}
            continue
        fi
        seg=${s%%$'\e'*}
        [ -n "$seg" ] || { s=${s:1}; continue; }
        s=${s:${#seg}}
        vlen_ "$seg"
        if ((n + N <= w)); then out+=$seg n=$((n + N)); continue; fi
        if [ "$N" = "${#seg}" ]; then out+=${seg:0:w-n} n=$w; break; fi
        for ((i = 0; i < ${#seg}; i++)); do
            c=${seg:i:1}
            vlen_ "$c"
            ((n + N > w)) && break
            out+=$c n=$((n + N))
        done
        break
    done
    R=$out N=$n
}
fit_() { # TEXT COLUMNS -> R: exactly that wide
    local w=$2
    [ "$w" -gt 0 ] || { R=''; return; }
    vlen_ "$1"
    if [ "$N" -le "$w" ]; then printf -v R '%s%*s' "$1" $((w - N)) ''; return; fi
    cut_ "$1" $((w - 1))
    printf -v R '%s%s%s%*s' "$R" "$G_CUT" "$C_0" $((w - 1 - N)) ''
}
row_() { # WIDTH TEXT [WIDTH TEXT]... -> R: the columns of a table (width 0: as it is)
    local out=''
    while [ $# -gt 1 ]; do
        if [ "$1" = 0 ]; then out+=$2; else fit_ "$2" "$1"; out+="$R "; fi
        shift 2
    done
    R=$out
}
clean_() { # TEXT -> R: tabs as spaces; colours stay, every other control character and sequence goes
    R=${1//$'\t'/    }
    case $R in *[[:cntrl:]]*) ;; *) return ;; esac
    local s=$R t out=''
    while [[ $s == *$'\e'* ]]; do
        t=${s%%$'\e'*} out+=${t//[[:cntrl:]]/} s=${s#*$'\e'}
        case $s in
        '['*)
            t=${s:1} t=${t%%[!0-9;:<=>?]*} s=${s:1} s=${s:${#t}}
            case $s in
            m*) case $t in *[!0-9\;]*) ;; *) [ -z "$C_0" ] || out+=$'\e['${t}m ;; esac; s=${s:1} ;;
            '' | [[:cntrl:]]*) ;; # cut off in the middle
            *) s=${s:1} ;;
            esac
            ;;
        ']'*) case $s in *$'\a'*) s=${s#*$'\a'} ;; *$'\e\\'*) s=${s#*$'\e\\'} ;; *) s=${s:1} ;; esac ;; # a window title
        [\(\)]?*) s=${s:2} ;; # a character set
        esac
    done
    R=$out${s//[[:cntrl:]]/}
}
vlen() { vlen_ "$1"; printf '%s' "$N"; }
fit() { fit_ "$1" "$2"; printf '%s' "$R"; }
hr() { local s; printf -v s '%*s' "${1:-$W}" ''; printf '%s' "${s// /$G_H}"; }
wrap_() { # COLUMNS TEXT [INDENT] -> WRAP
    local w=$1 ind=${3:-} line word cur rest=$2$'\n'
    WRAP=()
    while [ -n "$rest" ]; do
        line=${rest%%$'\n'*} rest=${rest#*$'\n'}
        vlen_ "$line"
        if [ "$N" -le "$w" ]; then WRAP+=("$line"); continue; fi
        cur=${line%%[! ]*} line=${line#"$cur"}
        while [ -n "$line" ]; do
            word=${line%%[ ]*} line=${line#"$word"}
            vlen_ "$cur$word"
            if [ "$N" -gt "$w" ]; then
                [ -n "${cur// /}" ] && { WRAP+=("${cur%"${cur##*[! ]}"}"); cur=$ind; }
                vlen_ "$cur$word"
                while [ "$N" -gt "$w" ]; do
                    cut_ "$cur$word" "$w"
                    word=$cur$word word=${word:${#R}}
                    WRAP+=("$R")
                    cur=$ind
                    vlen_ "$cur$word"
                done
            fi
            cur+=$word
            word=${line%%[! ]*}
            cur+=$word line=${line#"$word"}
        done
        [ -n "${cur// /}" ] && WRAP+=("$cur")
    done
    case $2 in *$'\e'*) carry_ ;; esac
}
carry_() { # WRAP: a colour that goes on in the next row is closed at the end of this one and opened again there
    local i s t on=''
    for i in "${!WRAP[@]}"; do
        s=$on${WRAP[i]} t=$on${WRAP[i]} on=''
        while [[ $t == *$'\e['* ]]; do
            t=${t#*$'\e['}
            case ${t%%m*} in '' | 0) on='' ;; *) on+=$'\e['${t%%m*}m ;; esac
        done
        [ -z "$on" ] || s+=$'\e[0m'
        WRAP[i]=$s
    done
}
clip_() { # LINES COLUMNS: WRAP has no more than these; "…" at its end says that something is left out
    local n=$1 l e
    [ "$n" -gt 0 ] || { WRAP=(); return 0; }
    [ ${#WRAP[@]} -gt "$n" ] || return 0
    while [ "$n" -gt 1 ] && [ -z "${WRAP[n - 1]// /}" ]; do n=$((n - 1)); done
    WRAP=("${WRAP[@]:0:n}")
    l=${WRAP[n - 1]}
    vlen_ "$G_ELL"; e=$((N + 1))
    vlen_ "$l"
    if [ $((N + e)) -gt "$2" ]; then cut_ "$l" $(($2 - e)); l=$R; case $l in *[!\ ]\ *) l=${l% *} ;; esac; fi
    case $l in *$'\e'*) l+=$C_0 ;; esac
    WRAP[n - 1]="${l%"${l##*[! ]}"} $G_ELL"
}
wrap_into() { wrap_ "$2" "$3"; eval "$1=(\"\${WRAP[@]}\")"; }

# ---- drawing ---------------------------------------------------------------
#
# Screen state, set by each screen before ui_draw.
#   UI_TITLE  breadcrumb, e.g. "Network › Add a server"
#   UI_BODY   array of body lines (may hold color codes)
#   UI_HINT   footer key help
#   UI_STEP   right side of the footer
UI_BODY=()
UI_LAST=()
body_() { # -> UI_AVAIL: the rows between the title and the foot. A small window has no empty rows around the title
    local r=$((ROWS < 12 ? 12 : ROWS))
    UI_AVAIL=$((r < 16 ? r - 5 : r - 7))
}
ui_draw() { # writes the rows that changed since the last frame, in one write
    ui_size
    body_
    local -a rows=()
    local left right lw rw i avail=$UI_AVAIL out=''
    if [ "$ROWS" -lt 12 ] || [ "$COLS" -lt 40 ]; then
        printf '\e[H\e[2J%s' "Make the window larger: 40x12 or more (now ${COLS}x$ROWS)." >&3
        UI_LAST=()
        return
    fi
    left="${C_ACC}${C_B}${G_DIAMOND} openfsd${C_0}${HDR_CONTEXT:+ ${C_D}${HDR_CONTEXT}${C_0}}" right=${HDR_STATUS:-}
    vlen_ "$right"; rw=$N
    vlen_ "$left"; lw=$N
    ((lw + rw + 1 > W)) && right='' rw=0
    fit_ "$left" $((W - rw)); rows+=("$R$right")
    [ "$ROWS" -lt 16 ] || rows+=("$C_D$UI_HR$C_0")
    fit_ "${UI_TITLE:-}" "$W"; rows+=("$C_B$R$C_0")
    [ "$ROWS" -lt 16 ] || rows+=("")
    for ((i = 0; i < avail; i++)); do rows+=("${UI_BODY[i]:-}"); done
    vlen_ "${UI_STEP:-}"; rw=$N right=${UI_STEP:-}
    vlen_ "${UI_HINT:-}"
    ((N + rw + 1 > W)) && right='' rw=0
    fit_ "${UI_HINT:-}" $((W - rw)); rows+=("$C_D$UI_HR$C_0" "$C_D$R$right$C_0")
    [ ${#UI_LAST[@]} = 0 ] && out=$'\e[H\e[2J'
    for ((i = 0; i < ${#rows[@]}; i++)); do
        [ ${#UI_LAST[@]} -gt 0 ] && [ "${UI_LAST[i]}" = "${rows[i]}" ] && continue
        out+=$'\e['$((i + 1))$';1H'$PAD${rows[i]}$'\e[K'
    done
    UI_LAST=("${rows[@]}")
    [ -z "$out" ] || printf '%s' "$out" >&3
}
# Before a frame: is another key waiting already? Then draw after it (at most 15 keys later).
ui_behind() { if [ "${UI_SKIP:-0}" -lt 15 ] && read -t 0 -u 3; then UI_SKIP=$((UI_SKIP + 1)); return 0; fi; UI_SKIP=0; return 1; }
# Keys typed for the screen before do not answer this one. Not for inputs, where people paste.
ui_flush() { while read -t 0 -u 3; do IFS='' read -rsn1 -t 0.01 -u 3 _ || break; done; }

# Read one key into KEY: up down left right pgup pgdn home end enter esc tab
# backspace delete space ctrl-u ctrl-w ctrl-k, resize (draw again), or the
# character. Returns 1 on a timeout (with $1 seconds).
ui_key() { # [SECONDS]
    local k rest rc left=${1:-} end=''
    KEY=''
    case $left in '' | *.*) ;; *) end=$((SECONDS + left)) ;; esac
    while :; do
        if [ "${UI_RESIZED:-0}" = 1 ]; then KEY=resize; return 0; fi
        # A key that comes just when the time is up is in k, with the status of a timeout: not to be lost. -d '' gives
        # Enter as a character too, or it could not be told from nothing.
        case $left in *.*) IFS='' read -rsn1 -d '' -t "$left" -u 3 k ;; *) IFS='' read -rsn1 -d '' -t 0.25 -u 3 k ;; esac
        rc=$?
        { [ $rc = 0 ] || [ -n "$k" ]; } && break
        if [ $rc -le 128 ]; then # the terminal is gone
            [ -n "${S_RUNNING:-}" ] || exit 130
            S_STOP=hup # steps_run lets the running step finish first
            return 1
        fi
        case $left in *.*) return 1 ;; esac
        [ -n "$end" ] && [ $SECONDS -ge "$end" ] && return 1
    done
    case $k in
    $'\e')
        rest=''
        IFS='' read -rsn1 -t 0.1 -u 3 k
        rest=$k
        if [ "$rest" = "[" ] || [ "$rest" = "O" ]; then
            while IFS='' read -rsn1 -t 0.1 -u 3 k || [ -n "$k" ]; do
                rest+=$k
                case $k in [A-Za-z~]) break ;; esac
            done
        fi
        case $rest in
        "") KEY=esc ;;
        "[A" | "OA") KEY=up ;;
        "[B" | "OB") KEY=down ;;
        "[C" | "OC") KEY=right ;;
        "[D" | "OD") KEY=left ;;
        "[5~") KEY=pgup ;;
        "[6~") KEY=pgdn ;;
        "[H" | "OH" | "[1~" | "[7~") KEY=home ;;
        "[F" | "OF" | "[4~" | "[8~") KEY=end ;;
        "[3~") KEY=delete ;;
        *) KEY=unknown ;;
        esac
        ;;
    $'\n' | $'\r') KEY=enter ;;
    "") KEY=unknown ;; # ctrl-space
    $'\t') KEY=tab ;;
    $'\x7f' | $'\b') KEY=backspace ;;
    $'\x01') KEY=home ;;
    $'\x05') KEY=end ;;
    $'\x0b') KEY=ctrl-k ;;
    $'\x0c') KEY=resize UI_RESIZED=1 ;; # ctrl-l
    $'\x15') KEY=ctrl-u ;;
    $'\x17') KEY=ctrl-w ;;
    " ") KEY=space ;;
    [[:cntrl:]]) KEY=unknown ;;
    *) KEY=$k ;;
    esac
    return 0
}

# ---- menus -----------------------------------------------------------------
#
#   menu_reset; menu_add KEY LABEL [DESCRIPTION] [RIGHT]; ui_menu "Title" "Intro" [DEFAULT_KEY]
#
# The chosen key is in REPLY_KEY; status 1 when the user went back (esc, q,
# left). After menu_reset, a menu can also set:
#   M_HEADER    column heading above the items (make both with row_)
#   M_REFRESH   function that fills the menu again ("r"); M_TICK: every so many seconds.
#               The bar stays on the item with the same KEY, so KEY must name the thing, not its row
#   M_INTRO     the intro, when it changes with a refresh
#   M_FIT       function that builds the items again when the window has another width (rows made with row_ fit one
#               width only); "return": ui_menu returns with "fit:KEY" and the caller's loop builds them
#   M_TOP=1     the first screen: only "q" leaves it
#   M_CHECKMODE=1 with menu_tick: boxes, switched with space; M_CHECK has the answers
menu_reset() { M_KEYS=() M_LABELS=() M_DESCS=() M_RIGHT=() M_HEADER='' M_CHECKMODE=0 M_CHECK=() M_REFRESH='' M_TICK='' M_INTRO='' M_TOP=0 M_FIT='' M_W=${W:-80}; }
menu_add() {
    M_KEYS+=("$1")
    M_LABELS+=("$2")
    M_DESCS+=("${3:-}")
    M_RIGHT+=("${4:-}")
    M_CHECK+=(0)
}
menu_tick() { menu_add "$1" "$2" "$3"; M_CHECK[${#M_CHECK[@]} - 1]=$4; } # KEY LABEL DESC 1|0: one with a box
menu_sep() { menu_add "--${#M_KEYS[@]}" "$1"; } # a heading: it cannot be chosen

menu_keep() { # after a refresh: stay on the item with KEY, wherever it is now; else on the nearest
    local i
    n=${#M_KEYS[@]}
    for ((i = 0; i < n; i++)); do [ "${M_KEYS[i]}" = "$1" ] && { sel=$i; return; }; done
    ((sel >= n)) && sel=$((n > 0 ? n - 1 : 0))
    while [ $sel -gt 0 ] && [ "${M_KEYS[sel]:0:2}" = -- ]; do sel=$((sel - 1)); done # it has gone: not on a heading
}
ui_menu() {
    local title=$1 intro=${2:-} def=${3:-} sel=0 top=0 i n=${#M_KEYS[@]} k find='' avail end line mark right lw was='' moved=1 gap hd
    local -a il dl
    def=${def#fit:}
    for ((i = 0; i < n; i++)); do [ "${M_KEYS[i]}" = "$def" ] && sel=$i; done
    while [ "$sel" -lt "$n" ] && [ "${M_KEYS[sel]:0:2}" = -- ]; do sel=$((sel + 1)); done
    ui_flush
    while :; do
        if ! ui_behind; then
            ui_size
            body_
            if [ -n "$M_FIT" ] && [ "$M_W" != "$W" ]; then # columns that were made for another width
                [ "$M_FIT" != return ] || { REPLY_KEY=fit:${M_KEYS[sel]:-}; return 0; }
                k=${M_KEYS[sel]:-}
                "$M_FIT"
                menu_keep "$k"
            fi
            UI_TITLE=$title il=() dl=() WRAP=() gap=1 hd=$((${#M_HEADER} > 0))
            [ -z "${M_INTRO:-$intro}" ] || wrap_ "$W" "${M_INTRO:-$intro}"
            if [ "${M_YESNO:-0}" = 1 ] && [ $((${#WRAP[@]} + 1 + n + 1)) -gt "$UI_AVAIL" ]; then
                # a question that does not fit: its words get every row that the answers leave
                gap=0 avail=$n
                [ ${#WRAP[@]} -ge $((UI_AVAIL - n)) ] || WRAP+=("")
                clip_ $((UI_AVAIL - n)) "$W"
                il=("${WRAP[@]}")
            else
                il=("${WRAP[@]}")
                [ ${#il[@]} = 0 ] || il+=("")
                [ -n "${M_DESCS[sel]:-}" ] && { wrap_ $((W - 6)) "${M_DESCS[sel]}"; clip_ $((ROWS / 5)) $((W - 6)); dl=("${WRAP[@]}"); }
                avail=$((UI_AVAIL - gap - ${#il[@]} - ${#dl[@]} - hd))
                if [ $avail -lt 4 ] && [ $avail -lt $n ]; then # a small window: the choices matter more than the words above them
                    # but what just happened, or went wrong, is said: with two choices, and no words about them
                    k=4
                    case ${M_INTRO:-$intro} in "$C_OK$G_OK"* | "$C_ERR$G_NO"* | "$C_WARN$G_WARN"*) k=2 avail=$((avail + ${#dl[@]})) dl=() ;; esac
                    k=$((${#il[@]} - (n < k ? n : k) + avail))
                    if [ $k -ge 2 ]; then WRAP=("${il[@]:0:${#il[@]}-1}"); clip_ $((k - 1)) "$W"; il=("${WRAP[@]}" ""); else il=(); fi
                    avail=$((UI_AVAIL - gap - ${#il[@]} - ${#dl[@]} - hd))
                    [ $avail -lt 1 ] && dl=() avail=$((UI_AVAIL - gap - hd))
                fi
            fi
            [ $sel -lt $top ] && top=$sel
            [ $sel -ge $((top + avail)) ] && top=$((sel - avail + 1))
            # the heading above the first item is seen with it
            [ $top -gt 0 ] && [ $top = $sel ] && [ "${M_KEYS[top - 1]:0:2}" = -- ] && top=$((top - 1))
            UI_BODY=("${il[@]}")
            [ -n "$M_HEADER" ] && { fit_ "$M_HEADER" $((W - 6)); UI_BODY+=("     $C_D$R$C_0"); }
            end=$((top + avail))
            [ $end -gt $n ] && end=$n
            for ((i = top; i < end; i++)); do
                if [ "${M_KEYS[i]:0:2}" = -- ]; then UI_BODY+=("  $C_ACC2${M_LABELS[i]}$C_0"); continue; fi
                mark='' right=${M_RIGHT[i]}
                [ "$M_CHECKMODE" = 1 ] && if [ "${M_CHECK[i]}" = 1 ]; then mark="$C_OK$G_ON$C_0 "; else mark="$C_D$G_OFF$C_0 "; fi
                lw=$((W - 6))
                [ -n "$right" ] && { vlen_ "$right"; lw=$((lw - N - 1)); right=" $right"; }
                fit_ "$mark${M_LABELS[i]}" $lw
                line=$R$right
                if [ $i = $sel ]; then UI_BODY+=("  $C_ACC$G_SEL$C_0 $C_SEL ${line//$'\e'\[*([0-9;])m/} $C_0"); else UI_BODY+=("     $line"); fi
            done
            if [ $top -gt 0 ] || [ $end -lt $n ]; then UI_BODY+=("     $C_D$((sel + 1))/$n$C_0"); elif [ $gap = 1 ]; then UI_BODY+=(""); fi
            for line in "${dl[@]}"; do UI_BODY+=("     $C_D$line$C_0"); done
            UI_HINT="$K_UD move  $K_EN select"
            [ "$M_CHECKMODE" = 1 ] && UI_HINT="$K_UD move  space on/off  $K_EN continue"
            if [ "${M_TOP:-0}" = 1 ]; then UI_HINT+="  q quit"; else UI_HINT+="  esc back"; fi
            [ $n -gt $avail ] && UI_HINT+="  / find"
            [ -n "$M_REFRESH" ] && UI_HINT+="  r refresh"
            ui_draw
        fi
        [ $moved = 1 ] && was=${M_KEYS[sel]:-} moved=0
        if ! ui_key "$M_TICK"; then "$M_REFRESH"; menu_keep "$was"; continue; fi
        case $KEY in r | resize) ;; *) moved=1 ;; esac
        case $KEY in
        up | k) for ((k = sel - 1; k >= 0; k--)); do [ "${M_KEYS[k]:0:2}" != -- ] && { sel=$k; break; }; done ;;
        down | j) for ((k = sel + 1; k < n; k++)); do [ "${M_KEYS[k]:0:2}" != -- ] && { sel=$k; break; }; done ;;
        pgup) sel=$((sel > avail ? sel - avail : 0)) ;;
        pgdn) sel=$((sel + avail < n ? sel + avail : n - 1)) ;;
        home) sel=0 ;;
        end) sel=$((n - 1)) ;;
        space) [ "$M_CHECKMODE" = 1 ] && M_CHECK[sel]=$((1 - M_CHECK[sel])) ;;
        / | n)
            [ "$KEY" = / ] && { ui_ask find || continue; }
            [ -n "$find" ] && for ((k = 1; k <= n; k++)); do
                i=$(((sel + k) % n))
                [ "${M_KEYS[i]:0:2}" != -- ] && [[ ${M_LABELS[i],,} == *"${find,,}"* ]] && { sel=$i; break; }
            done
            [ "${M_YESNO:-0}" = 1 ] && [ "$KEY" = n ] && sel=1
            ;;
        y) [ "${M_YESNO:-0}" = 1 ] && sel=0 ;;
        enter | right)
            [ "$KEY" = right ] && [ "$M_CHECKMODE" = 1 ] && continue
            REPLY_KEY=${M_KEYS[sel]:-}
            return 0
            ;;
        r) [ -n "$M_REFRESH" ] && { "$M_REFRESH"; menu_keep "$was"; } ;;
        q) REPLY_KEY=''; return 1 ;;
        esc | left) [ "${M_TOP:-0}" = 1 ] || { REPLY_KEY=''; return 1; } ;;
        [1-9]) # to the Nth item; Enter opens it
            k=0
            for ((i = 0; i < n; i++)); do [ "${M_KEYS[i]:0:2}" = -- ] || [ $((++k)) != "$KEY" ] || { sel=$i; break; }; done
            ;;
        esac
        while [ "${M_KEYS[sel]:0:2}" = -- ] && [ $sel -lt $((n - 1)) ]; do sel=$((sel + 1)); done
    done
}

ui_ask() { # VAR: one line at the foot of the screen
    local __v=''
    while :; do
        UI_HINT="/${__v}_   $K_EN find  esc cancel"
        ui_draw
        ui_key
        case $KEY in
        enter) printf -v "$1" %s "$__v"; return 0 ;;
        esc) return 1 ;;
        backspace) __v=${__v%?} ;;
        space) __v+=' ' ;;
        ?) __v+=$KEY ;;
        esac
    done
}

# ---- text input --------------------------------------------------------------
#
#   ui_input "Title" "Explanation" DEFAULT [secret] [VALIDATOR]
#
# The value is in REPLY; status 1 when the user went back. VALIDATOR is a
# function that gets the value and prints an error message (status 1) when it
# is not acceptable.
ui_input() {
    local title=$1 text=$2 val=${3:-} secret=${4:-} validator=${5:-} err='' shown pos off=0 fw cur c_rev='' line rule
    local -a el
    [ -n "$C_0" ] && c_rev=$'\e[7m'
    pos=${#val}
    while :; do
        if ! ui_behind; then
            ui_size
            # the field and what is wrong with it are always seen; the words above get the rest
            body_
            el=()
            [ -z "$err" ] || { wrap_ $((W - 4)) "$err"; clip_ $((UI_AVAIL - 3)) $((W - 4)); el=("${WRAP[@]}"); }
            wrap_ $((W - 2)) "$text"
            if [ "$ROWS" -lt 16 ]; then clip_ $((UI_AVAIL - 3 - ${#el[@]})) $((W - 2)); UI_BODY=("${WRAP[@]}")
            else clip_ $((UI_AVAIL - 4 - (${#el[@]} > 2 ? ${#el[@]} : 2))) $((W - 2)); UI_BODY=("${WRAP[@]}" ""); fi
            UI_TITLE=$title
            shown=${val//$'\n'/$G_NL}
            if [ "$secret" = secret ]; then printf -v shown '%*s' ${#val} ''; shown=${shown// /$G_BULLET}; fi
            fw=$((W - 9)) # characters seen at once; the cursor is always one of them
            ((pos < off)) && off=$pos
            ((pos - off >= fw)) && off=$((pos - fw + 1))
            while cur=${shown:off:pos-off} && vlen_ "$cur" && ((N >= fw)); do off=$((off + 1)); done # wide characters
            cur=${shown:pos:1}
            line="${shown:off:pos-off}${c_rev:-_}${cur:- }$C_0${shown:pos+1:fw}"
            fit_ "$line" $((W - 9))
            rule=${UI_HR:0:W-6}
            [ $off -gt 0 ] && line="$C_D$G_CUT$C_0" || line=' '
            UI_BODY+=("  $C_ACC$G_TL$rule$G_TR$C_0" "  $C_ACC$G_V$C_0$line$R $C_ACC $G_V$C_0" "  $C_ACC$G_BL$rule$G_BR$C_0")
            if [ -n "$err" ]; then UI_BODY+=("  $C_ERR$G_NO ${el[0]}$C_0"); for line in "${el[@]:1}"; do UI_BODY+=("    $C_ERR$line$C_0"); done; fi
            UI_HINT="$K_EN continue  esc back  ctrl-u clear"
            ui_draw
        fi
        ui_key
        case $KEY in
        enter)
            if [ -n "$validator" ] && ! err=$("$validator" "$val"); then continue; fi
            REPLY=$val
            return 0
            ;;
        esc) return 1 ;;
        left) ((pos > 0)) && pos=$((pos - 1)) ;;
        right) ((pos < ${#val})) && pos=$((pos + 1)) ;;
        home) pos=0 ;;
        end) pos=${#val} ;;
        backspace) ((pos > 0)) && { val=${val:0:pos-1}${val:pos}; pos=$((pos - 1)); err=''; } ;;
        delete) val=${val:0:pos}${val:pos+1} err='' ;;
        ctrl-u) val=${val:pos} pos=0 err='' ;;
        ctrl-k) val=${val:0:pos} err='' ;;
        ctrl-w) cur=${val:0:pos}; cur=${cur%"${cur##*[! ]}"}; cur=${cur%"${cur##* }"}; val=$cur${val:pos} pos=${#cur} err='' ;;
        space) val="${val:0:pos} ${val:pos}" pos=$((pos + 1)) ;;
        ?) val=${val:0:pos}$KEY${val:pos} pos=$((pos + 1)) err='' ;;
        esac
    done
}

# ui_confirm TITLE TEXT [yes|no default] [YES_LABEL] [NO_LABEL]
ui_confirm() {
    menu_reset
    menu_add yes "${4:-Yes}"
    menu_add no "${5:-No}"
    local M_YESNO=1
    ui_menu "$1" "$2" "${3:-yes}" || return 1
    [ "$REPLY_KEY" = yes ]
}

# A message is read: keys pressed before it was there do not close it, and one that is longer than the screen scrolls.
ui_msg() { # TITLE TEXT [ok|warn|err] [keep]: keep = only Enter closes it (a password, a link)
    local icon='  ' i
    case ${3:-} in ok) icon="$C_OK$G_OK$C_0 " ;; warn) icon="$C_WARN$G_WARN$C_0 " ;; err) icon="$C_ERR$G_NO$C_0 " ;; esac
    ui_size
    wrap_ $((W - 2)) "$2"
    VIEW_LINES=()
    for i in "${!WRAP[@]}"; do if [ "$i" = 0 ]; then VIEW_LINES+=("$icon${WRAP[i]}"); else VIEW_LINES+=("  ${WRAP[i]}"); fi; done
    body_
    if [ ${#VIEW_LINES[@]} -gt "$UI_AVAIL" ]; then mapfile -t VIEW_LINES <<<"$icon$2"; ui_view "$1" '' '' "${4:-}"; return 0; fi
    ui_flush
    while :; do
        UI_TITLE=$1 UI_BODY=("${VIEW_LINES[@]}") UI_HINT="press any key"
        [ "${4:-}" = keep ] && UI_HINT="$K_EN when you have it  p print to copy"
        ui_draw
        ui_key
        case ${4:-}:$KEY in *:resize) ui_msg "$@"; return 0 ;; keep:enter) return 0 ;; keep:p) mapfile -t VIEW_LINES <<<"$2"; ui_print; ui_msg "$@"; return 0 ;; keep:*) ;; *) return 0 ;; esac
    done
}

# ---- text viewer -------------------------------------------------------------
#
#   VIEW_LINES=(...); ui_view "Title" [REFRESH_FN] [SECONDS] [end]
#
# Scrolls; long lines are wrapped, "/" finds and "p" prints it all for copying.
# REFRESH_FN fills VIEW_LINES again ("r", and every SECONDS when given). "end"
# is for logs: it opens at the end and follows it until the user scrolls up.
# VIEW_KEYFN (with VIEW_HINT for the footer) gets the keys nothing else is done with; status 0 when it has filled
# VIEW_LINES anew. It may also change "title". Set both before, and empty them after.
view_rows() { # VIEW_LINES -> VR (rows on the screen), VI (each row's line)
    local i r
    VR=() VI=()
    for i in "${!VIEW_LINES[@]}"; do
        clean_ "${VIEW_LINES[i]}"
        if [ ${#R} -le "$W" ] && [ "${R//[[:ascii:]]/}" = '' ]; then VR+=("$R") VI+=("$i"); continue; fi
        wrap_ "$W" "$R" "    "
        for r in "${WRAP[@]}"; do VR+=("$r") VI+=("$i"); done
    done
}
ui_view() {
    local title=$1 refresh=${2:-} every=${3:-} top=0 avail n follow=0 find='' i was
    local -a VR VI
    [ "${4:-}" = end ] && follow=1
    ui_size
    view_rows
    ui_flush
    while :; do
        [ "$UI_RESIZED" = 1 ] && { ui_size; view_rows; }
        body_
        avail=$UI_AVAIL n=${#VR[@]}
        ((follow == 1 || top > n - avail)) && top=$((n - avail))
        ((top < 0)) && top=0
        if ! ui_behind; then
            UI_TITLE=$title UI_BODY=("${VR[@]:top:avail}")
            for i in "${!UI_BODY[@]}"; do
                vlen_ "${UI_BODY[i]}"
                [ "$N" -gt "$W" ] && { fit_ "${UI_BODY[i]}" "$W"; UI_BODY[i]=$R; }
                [ -n "$find" ] && [[ ${UI_BODY[i],,} == *"${find,,}"* ]] && UI_BODY[i]="$C_SEL${UI_BODY[i]//$'\e'\[*([0-9;])m/}$C_0"
            done
            UI_HINT="${VIEW_HINT:+$VIEW_HINT  }esc back  p print to copy"
            [ "${4:-}" = keep ] && UI_HINT="$K_EN when you have it  p print to copy"
            [ $n -gt $avail ] && UI_HINT="$K_UD scroll  / find  $UI_HINT"
            [ -n "$refresh" ] && UI_HINT+="  r refresh"
            UI_STEP="$((n > 0 ? top + 1 : 0))-$((top + ${#UI_BODY[@]}))/$n"
            ui_draw
            UI_STEP=''
        fi
        if ! ui_key "$every" || [ "$KEY" = r ] && [ -n "$refresh" ]; then
            was=${VR[top]:-}
            "$refresh"
            view_rows
            # keep the text that is being read where it is, when older lines fell off the top
            [ $follow = 0 ] && for ((i = top; i >= 0; i--)); do [ "${VR[i]:-}" = "$was" ] && { top=$i; break; }; done
            continue
        fi
        case $KEY in
        up | k) top=$((top - 1)) follow=0 ;;
        down | j) top=$((top + 1)) ;;
        pgup) top=$((top - avail)) follow=0 ;;
        pgdn | space) top=$((top + avail)) ;;
        home | g) top=0 follow=0 ;;
        end | G) top=$n ;;
        / | n)
            [ "$KEY" = / ] && { ui_ask find || continue; }
            [ -n "$find" ] && for ((i = 1; i <= n; i++)); do [[ ${VR[(top + i) % n],,} == *"${find,,}"* ]] && { top=$(((top + i) % n)) follow=0; break; }; done
            ;;
        p) ui_print ;;
        enter) return 0 ;;
        esc | q | left) [ "${4:-}" = keep ] || return 0 ;; # (keep: as in ui_msg)
        *) if [ -n "${VIEW_KEYFN:-}" ] && "$VIEW_KEYFN" "$KEY"; then view_rows; [ "${4:-}" != end ] || follow=1; fi ;;
        esac
        [ "${4:-}" = end ] && ((top >= n - avail)) && follow=1
    done
}
ui_print() { # VIEW_LINES on the plain terminal, each in one piece, to be copied
    ui_stop
    local i
    for i in "${VIEW_LINES[@]}"; do clean_ "$i"; printf '%s\n' "$R"; done >&3
    printf '\n%s' "Enter goes back to openfsdctl. " >&3
    IFS='' read -r _ <&3
    ui_start
}

# ---- steps with progress -----------------------------------------------------
#
#   steps_reset; step_add "Label" fn [args...]; steps_run "Title" ["Intro"]
#
# Runs each step in order; their output goes to RUN_LOG. Stops at the first
# step that fails and shows the end of its output. Steps run in a subshell:
# pass results back through files in $RUN. Status 3 of a step: not needed here.
#
# A step is never cut in half: on Ctrl-C, or when the terminal goes away, the
# running one is finished and the next one is not started (status 1, as when a
# step fails).
#
# S_SAID is the last thing a step that failed said, as a sentence. With S_QUIET=1 the log is not opened: the caller
# shows it (scr_do).
#
# S_AFTER (a command, set after steps_reset) runs when the steps did not get through: it puts things back, and its
# output, the last thing in the log, says what was done, what was not, and what to do now. With it, Ctrl-C, TERM and a
# lost connection let the running step finish on the command line too, and what was done is put back.
steps_reset() { S_LABELS=() S_CMDS=() S_STATE=() S_AFTER=''; }
steps_after() { # TITLE INTRO STEP
    [ -n "$S_AFTER" ] || return 0
    local pid spin=0
    echo >>"$RUN_LOG"
    (trap '' INT HUP TERM PIPE; IN_STEP=1; ui_stop() { :; }; QUIET=1; eval "$S_AFTER") >>"$RUN_LOG" 2>&1 </dev/null &
    pid=$!
    [ "${UI_ACTIVE:-0}" != 1 ] || while kill -0 "$pid" 2>/dev/null && [ "$S_STOP" != hup ]; do
        S_NOTE="putting things in order$G_ELL"
        steps_draw "$1" "$2" "$3" "$spin"
        spin=$(((spin + 1) % ${#G_SPIN[@]}))
        ui_key 0.12 || true
    done
    while kill -0 "$pid" 2>/dev/null; do wait "$pid"; done
}
step_add() {
    S_LABELS+=("$1")
    shift
    local q
    q=$(printf '%q ' "$@")
    S_CMDS+=("$q")
    S_STATE+=(todo)
}

steps_draw() { # TITLE INTRO CURRENT SPIN
    local cur=$3 i mark room from=0 last t
    UI_TITLE=$1 UI_BODY=()
    ui_size
    body_
    i=${#S_LABELS[@]}
    [ -n "$2" ] && { wrap_ "$W" "$2"; clip_ $((UI_AVAIL - 3 - (i < 3 ? i : 3))) "$W"; [ ${#WRAP[@]} = 0 ] || UI_BODY=("${WRAP[@]}" ""); }
    room=$((UI_AVAIL - 2 - ${#UI_BODY[@]}))
    [ $((cur + 2)) -gt $room ] && from=$((cur + 2 - room)) # many servers: the running one stays in sight
    for ((i = from; i < ${#S_LABELS[@]} && i < from + room; i++)); do
        t=''
        case ${S_STATE[i]} in
        ok) mark="$C_OK$G_OK$C_0" ;;
        fail) mark="$C_ERR$G_NO$C_0" ;;
        run) mark="$C_ACC${G_SPIN[$4]}$C_0" t=$((SECONDS - S_T0)) ;;
        skip) mark="$C_D-$C_0" ;;
        *) mark="$C_D$G_ODOT$C_0" ;;
        esac
        [ -n "$t" ] && if [ $t -ge 60 ]; then t="$((t / 60)) min $((t % 60)) s"; elif [ $t -ge 3 ]; then t="$t s"; else t=''; fi
        case ${S_STATE[i]} in run) UI_BODY+=("  $mark $C_B${S_LABELS[i]}$C_0  $C_D$t$C_0") ;; todo) UI_BODY+=("  $mark $C_D${S_LABELS[i]}$C_0") ;; *) UI_BODY+=("  $mark ${S_LABELS[i]}") ;; esac
    done
    if [ "$cur" -ge 0 ] && last=$(tail -c 400 "$RUN_LOG" 2>/dev/null); then
        clean_ "${last##*$'\n'}"
        fit_ "$R" $((W - 6))
        UI_BODY+=("" "    $C_D$R$C_0")
    fi
    UI_HINT=${S_NOTE:-"working$G_ELL"}
    ui_draw
}
steps_run() {
    local title=$1 intro=${2:-} i pid rc spin=0 k old last=''
    [ "${UI_ACTIVE:-0}" = 1 ] || { steps_run_plain "$@"; return; }
    local keep=${LOG_KEEP:-0}
    log_start
    LOG_KEEP=1 # until the steps are through: cut short, their log is wanted
    old=$(trap -p INT HUP TERM)
    S_STOP='' S_NOTE='' S_RUNNING=1
    trap 'S_STOP=int S_NOTE="Stops after this step: half a step would be worse. One moment."' INT
    trap 'S_STOP=hup' HUP TERM
    for ((i = 0; i < ${#S_LABELS[@]}; i++)); do
        [ -z "$S_STOP" ] || break
        S_STATE[i]=run S_T0=$SECONDS last=${S_LABELS[i]}
        printf '\n== %s\n' "${S_LABELS[i]}" >>"$RUN_LOG"
        # (a step that dies must not leave the screen to the shell: that is ours)
        (trap '' INT HUP; IN_STEP=1; ui_stop() { :; }; eval "${S_CMDS[i]}") >>"$RUN_LOG" 2>&1 </dev/null &
        pid=$!
        while kill -0 "$pid" 2>/dev/null; do
            [ "$S_STOP" = hup ] && break # nobody is there any more: the step ends, then we do
            steps_draw "$title" "$intro" "$i" "$spin"
            spin=$(((spin + 1) % ${#G_SPIN[@]}))
            ui_key 0.12 || true
        done
        while kill -0 "$pid" 2>/dev/null; do wait "$pid"; done
        wait "$pid"
        rc=$?
        case $rc in 0) S_STATE[i]=ok ;; 3) S_STATE[i]=skip ;; *) S_STATE[i]=fail; break ;; esac
    done
    if [ $i -lt ${#S_LABELS[@]} ]; then
        if [ "${S_STATE[i]}" = fail ]; then S_SAID=$(step_said); else S_SAID="Stopped before: ${S_LABELS[i]}."; fi
        steps_after "$title" "$intro" "$i"
    fi
    eval "${old:-trap - INT HUP TERM}"
    S_NOTE='' S_RUNNING=''
    # (after the last step there is nothing left to stop: that was the whole of it)
    if [ "$S_STOP" = hup ] && [ $i -lt ${#S_LABELS[@]} ]; then log "the terminal went away during: $last (it was finished; the steps after it were not started)"; exit 130; fi
    if [ $i -lt ${#S_LABELS[@]} ]; then
        if [ "${S_STATE[i]}" = fail ]; then k="${S_LABELS[i]} failed."; else k=$S_SAID; fi
        log "$k"
        [ "${S_QUIET:-0}" = 0 ] || return 1
        steps_log "$k"
        return 1
    fi
    LOG_KEEP=$keep
    steps_draw "$title" "$intro" -1 0
    return 0
}
steps_log() { # TITLE: the end of the log of the steps
    mapfile -t VIEW_LINES < <(tail -n 200 "$RUN_LOG" | log_hide)
    VIEW_LINES+=("" "Log: $RUN_LOG")
    ui_view "$C_ERR$G_NO $1$C_0" "" "" end
}
step_said() { # the last thing the last step said, as a sentence
    local l
    l=$(awk '/^== /{l=""; next} NF{l=$0} END{print l}' "$RUN_LOG" | sed -E $'s/\e\\[[0-9;]*m//g; s/^[0-9]{4}-[0-9-]+T[0-9:]+ //; s/^(error|openfsd [a-z]+): //')
    [ -n "$l" ] || return 0
    case $l in openfsd*) ;; *) l=${l^} ;; esac # its name is written small
    case $l in *[.!?]) ;; *) l+=. ;; esac
    printf '%s' "$l"
}
steps_run_plain() { # without a screen: one line for each step
    local i rc keep=${LOG_KEEP:-0} old
    log_start
    LOG_KEEP=1
    S_STOP='' old=$(trap -p INT HUP TERM PIPE)
    if [ -n "$S_AFTER" ]; then
        trap 'S_STOP=int; echo "Stopping: half a step would be worse." >&2' INT TERM
        trap 'S_STOP=hup; exec >>"$RUN_LOG" 2>&1' HUP PIPE # nobody reads what we say any more
    fi
    for ((i = 0; i < ${#S_LABELS[@]}; i++)); do
        [ -z "$S_STOP" ] || { log "stopped before: ${S_LABELS[i]}"; break; }
        printf '%s %s%s%s\n' "${C_ACC}${G_ARROW}${C_0}" "$C_B" "${S_LABELS[i]}" "$C_0" >&2
        printf '\n== %s\n' "${S_LABELS[i]}" >>"$RUN_LOG"
        # what log says goes there anyway
        ([ -z "$S_AFTER" ] || { trap '' INT HUP TERM PIPE; IN_STEP=1; }; QUIET=1; eval "${S_CMDS[i]}") >>"$RUN_LOG" 2>&1 </dev/null
        rc=$?
        case $rc in 0) S_STATE[i]=ok; continue ;; 3) S_STATE[i]=skip; continue ;; esac
        S_STATE[i]=fail
        S_SAID=$(step_said)
        log "step failed: ${S_LABELS[i]} (exit $rc)"
        printf '%s %s failed; the end of the log (%s):\n' "${C_ERR}${G_NO}${C_0}" "${S_LABELS[i]}" "$RUN_LOG" >&2
        break
    done
    if [ $i -lt ${#S_LABELS[@]} ]; then
        steps_after
        [ -z "$S_AFTER" ] || { trap - INT HUP TERM PIPE; eval "$old"; }
        tail -n 25 "$RUN_LOG" | sed 's/^/    /' >&2
        return 1
    fi
    [ -z "$S_AFTER" ] || { trap - INT HUP TERM PIPE; eval "$old"; }
    LOG_KEEP=$keep
    return 0
}

# ----------------------------------------------------------------------------
# This machine
# ----------------------------------------------------------------------------

sys_detect() {
    OS=$(uname -s)
    case $(uname -m) in
    x86_64 | amd64) ARCH=x86_64 ;;
    aarch64 | arm64) ARCH=aarch64 ;;
    *) ARCH=$(uname -m) ;;
    esac
    OS_NAME=$OS
    if [ -r /etc/os-release ]; then
        # shellcheck disable=SC1091
        OS_NAME=$(. /etc/os-release && printf '%s' "${PRETTY_NAME:-$OS}")
    fi
    HAS_SYSTEMD=0
    [ -d /run/systemd/system ] && have systemctl && HAS_SYSTEMD=1
    PKG=''
    local p
    for p in apt-get dnf yum zypper pacman apk; do
        if have $p; then PKG=$p; break; fi
    done
}

pkg_install() { # generic names: curl jq tar build ssh ufw caddy
    local names=() n
    for n in "$@"; do
        case $PKG:$n in
        apt-get:build) names+=(build-essential) ;;
        apk:build) names+=(build-base) ;;
        pacman:build | dnf:build | yum:build | zypper:build) names+=(gcc make) ;;
        apt-get:ssh) names+=(openssh-client) ;;
        dnf:ssh | yum:ssh) names+=(openssh-clients) ;;
        zypper:ssh | pacman:ssh) names+=(openssh) ;;
        apk:ssh) names+=(openssh-client) ;;
        *:curl) names+=(curl ca-certificates) ;;
        *) names+=("$n") ;;
        esac
    done
    log "installing packages: ${names[*]}"
    case $PKG in
    apt-get)
        as_root env DEBIAN_FRONTEND=noninteractive apt-get install -y -q "${names[@]}" ||
            { as_root apt-get update -q && as_root env DEBIAN_FRONTEND=noninteractive apt-get install -y -q "${names[@]}"; }
        ;;
    dnf | yum) as_root "$PKG" install -y -q "${names[@]}" ;;
    zypper) as_root zypper -n -q install "${names[@]}" ;;
    pacman) as_root pacman -S --noconfirm --needed "${names[@]}" ;;
    apk) as_root apk add -q "${names[@]}" ;;
    *) log "no package manager found: install ${names[*]} yourself"; return 1 ;;
    esac
}

ensure_tools() { # the tools this script needs on every node
    local miss=() t
    for t in curl jq tar; do have $t || miss+=("$t"); done
    have gzip || miss+=(gzip)
    [ ${#miss[@]} = 0 ] || pkg_install "${miss[@]}"
}

# The address other machines reach this one by: the source address of the
# default route (no outside service asked).
primary_ip() {
    local ip
    ip=$(ip -4 route get 1.1.1.1 2>/dev/null | sed -n 's/.* src \([0-9.]*\).*/\1/p' | head -n1)
    [ -z "$ip" ] && ip=$(hostname -I 2>/dev/null | awk '{print $1}')
    printf '%s' "$ip"
}

# This machine's public IPv4 address as the internet sees it. Asks a public
# "what is my IP" service (api.ipify.org, then icanhazip.com); set
# OPENFSD_NO_IP_LOOKUP=1 to never ask.
public_ip() {
    local ip
    if [ -z "${OPENFSD_NO_IP_LOOKUP:-}" ]; then
        ip=$(curl -4 -fsS -m 4 https://api.ipify.org 2>/dev/null || curl -4 -fsS -m 4 https://icanhazip.com 2>/dev/null)
        ip=$(trim "$ip")
        case $ip in *[!0-9.]* | "") ip= ;; esac
    fi
    [ -z "$ip" ] && ip=$(primary_ip)
    printf '%s' "$ip"
}

is_private_ip() {
    case $1 in
    10.* | 192.168.* | 127.* | 169.254.* | 172.1[6-9].* | 172.2[0-9].* | 172.3[01].* | 100.6[4-9].* | 100.[7-9][0-9].* | 100.1[01][0-9].* | 100.12[0-7].*) return 0 ;;
    esac
    return 1
}

resolve_host() { # the first IPv4 address of a name
    getent ahostsv4 "$1" 2>/dev/null | awk 'NR==1{print $1}'
}

# ----------------------------------------------------------------------------
# Releases
#
# Every release on GitHub carries, per platform, openfsd-linux-<arch>.tar.gz (a
# bundle: the static server binary, this script, the systemd unit, the legacy
# export tool, VERSION and release.json), SHA256SUMS and release.json:
#
#   {"version":"v2.1.0","min_upgrade_from":"v2.0.0","ctl_proto":1,"published":"…"}
#
# min_upgrade_from is the oldest version that may upgrade to this one directly
# (in a rolling upgrade, run beside it). An older server takes the newest
# release it can reach first, then goes on from there.
# ----------------------------------------------------------------------------

# Channels: stable takes releases (v2.1.0: tags on main); beta also release
# candidates (v2.1.0-rc.1), which CI publishes from every green push to the
# beta branch; dev also development builds (v2.1.0-dev.42,
# v2.1.0-rc.1.dev.43), from every green push to the dev branch. A development
# build sorts above the release before it and below the next release candidate
# or release.
ch_valid() { case $1 in stable | beta | dev) return 0 ;; *) return 1 ;; esac; }
ver_is_dev() { [[ $1 =~ [.-]dev\.[0-9]+$ ]]; }

# rel_ask: GitHub's list of releases in REL_JSON_CACHE; status 1 when it could not be had, with the reason in REL_ERR.
# One question serves a whole run; a console that stays open asks again after five minutes. Call it (or rel_look)
# before a $(...) that needs the list: what a subshell keeps is lost.
rel_json() { # HEADERS-FILE: the answer, then a line with the HTTP status
    curl -sSL -m 20 -D "$1" -w '\n%{http_code}' -H 'Accept: application/vnd.github+json' "$GH_API/releases?per_page=100" 2>/dev/null
}
rel_ask() {
    local h out rc code reset
    REL_ERR='' REL_KIND=''
    [ -n "${REL_JSON_CACHE:-}" ] && [ $(($(now) - ${REL_JSON_AT:-$(now)})) -lt 300 ] && return 0
    REL_JSON_CACHE='' REL_KIND=offline
    h=$(mktemp) || { REL_ERR="This server cannot write to /tmp"; return 1; }
    out=$(rel_json "$h")
    rc=$?
    reset=$(tr -d '\r' <"$h" | awk 'tolower($1) == "x-ratelimit-reset:" { r = $2 } END { print r }')
    rm -f "$h"
    code=${out##*$'\n'} out=${out%$'\n'*}
    case $rc:$code in
    0:200 | 0:000) # 000: from a file, in tests
        if jq -e 'type == "array"' >/dev/null 2>&1 <<<"$out"; then
            REL_JSON_CACHE=$out REL_JSON_AT=$(now) REL_KIND=''
            return 0
        fi
        REL_ERR="GitHub answered, but not with a list of releases. Try again later"
        ;;
    0:403 | 0:429)
        REL_KIND=limit
        REL_ERR="GitHub answers one address only so many times an hour, and this server's address has used that up. Try again $([ -n "$reset" ] && echo "after $(when "$reset")" || echo "in an hour")"
        ;;
    0:404) REL_ERR="There is no $REPO on GitHub (HTTP 404)" ;;
    0:*) REL_ERR="GitHub has a problem of its own (HTTP $code). Try again later" ;;
    6:*) REL_ERR="GitHub could not be reached: this server cannot look up names on the internet (DNS)" ;;
    *) REL_ERR="GitHub could not be reached: no connection from this server to api.github.com (curl error $rc)" ;;
    esac
    return 1
}

# rel_list [CHANNEL]: tag, time published (seconds since 1970, 0: unknown) and min_upgrade_from of each release on
# CHANNEL (default stable) with a bundle for this machine, in GitHub's order (newest first by date, not by version:
# rel_look and rel_newest sort).
rel_list() {
    local ch=${1:-stable} asset="openfsd-linux-${ARCH}.tar.gz"
    rel_ask || return 1
    jq -r --arg a "$asset" --arg ch "$ch" '
        .[] | select(.draft | not)
        | select((.prerelease | not) or $ch == "dev"
                 or ($ch == "beta" and (.tag_name | test("[.-]dev\\.[0-9]+$") | not)))
        | select([.assets[].name] | index($a))
        | [.tag_name, ((.published_at | fromdateiso8601?) // 0), (.body // "" | capture("min_upgrade_from: *(?<m>v[0-9A-Za-z.+-]+)").m // "")] | @tsv' <<<"$REL_JSON_CACHE"
}

# rel_newest [CHANNEL]: the highest version on CHANNEL, or nothing.
rel_newest() {
    local best='' tag _
    while IFS=$'\t' read -r tag _; do
        [ -n "$tag" ] || continue
        if [ -z "$best" ] || ver_lt "$best" "$tag"; then best=$tag; fi
    done < <(rel_list "${1:-stable}")
    [ -n "$best" ] && printf '%s\n' "$best"
}

# rel_look CURRENT [CHANNEL] [SOAK_HOURS]: where to go from CURRENT.
#   REL_TAG   the release to move to (published at REL_PUB), or empty
#   REL_WHY   one sentence: why there is none, or what else is out and held back; empty when there is nothing to say
#   REL_KIND  the same in a word: new, newest, ahead (of the channel), none (nothing on the channel yet), held (younger
#             than SOAK_HOURS), refused (this server went back from it), first (needs another version before it),
#             offline, limit
# Status 0: there is one; 1: nothing to move to; 2: GitHub could not be asked, so nobody knows.
# "The newest release" is said only when GitHub answered.
rel_look() {
    local cur=$1 ch=${2:-stable} soak=${3:-0} tag pub min kind bad newest='' top='' t_pub='' t_min='' t_kind=''
    REL_TAG='' REL_WHY='' REL_PUB=''
    rel_ask || { REL_WHY=$REL_ERR; return 2; }
    bad=$(conf_or BAD_VERSIONS "")
    while IFS=$'\t' read -r tag pub min; do
        [ -n "$tag" ] || continue
        if [ -z "$newest" ] || ver_lt "$newest" "$tag"; then newest=$tag; fi
        ver_lt "$cur" "$tag" || continue
        if list_has "$bad" "$tag"; then kind=refused
        elif [ -n "$min" ] && ver_is_release "$cur" && ver_lt "$cur" "$min"; then kind=first
        elif [ $(($(now) - pub)) -lt $((soak * 3600)) ]; then kind=held
        else
            if [ -z "$REL_TAG" ] || ver_lt "$REL_TAG" "$tag"; then REL_TAG=$tag REL_PUB=$pub; fi
            continue
        fi
        if [ -z "$top" ] || ver_lt "$top" "$tag"; then top=$tag t_pub=$pub t_min=$min t_kind=$kind; fi
    done < <(rel_list "$ch")
    if [ -n "$top" ] && { [ -z "$REL_TAG" ] || ver_lt "$REL_TAG" "$top"; }; then
        case $t_kind in
        refused) REL_WHY="openfsd $top is out, but this server went back from it before, so it is not offered again. To install it all the same: sudo openfsdctl update --version $top" ;;
        held) REL_WHY="openfsd $top is out since $(when "$t_pub"); automatic updates wait until it is $soak h old, $(when $((t_pub + soak * 3600)))" ;;
        first)
            if [ -n "$REL_TAG" ]; then REL_WHY="openfsd $top is out too; it can be installed after $REL_TAG"
            else REL_WHY="openfsd $top is out, but not for a server on $cur: it needs $t_min or newer first, and there is none to go to on the channel $ch"; fi
            ;;
        esac
    fi
    if [ -n "$REL_TAG" ]; then REL_KIND=new; return 0; fi
    if [ -n "$top" ]; then REL_KIND=$t_kind; return 1; fi
    if [ -z "$newest" ]; then
        REL_KIND=none REL_WHY="There is no release on the channel $ch yet for this kind of machine (linux-$ARCH)"
        [ -z "$cur" ] || REL_WHY+=": it stays on openfsd $cur until there is one"
    elif [ "$(ver_cmp "$cur" "$newest")" = 0 ]; then
        REL_KIND=newest REL_WHY="openfsd $cur is the newest release$([ "$ch" = stable ] || echo " on the channel $ch")"
    else
        REL_KIND=ahead REL_WHY="openfsd $cur is newer than every release on the channel $ch (the newest there is $newest)"
    fi
    return 1
}
rel_pick() { rel_look "$@"; [ -n "$REL_TAG" ] && printf '%s\n' "$REL_TAG"; } # REL_TAG, for a $(...)

# rel_notes TAG: what is new in a release, as plain text; nothing when it has no notes or GitHub did not answer.
# How to install it and the list of its files (release.yml puts them first) are left out.
rel_notes() {
    rel_ask || return 1
    jq -r --arg t "$1" '.[] | select(.tag_name == $t) | .body // ""' <<<"$REL_JSON_CACHE" | tr -d '\r' | sed -E '
        /^```/,/^```/d
        /^Install or update a Linux server/d
        /^The openfsd client, for pilots/d
        /^- openfsd client for /d
        /^It gets the adapters for /d
        /^min_upgrade_from:/d
        /^<!--.*-->$/d
        /^\*\*Full Changelog\*\*/d
        s/^#+ *//
        s/\[([^]]*)\]\([^)]*\)/\1/g
        s/\*\*|`//g
        s/^\* /- /
        s, by @[^ ]+ in https://[^ ]+$,,' | awk 'NF { if (gap && any) print ""; print; any = 1; gap = 0; next } { gap = 1 }'
}

# rel_fetch TAG ARCH DIR: download and check a bundle; prints its path. (ins_get_bundle runs it as root on its own: it
# may use only the functions named there.)
rel_fetch() {
    local tag=$1 dir=$3 asset="openfsd-linux-$2.tar.gz" base=$GH_DL/$1 want got f
    [ "$tag" = latest ] && base="https://github.com/$REPO/releases/latest/download"
    mkdir -p "$dir" || return 1
    for f in "$asset" SHA256SUMS; do
        fetch "$base/$f" "$dir/$f" 2>/dev/null
        case $? in
        0) ;;
        22 | 8) log "there is no openfsd $tag for this kind of machine (linux-$2) to download"; return 1 ;; # curl, wget: the address has nothing
        23 | 3) log "openfsd $tag could not be saved in $dir: is the disk full?"; return 1 ;;
        *) log "openfsd $tag could not be downloaded: no connection to github.com, or it broke off. Try again"; return 1 ;;
        esac
    done
    want=$(awk -v a="$asset" '$2 == a || $2 == "*" a {print $1}' "$dir/SHA256SUMS")
    got=$(sha256_of "$dir/$asset")
    if [ -z "$want" ] || [ "$want" != "$got" ]; then
        log "the download of openfsd $tag is damaged and was thrown away (checksum $got, expected ${want:-none}). Try again"
        rm -f "$dir/$asset"
        return 1
    fi
    printf '%s\n' "$dir/$asset"
}

# Build a bundle from source: the folder DIR, or REF of the repository when DIR is empty. Prints the bundle's path.
src_bundle() { # DIR OUT [REF]
    local src=$1 out=$2 ref=${3:-} tmp jobs ver
    tmp=$(prog_dir openfsd-build) || return 1
    if [ -n "$src" ]; then
        log "building from $src"
        (cd "$src" && tar -cf - --exclude=./build --exclude=./.git .) | (cd "$tmp" && tar -xf -) || return 1
        ver=$(cd "$src" && git describe --tags --always --dirty 2>/dev/null || echo source)
    else
        log "downloading the source of $REPO@$ref"
        fetch "https://codeload.github.com/$REPO/tar.gz/$ref" "$tmp/src.tgz" || { log "the source of openfsd ($ref) could not be downloaded from github.com"; return 1; }
        tar -xzf "$tmp/src.tgz" -C "$tmp" --strip-components=1 || return 1
        ver="source-$ref"
    fi
    # stdout is the bundle's path: everything else goes to stderr
    if ! have make || ! { have cc || have gcc; }; then pkg_install build >&2 || return 1; fi
    jobs=$(nproc 2>/dev/null || echo 2)
    (cd "$tmp" && make -j"$jobs" VERSION="$ver" openfsd && make dist VERSION="$ver" DIST_OUT="$out") >&2 || return 1
    rm -rf "$tmp"
    printf '%s\n' "$out"
}

# ----------------------------------------------------------------------------
# Installing and updating this node
# ----------------------------------------------------------------------------

installed() { [ -x "$BIN" ] && unit_is_ours "$UNIT"; }
bin_version() { "${1:-$(new_bin)}" --version 2>/dev/null | awk '{print $2}'; }
# Compatibility levels of a binary (docs/upgrades.md): "HIGHEST LOWEST". A
# release before `openfsd --compat` runs level 1 only.
bin_compat() {
    local o
    o=$("${1:-$BIN}" --compat 2>/dev/null)
    if [[ $o =~ ^[0-9]+\ [0-9]+$ ]]; then printf '%s\n' "$o"; else echo "1 1"; fi
}

# bundle_unpack BUNDLE: extract into a fresh directory and check the binary
# runs here (so a wrong architecture or C library never replaces a working
# server). Prints the directory.
bundle_unpack() {
    local b=$1 d v
    d=$(prog_dir openfsd-bundle) || return 1
    tar -xzf "$b" -C "$d" || { rm -rf "$d"; return 1; }
    # always in a folder of its own: callers remove the folder above it when they are done
    if [ ! -x "$d/openfsd/openfsd" ] || [ ! -f "$d/openfsd/install.sh" ]; then
        rm -rf "$d"
        log "$b is not an openfsd bundle"
        return 1
    fi
    d=$d/openfsd
    v=$("$d/openfsd" --version 2>/dev/null) || { log "the server in $b does not run on this machine"; return 1; }
    log "bundle: $v"
    printf '%s\n' "$d"
}

ensure_user() {
    id "$SVC_USER" >/dev/null 2>&1 && return 0
    local sh=/usr/sbin/nologin
    [ -x $sh ] || sh=/sbin/nologin
    [ -x $sh ] || sh=/bin/false
    if have useradd; then
        as_root useradd --system --user-group --home-dir "$DATA" --no-create-home --shell "$sh" "$SVC_USER"
    else
        as_root adduser -S -D -H -h "$DATA" -s "$sh" "$SVC_USER" && as_root addgroup -S "$SVC_USER" 2>/dev/null
        as_root addgroup "$SVC_USER" "$SVC_USER" 2>/dev/null || true
    fi
}

write_units() {
    local src=$1
    as_root install -d -m 0755 "$DROPIN_DIR"
    as_root install -m 0644 "$src" "$UNIT"
    printf '%s\n' "# Written by openfsdctl: a fixed service user instead of DynamicUser, so" \
        "# openfsdctl can prepare the data directory (migrations, cluster seeds)." \
        "[Service]" "DynamicUser=no" "User=$SVC_USER" "Group=$SVC_USER" |
        as_root tee "$DROPIN" >/dev/null
    printf '%s\n' "[Unit]" "Description=openfsd automatic updates (openfsdctl auto-update)" \
        "After=network-online.target" "Wants=network-online.target" "" "[Service]" "Type=oneshot" \
        "ExecStart=$CTL auto-update" "Nice=10" \
        "# an update that is cut short is finished by the next run: a shutdown need not wait for it" "TimeoutStopSec=15" |
        as_root tee "$UPD_SERVICE" >/dev/null
    printf '%s\n' "[Unit]" "Description=Check for openfsd updates" "" "[Timer]" "OnBootSec=15min" \
        "OnUnitActiveSec=1h" "RandomizedDelaySec=15min" "Persistent=true" "" "[Install]" "WantedBy=timers.target" |
        as_root tee "$UPD_TIMER" >/dev/null
    as_root systemctl daemon-reload
    # not while an older server is still in use here: both would start at boot
    if [ "${NO_ENABLE:-0}" = 1 ]; then return 0; fi
    as_root systemctl enable openfsd.service >/dev/null 2>&1
    # always on: it keeps the administrators' update notice current; it
    # installs releases only with AUTO_UPDATE=on
    as_root systemctl enable --now openfsd-update.timer >/dev/null 2>&1
}

env_file_init() {
    [ -f "$ENVF" ] && return 0
    printf '%s\n' "# openfsd server settings (environment variables, see docs/install.md and" \
        "# \`openfsd --help\`). Written by openfsdctl: change them with \`sudo openfsdctl\`" \
        "# (it restarts the server and rolls back a change the server does not accept)." |
        as_root tee "$ENVF" >/dev/null
    as_root chmod 0640 "$ENVF"
    as_root chgrp "$SVC_USER" "$ENVF" 2>/dev/null || true
}

# bundle_install BUNDLE: put a bundle's files in place. Does not start or
# restart the server. The binary it replaces is kept for `openfsdctl rollback`.
bundle_install() {
    local d v prev
    d=$(bundle_unpack "$1") || return 1
    v=$(bin_version "$d/openfsd")
    root_fn note_not_ours || return 1
    ensure_user || return 1
    as_root install -d -m 0750 "$ETC"
    as_root install -d -m 0755 "$SHARE" "$CACHE"
    if places_taken; then
        as_root rm -rf "$SHARE/staged"
        as_root install -d -m 0755 "$SHARE/staged"
        as_root install -m 0755 "$d/openfsd" "$SHARE/staged/openfsd" || return 1
        as_root install -m 0644 "$d/openfsd.service" "$SHARE/staged/openfsd.service" || return 1
        [ -f "$d/legacy-export.sh" ] && as_root install -m 0755 "$d/legacy-export.sh" "$SHARE/legacy-export.sh"
        ctl_install_file "$d/install.sh" || return 1
        env_file_init
        rm -rf "$(dirname "$d")"
        log "openfsd $v is ready; it takes its place when the older server there is stopped"
        return 0
    fi
    as_root install -d -m 0700 -o "$SVC_USER" -g "$SVC_USER" "$DATA"
    if [ -x "$BIN" ]; then
        prev=$(bin_version)
        if [ -n "$prev" ] && [ "$prev" != "$v" ]; then # (a damaged one has no version, and is no way back)
            root_fn put_file "$BIN" "$SHARE/openfsd.prev" || return 1
            printf '%s\n' "$prev" | as_root tee "$SHARE/openfsd.prev.version" >/dev/null
        fi
    fi
    as_root install -m 0755 "$d/openfsd" "$BIN.new" || return 1
    on_disk "$SHARE/openfsd.prev" "$SHARE/openfsd.prev.version" "$BIN.new"
    as_root mv -f "$BIN.new" "$BIN" || return 1
    at upd-program
    ctl_install_file "$d/install.sh" || return 1
    [ -f "$d/legacy-export.sh" ] && as_root install -m 0755 "$d/legacy-export.sh" "$SHARE/legacy-export.sh"
    [ -f "$d/release.json" ] && as_root install -m 0644 "$d/release.json" "$SHARE/release.json"
    version_note
    env_file_init
    if [ "$HAS_SYSTEMD" = 1 ]; then
        write_units "$d/openfsd.service" || return 1
    fi
    rm -rf "$(dirname "$d")"
    log "installed openfsd $v"
}

version_note() { # which version this is, for when its program is damaged (ins_newer)
    local v
    v=$(bin_version "$BIN")
    [ -z "$v" ] || printf '%s\n' "$v" | as_root tee "$SHARE/VERSION" >/dev/null
}

# Install a copy of this script as openfsdctl, unless a newer interface is
# there already.
ctl_install_file() {
    local f=$1 theirs ours
    ours=$(sed -n 's/^    CTL_PROTO=\([0-9]*\).*/\1/p' "$f" | head -n1)
    if [ -f "$CTL" ]; then
        theirs=$(sed -n 's/^    CTL_PROTO=\([0-9]*\).*/\1/p' "$CTL" | head -n1)
        if [ -n "$theirs" ] && [ -n "$ours" ] && [ "$theirs" -gt "$ours" ]; then
            log "keeping $CTL (interface $theirs, newer than $ours)"
            return 0
        fi
    fi
    as_root install -m 0755 "$f" "$CTL.new" && as_root mv -f "$CTL.new" "$CTL" || return 1
    completion_install
}

# The path of this script, when it is a file (not a pipe).
self_file() {
    local s=${BASH_SOURCE[0]:-$0}
    case $s in /dev/fd/* | /proc/self/fd/* | bash | -bash | "") return 1 ;; esac
    [ -f "$s" ] && [ -r "$s" ] && { (cd "$(dirname "$s")" && printf '%s/%s\n' "$(pwd -P)" "$(basename "$s")"); return 0; }
    return 1
}

# ----------------------------------------------------------------------------
# The server on this node
# ----------------------------------------------------------------------------

http_addr() { env_or OPENFSD_HTTP_ADDR ":8000"; }
# The ports classic FSD clients can reach from outside, one per line (none:
# only this machine). OPENFSD_FSD_LEGACY may be a list.
fsd_public_ports() {
    local a
    for a in $(env_or OPENFSD_FSD_LEGACY 127.0.0.1:6809 | tr ',' ' '); do
        case $a in off | 127.* | localhost:* | "[::1]"*) ;; *:[0-9]*) echo "${a##*:}" ;; esac
    done
    return 0
}
http_base() {
    local a host port
    a=$(http_addr)
    [ -z "$a" ] && return 1
    port=${a##*:}
    host=${a%:*}
    case $host in "" | 0.0.0.0 | "[::]" | "::") host=127.0.0.1 ;; esac
    printf 'http://%s:%s' "$host" "$port"
}

node_role() { env_or OPENFSD_ROLE all; }
cluster_dir() { env_or OPENFSD_CLUSTER_DIR "$DATA/cluster"; }
in_cluster() { [ -n "$(env_or OPENFSD_CLUSTER_ID "")" ]; }
is_witness() {
    in_cluster || return 1
    local id peers
    id=$(env_or OPENFSD_CLUSTER_NODE_ID "")
    peers=$(env_or OPENFSD_CLUSTER_PEERS "")
    case ",$peers," in *",$id@"*"/witness,"*) return 0 ;; esac
    return 1
}
v2_key_path() {
    local k
    k=$(env_or OPENFSD_V2_KEY "")
    if [ -n "$k" ]; then printf '%s' "$k"; return; fi
    if in_cluster && [ ! -f "$DATA/openfsd-v2.key" ]; then printf '%s/openfsd-v2.key' "$(cluster_dir)"; return; fi
    printf '%s/openfsd-v2.key' "$DATA"
}

readyz() { local b; b=$(http_base) || return 1; curl -s -m 3 "$b/readyz"; }

# Run `openfsd cluster ...` with this node's cluster settings.
ocluster() {
    local id node peers dir
    id=$(env_or OPENFSD_CLUSTER_ID "")
    node=$(env_or OPENFSD_CLUSTER_NODE_ID "")
    peers=$(env_or OPENFSD_CLUSTER_PEERS "")
    dir=$(cluster_dir)
    [ -n "$id" ] || { log "this node is not in a cluster"; return 1; }
    as_svc "$BIN" cluster "$@" --cluster-id "$id" --node-id "$node" --peers "$peers" --cluster-dir "$dir"
}

# srv_unit: what systemd knows about the service, in U_ACTIVE (active, inactive, failed, activating, ...), U_TRIES
# (automatic restarts since it was last started by hand), U_RESULT, U_SINCE and U_STOPPED (seconds since 1970, or empty).
srv_unit() {
    local k v
    U_ACTIVE=unknown U_TRIES=0 U_RESULT='' U_SINCE='' U_STOPPED='' U_SUB=''
    [ "$HAS_SYSTEMD" = 1 ] || return 0
    while IFS='=' read -r k v; do
        case $k in
        ActiveState) U_ACTIVE=$v ;;
        SubState) U_SUB=$v ;; # auto-restart: it ended, and is started again in a second
        NRestarts) U_TRIES=${v:-0} ;;
        Result) U_RESULT=$v ;;
        ActiveEnterTimestamp) U_SINCE=$(epoch "$v") ;;
        InactiveEnterTimestamp) U_STOPPED=$(epoch "$v") ;;
        esac
    done < <(systemctl show openfsd -p ActiveState -p SubState -p NRestarts -p Result -p ActiveEnterTimestamp -p InactiveEnterTimestamp 2>/dev/null)
}
srv_log() { # LINES: the newest lines the server and systemd wrote about it, oldest first
    local f
    f=$(env_or OPENFSD_LOG_FILE "")
    if [ "$HAS_SYSTEMD" != 1 ]; then [ -z "$f" ] || as_root tail -n "$1" "$f" 2>/dev/null; return; fi
    if [ -z "$f" ]; then as_root journalctl -u openfsd --no-pager -o cat -n "$1" 2>/dev/null; return; fi
    # with a log file, what the server says is there and what systemd says is in the journal, together with everything
    # from before there was a file: put in order by their times, or an old start looks like the last one
    { as_root tail -n "$1" "$f" 2>/dev/null | awk '/^[0-9-]+T[0-9:]+/ { t = substr($0, 1, 19) } { print t "\t" $0 }'
      as_root journalctl -u openfsd --no-pager --utc -o short-iso -n "$1" 2>/dev/null |
          awk '/^[0-9-]+T[0-9:]+[^ ]* [^ ]+ [^ ]+: / { t = substr($0, 1, 19); sub(/^[^ ]+ [^ ]+ [^ ]+: /, "") } { print t "\t" $0 }'
    } | LC_ALL=C sort -s -t "$(printf '\t')" -k1,1 | cut -f2-
}
# srv_why: why the server does not start, in one line: the last error of its last try, and who has the port it wants.
srv_why() {
    local e port proto who listen='cannot listen on [^ ]*:([0-9]+)'
    # an error from before a start that worked has nothing to do with it
    e=$(srv_log 120 | awk '/ starting$/{if(ok)p="";else if(e!="")p=e; e="";ok=0} /^Started /{ok=1} / ERROR /{sub(/^[^ ]* +ERROR +/,"");e=$0} /^openfsd: cannot /{sub(/^openfsd: /,"");e=$0} END{if(e=="" && !ok)e=p; print e}')
    if [ -z "$e" ]; then
        case ${U_RESULT:-} in
        oom-kill) e="the machine ran out of memory" ;;
        watchdog) e="it hung and was ended" ;;
        timeout) e="it took too long to start" ;;
        signal | core-dump) e="the program crashed" ;;
        *) e="it stops right after it starts" ;;
        esac
    elif [[ $e =~ $listen ]]; then
        port=${BASH_REMATCH[1]} proto=tcp
        case $e in v2:* | relay:* | cluster:*) proto=udp ;; esac
        read -r who _ <<<"$(port_holder $proto "$port")"
        if [ -n "$who" ] && [ "$who" != openfsd ]; then e="port $port is used by $who"
        elif [ "$port" -lt 1024 ]; then e+=" (ports below 1024 are for system services)"; fi
    fi
    printf '%s' "$e"
}

# A relay says in its log whether the core knows it. What counts is the last word since it was started; when the log
# does not go back that far, it has been running for a long time without losing the core.
relay_health() {
    local last
    last=$(srv_log 2000 | awk '/ starting$/{r="new"} / registered with the core/{r="ok"} / lost the core/{r="lost"} END{print r}')
    case $last in
    new) HEALTH="not registered with the core yet" ;;
    lost) HEALTH="it lost the core and tries to reach it again" ;;
    *) return 0 ;;
    esac
    return 1
}

# health: 0 when this node serves; HEALTH says why not.
health() {
    HEALTH=''
    if [ "$HAS_SYSTEMD" = 1 ] && ! systemctl is-active --quiet openfsd; then
        srv_unit
        if [ "$U_ACTIVE" = failed ] || [ "$U_SUB" = auto-restart ] || { [ "$U_ACTIVE" = activating ] && [ "$U_TRIES" -gt 0 ]; }; then HEALTH="it does not start: $(srv_why)"
        elif [ "$U_ACTIVE" = inactive ]; then HEALTH="stopped${U_STOPPED:+ since $(when "$U_STOPPED")}"
        elif [ "$U_ACTIVE" = activating ]; then HEALTH="starting"
        else HEALTH="the service is $U_ACTIVE"; fi
        return 1
    fi
    if is_witness; then
        local l
        l=$(ocluster status 2>/dev/null | jq -r '.leader // 0' 2>/dev/null)
        case $l in
        '') HEALTH="the cluster does not answer" ;;
        0) HEALTH="it reaches no core server that leads" ;;
        *) return 0 ;;
        esac
        return 1
    fi
    if [ "$(node_role)" = relay ]; then relay_health; return; fi # it has no web server to ask
    local j
    if j=$(env_get OPENFSD_HTTP_ADDR) && [ -z "$j" ]; then
        HEALTH="its website is turned off (OPENFSD_HTTP_ADDR is empty), so openfsdctl cannot see whether it is well. To turn it on for this machine only: sudo openfsdctl set http_addr=127.0.0.1:8000"
        return 1
    fi
    j=$(readyz) || {
        HEALTH="no answer on $(http_base 2>/dev/null)/readyz"
        [ -z "${NO_ROOT:-}" ] || HEALTH+=" (only root can read which address the website has: sudo openfsdctl health)"
        return 1
    }
    if [ "$(printf '%s' "$j" | jq -r '.ready' 2>/dev/null)" = true ]; then
        if [ "$(node_role)" = edge ] && [ "$(printf '%s' "$j" | jq -r '.roles.registered')" = false ]; then
            HEALTH="not registered with the core yet"
            return 1
        fi
        return 0
    fi
    HEALTH=$(printf '%s' "$j" | jq -r '(.reasons // []) | join("; ")' 2>/dev/null)
    [ -z "$HEALTH" ] && HEALTH="not ready"
    return 1
}

# srv_state: how this server is, for people. ST_KIND: ok, warn or err. ST_WORD: one or two words. ST_WHY: what is wrong,
# a sentence without a full stop, or empty.
# ST_SINCE: since when (seconds since 1970), or empty.
DISK_LOW_MB=500
srv_state() {
    local free
    ST_KIND=ok ST_WORD=running ST_WHY='' ST_SINCE='' ST_HEALTHY=0
    if ! installed; then ST_KIND=err ST_WORD="not installed"; return 0; fi
    srv_unit
    ST_SINCE=$U_SINCE
    if ! health; then
        case $U_ACTIVE in
        active) ST_KIND=warn ST_WORD="running, with a problem" ST_WHY=$HEALTH ;;
        inactive) ST_KIND=err ST_WORD=stopped ST_SINCE=$U_STOPPED ;;
        *)
            if [ "$HEALTH" = starting ]; then ST_KIND=warn ST_WORD=starting ST_SINCE=''
            else ST_KIND=err ST_WORD="does not start" ST_WHY=${HEALTH#it does not start: } ST_SINCE=''; fi
            ;;
        esac
        return 0
    fi
    ST_HEALTHY=1
    free=$(df -Pm "$DATA" 2>/dev/null | awk 'NR==2{print $4}')
    if [ -n "$free" ] && [ "$free" -lt $DISK_LOW_MB ]; then
        ST_KIND=warn ST_WORD="running, disk nearly full" ST_WHY="only $free MB are free for the database and backups in $DATA"
    fi
    return 0
}

sys_stopping() { [ "${HAS_SYSTEMD:-0}" = 1 ] && [ "$(systemctl is-system-running 2>/dev/null)" = stopping ]; }
wait_healthy() { # [SECONDS]
    local deadline=$(($(now) + ${1:-90})) i=0
    while [ "$(now)" -lt "$deadline" ]; do
        health && return 0
        i=$((i + 1))
        [ $i != 5 ] || log "waiting for openfsd, up to $(span "${1:-90}"): $HEALTH"
        if sys_stopping; then HEALTH="this machine is shutting down"; return 1; fi
        # it gave up, or stops again each time it is started: waiting does not help
        if [ "$HAS_SYSTEMD" = 1 ] && ! systemctl is-active --quiet openfsd; then
            srv_unit
            if [ "$U_ACTIVE" = failed ] || { [ "$U_ACTIVE" != active ] && [ "$U_TRIES" -ge 2 ]; }; then
                HEALTH="it does not start: $(srv_why)"
                log "openfsd does not start: ${HEALTH#*: }"
                return 1
            fi
        fi
        sleep 1
    done
    log "not healthy after ${1:-90}s: $HEALTH"
    return 1
}

svc() { # start|stop|restart
    # systemd refuses even a good start for two minutes after ten failed ones: forget those first
    if [ "$HAS_SYSTEMD" = 1 ]; then
        [ "$1" = stop ] || as_root systemctl reset-failed openfsd 2>/dev/null
        as_root systemctl "$1" openfsd
    else log "no systemd: $1 the server yourself"; return 1; fi
}

# Configuration changes are transactions: cfg_begin keeps a copy of the
# environment file, cfg_commit restarts and waits for the server to be
# healthy, and puts the copy back (and restarts again) when it is not. Without
# a copy there is no way back, so cfg_begin fails and nothing may be changed.
cfg_begin() { # [FILE]: a file of the history that is about to be put back, and stays
    as_root install -d -m 0750 "$ETC/history"
    CFG_SNAP="$ETC/history/openfsd.env.$(date +%Y%m%d-%H%M%S.%N).$$"
    if as_root test -f "$ENVF"; then root_fn put_file "$ENVF" "$CFG_SNAP"; else as_root touch "$CFG_SNAP"; fi || {
        as_root rm -f "$CFG_SNAP"
        CFG_SNAP=''
        log "nothing was changed: no copy of the settings could be kept in $ETC/history (is the disk full?)"
        return 1
    }
    # the newest 30 stay, by the time in their names: a file that was put back has the date from back then
    as_root sh -c 'ls -1 "$1"/openfsd.env.* 2>/dev/null | LC_ALL=C sort -r | tail -n +31 |
        while IFS= read -r f; do [ "$f" = "$2" ] || [ "$f" = "$3" ] || rm -f "$f"; done' sh "$ETC/history" "$CFG_SNAP" "${1:-}"
}
cfg_undo() { # the settings as cfg_begin found them. On a full disk a copy fails, but not a move
    [ -n "${CFG_SNAP:-}" ] && as_root test -f "$CFG_SNAP" || return 1
    QUIET=1 root_fn put_file "$CFG_SNAP" "$ENVF" || as_root mv -f "$CFG_SNAP" "$ENVF"
}
cfg_unwritten() { # a value could not be written: none of them counts
    cfg_undo
    log "nothing was changed: the settings could not be written (is the disk full?)"
    return 1
}
cfg_set() { KV_MODE=0640 as_root_kv set "$ENVF" "$1" "$2"; }
cfg_unset() { KV_MODE=0640 as_root_kv unset "$ENVF" "$1"; }
as_root_kv() { root_fn kv_root "${KV_MODE:-0640}" "$@"; } # set|unset FILE KEY [VALUE]: kv_* as root; a value can be a password, and root_fn makes it no argument
kv_root() { # MODE set|unset FILE KEY [VALUE]
    local KV_MODE=$1 rc
    if [ "$2" = set ]; then kv_set "$3" "$4" "$5"; else kv_unset "$3" "$4"; fi
    rc=$?
    [ "$3" = "$ENVF" ] && chgrp "$SVC_USER" "$ENVF" 2>/dev/null
    return $rc
}
cfg_commit() { held cfg_try; }
cfg_try() {
    svc restart 2>/dev/null || true # wait_healthy says what is wrong, in the server's words
    if wait_healthy "${CFG_WAIT:-120}"; then
        log "configuration applied"
        return 0
    fi
    log "the server is not healthy with the new settings ($HEALTH): putting the old ones back"
    CFG_WHY=$HEALTH
    if ! cfg_undo; then log "the old settings could not be put back: their copy in $ETC/history is gone. The server stays down until the setting is right: sudo openfsdctl set"
    else
        svc restart || true
        if wait_healthy 60; then log "nothing has changed: ${CFG_WHY#it does not start: }. The server runs with the settings it had before"; else log "still not healthy after the rollback: $HEALTH"; fi
    fi
    return 1
}

join_link() {
    local b l
    if b=$(http_base 2>/dev/null); then
        l=$(curl -s -m 3 "$b/" | sed -n 's/.*id="join-link">\([^<]*\)<.*/\1/p' | head -n1)
        l=${l//&amp;/&}
    fi
    if [ -z "$l" ] && [ "$HAS_SYSTEMD" = 1 ]; then
        l=$(as_root journalctl -u openfsd --no-pager -o cat -n 400 2>/dev/null | sed -n 's/.*v2 join link: //p' | tail -n1)
    fi
    [ -n "$l" ] && printf '%s\n' "$l"
}

v2_pubkey() { # creates the key (as the service user) when missing
    local k
    k=$(v2_key_path)
    as_root install -d -m 0700 -o "$SVC_USER" -g "$SVC_USER" "$(dirname "$k")"
    as_svc "$BIN" cluster key --cluster-key "$k"
}
cluster_pubkey() {
    as_root install -d -m 0700 -o "$SVC_USER" -g "$SVC_USER" "$(cluster_dir)"
    as_svc "$BIN" cluster key --cluster-dir "$(cluster_dir)"
}

# The administrator password the server printed on its first start.
first_admin_password() {
    as_root journalctl -u openfsd --no-pager -o cat 2>/dev/null |
        sed -n 's/.*created administrator: CID 1, password \([^ ]*\).*/\1/p' | tail -n1
}

# facts: one KEY=VALUE per line about this node, for managers and the
# console. Values are single lines. Stable: managers parse it (CTL_PROTO).
# what comes from files that only root can read: left out rather than guessed
ROOT_FACTS() { echo 'node_name|role|edge_id|region|http_base|v2_listen|v2_host|http|fsd_legacy|cluster_id|cluster_node|cluster_key|cluster_peers|cluster_members|cluster_cut|witness|v2_key|auto_update|channel|last_check|last_update|update_[a-z]*|fleet_[a-z]*'; }
cmd_facts() {
    if [ -n "${NO_ROOT:-}" ] && [ -z "${1:-}" ]; then cmd_facts all | grep -vE "^($(ROOT_FACTS))="; return; fi
    local j v active since
    printf 'ctl_proto=%s\nctl_version=%s\nctl_can=set-stdin\n' "$CTL_PROTO" "$CTL_VERSION"
    printf 'hostname=%s\nos=%s\narch=%s\nsystemd=%s\n' "$(hostname)" "$OS_NAME" "$ARCH" "$HAS_SYSTEMD"
    printf 'primary_ip=%s\n' "$(primary_ip)"
    printf 'node_name=%s\n' "$(cat "$ETC/node-name" 2>/dev/null)"
    if ! installed; then
        printf 'installed=0\n'
        return 0
    fi
    v=$(bin_version)
    printf 'installed=1\nversion=%s\ncompat=%s\n' "$v" "$(bin_compat | cut -d' ' -f1)"
    [ -f "$SHARE/openfsd.prev.version" ] && printf 'previous_version=%s\n' "$(cat "$SHARE/openfsd.prev.version")"
    active=$(systemctl is-active openfsd 2>/dev/null)
    since=$(systemctl show -p ActiveEnterTimestamp --value openfsd 2>/dev/null)
    printf 'active=%s\nsince=%s\n' "$active" "$since"
    srv_state
    printf 'state=%s\nstate_kind=%s\nproblem=%s\nsince_epoch=%s\n' "$ST_WORD" "$ST_KIND" "$ST_WHY" "$ST_SINCE"
    printf 'role=%s\nedge_id=%s\nregion=%s\n' "$(node_role)" "$(env_or OPENFSD_EDGE_ID "")" "$(env_or OPENFSD_REGION "")"
    printf 'http_base=%s\n' "$(http_base 2>/dev/null)"
    printf 'v2_listen=%s\nv2_host=%s\nhttp=%s\nfsd_legacy=%s\n' "$(env_or OPENFSD_V2_LISTEN 0.0.0.0:6810)" \
        "$(env_or OPENFSD_V2_PUBLIC_HOST "")" "$(http_addr)" "$(env_or OPENFSD_FSD_LEGACY 127.0.0.1:6809)"
    printf 'cluster_id=%s\ncluster_node=%s\nwitness=%s\n' "$(env_or OPENFSD_CLUSTER_ID "")" \
        "$(env_or OPENFSD_CLUSTER_NODE_ID "")" "$(is_witness && echo 1 || echo 0)"
    if [ $ST_HEALTHY = 1 ]; then printf 'healthy=1\n'; else printf 'healthy=0\nhealth=%s\n' "$HEALTH"; fi
    j=$(readyz 2>/dev/null)
    if [ -n "$j" ]; then
        printf '%s' "$j" | jq -r '"sessions=\(.v2.sessions // 0)", "loop_lag_ms=\(.loop_lag_ms // "")",
            "registered=\(.roles.registered // "")",
            "cluster_leader=\(.cluster.leader // "")", "cluster_role=\(.cluster.role // "")",
            "cluster_writable=\(.cluster.writable // "")",
            "cluster_level=\(.cluster.level // "")", "cluster_halted=\(.cluster.halted // "")"' 2>/dev/null
        printf 'fsd_clients=%s\n' "$(curl -s -m 3 "$(http_base)/api/v1/online" | jq '.clients | length' 2>/dev/null)"
    fi
    printf 'join_link=%s\n' "$(join_link 2>/dev/null)"
    printf 'v2_key=%s\n' "$(v2_pubkey 2>/dev/null)"
    if in_cluster; then
        printf 'cluster_key=%s\n' "$(cluster_pubkey 2>/dev/null)"
        printf 'cluster_peers=%s\n' "$(env_or OPENFSD_CLUSTER_PEERS "")" # public keys and addresses
        printf 'cluster_members=%s\n' "$(ocluster status 2>/dev/null | jq -r '[.members[] | "\(.id)=\(.addr // "")=\((.connected // false) and (.last_ack_ms // 0) < 3000)"] | join(",")' 2>/dev/null)"
    fi
    group_cut && printf 'cluster_cut=1\n'
    printf 'disk_free_mb=%s\n' "$(df -Pm "$DATA" 2>/dev/null | awk 'NR==2{print $4}')"
    printf 'mem_free_mb=%s\n' "$(awk '/MemAvailable/{print int($2/1024)}' /proc/meminfo 2>/dev/null)"
    printf 'load=%s\n' "$(cut -d' ' -f1-3 /proc/loadavg 2>/dev/null)"
    printf 'clock_synced=%s\n' "$(timedatectl show -p NTPSynchronized --value 2>/dev/null)"
    printf 'auto_update=%s\nchannel=%s\n' "$(conf_or AUTO_UPDATE on)" "$(conf_or CHANNEL stable)"
    printf 'last_check=%s\nlast_update=%s\nupdate_status=%s\n' "$(conf_or LAST_CHECK "")" \
        "$(conf_or LAST_UPDATE "")" "$(conf_or UPDATE_STATUS "")"
    printf 'update_available=%s\nupdate_kind=%s\nupdate_undone=%s\n' "$(cat "$(notice_file)" 2>/dev/null)" "$(conf_or UPDATE_KIND "")" "$(upd_undone)"
    printf 'fleet_serial=%s\nfleet_sum=%s\ncluster_high=%s\n' "$(fleet_serial)" "$(fleet_sum)" "$(fleet_high)"
}

# ----------------------------------------------------------------------------
# Firewall and HTTPS
# ----------------------------------------------------------------------------

# fw_open PORT/PROTO [FROM_IP]: open a port in ufw or firewalld, when one runs.
fw_kind() {
    if have ufw && grep -q '^Status: active' < <(as_root ufw status 2>/dev/null); then echo ufw; return; fi
    if have firewall-cmd && as_root firewall-cmd --state >/dev/null 2>&1; then echo firewalld; return; fi
    echo none
}
# fw_open PORT/PROTO [FROM_IP]: open a port in ufw or firewalld, when one runs. A port that is open already is left as
# it is: the rule may be somebody else's, and ours are taken out again by uninstall (ufw: by their comment; firewalld
# has none, so they are noted in FIREWALL_PORTS).
fw_open() {
    local pp=$1 from=${2:-} port=${1%/*} proto=${1#*/} rule
    rule="rule family=ipv4 source address=$from port port=$port protocol=$proto accept"
    case $(fw_kind) in
    ufw)
        if [ -n "$from" ]; then
            as_root ufw allow proto "$proto" from "$from" to any port "$port" comment openfsd >/dev/null
        else
            grep -qE "^ufw allow $pp( |\$)" < <(as_root ufw show added 2>/dev/null) && { log "firewall: $pp is open already"; return 0; }
            fw_note "$pp" || return 1
            as_root ufw allow "$pp" comment openfsd >/dev/null || return 1
        fi
        ;;
    firewalld)
        if [ -n "$from" ]; then
            as_root firewall-cmd -q --permanent --add-rich-rule="$rule"
        else
            as_root firewall-cmd -q --permanent --query-port="$pp" && { log "firewall: $pp is open already"; return 0; }
            fw_note "$pp" || return 1
            as_root firewall-cmd -q --permanent --add-port="$pp" || return 1
        fi
        as_root firewall-cmd -q --reload
        KV_MODE=0640 as_root_kv set "$CONF" FIREWALL_PORTS "$(list_add "$(conf_or FIREWALL_PORTS "")" "$pp${from:+@$from}")"
        ;;
    *) return 0 ;;
    esac
    log "firewall: opened $pp${from:+ from $from}"
}
# fw_note PORT/PROTO: it is about to be opened. A setup or a move that is undone closes it again (setup_back, legacy_back).
fw_note() {
    if [ -e "${RUN:-/none}/setup-open" ] || [ -e "${RUN:-/none}/old-stopped" ]; then echo "$1" >>"$RUN/fw-new" || return 1; fi
    if [ -e "${RUN:-/none}/old-stopped" ] && root_fn legacy_unfinished; then root_fn note port "$1"; fi
}
# fw_ours: the rules fw_open made, as PORT/PROTO or PORT/PROTO@FROM_IP
fw_ours() {
    case $(fw_kind) in
    ufw)
        as_root ufw show added 2>/dev/null | sed -nE "s/ comment 'openfsd'\$//; t ours; d; :ours
            s,^ufw allow ([0-9]+/(udp|tcp))\$,\1,p
            s,^ufw allow from ([^ ]+) to any port ([0-9]+) proto (udp|tcp)\$,\2/\3@\1,p"
        ;;
    firewalld) conf_or FIREWALL_PORTS "" | tr ',' '\n' ;;
    esac
}
fw_close() { # PORT/PROTO[@FROM_IP]: take out a rule of ours
    local pp=${1%@*} from='' port=${1%%/*} proto
    proto=${pp#*/}
    case $1 in *@*) from=${1#*@} ;; esac
    grep -qxF -- "$1" < <(fw_ours) || return 0
    case $(fw_kind) in
    ufw)
        if [ -n "$from" ]; then as_root ufw delete allow proto "$proto" from "$from" to any port "$port" >/dev/null 2>&1
        else as_root ufw delete allow "$pp" >/dev/null 2>&1; fi
        ;;
    firewalld)
        if [ -n "$from" ]; then as_root firewall-cmd -q --permanent --remove-rich-rule="rule family=ipv4 source address=$from port port=$port protocol=$proto accept"
        else as_root firewall-cmd -q --permanent --remove-port="$pp"; fi
        as_root firewall-cmd -q --reload
        KV_MODE=0640 as_root_kv set "$CONF" FIREWALL_PORTS "$(list_del "$(conf_or FIREWALL_PORTS "")" "$1")"
        ;;
    esac
    log "firewall: closed $1"
}

# The ports this node's settings need open.
fw_ports() {
    local v2 h f
    v2=$(env_or OPENFSD_V2_LISTEN 0.0.0.0:6810)
    [ "$v2" != off ] && [ -n "$v2" ] && echo "${v2##*:}/udp"
    h=$(http_addr)
    case $h in
    "" | 127.* | localhost:* | "[::1]"*) ;;
    *) echo "${h##*:}/tcp" ;;
    esac
    [ "$(conf_or HTTPS off)" = caddy ] && echo 80/tcp && echo 443/tcp
    for f in $(fsd_public_ports); do echo "$f/tcp"; done
}
cmd_firewall() { # opens what this server needs, and says what a firewall elsewhere has to let in
    local p
    no_args "$@"
    for p in $(fw_ports); do fw_open "$p"; done
    if [ "$(fw_kind)" = none ]; then echo "There is no firewall to change on this machine (no ufw or firewalld is running)."
    else echo "The firewall of this machine ($(fw_kind)) lets these in."; fi
    echo "A firewall elsewhere, such as your hosting company's, has to let them in too:"
    fw_ports | while read -r p; do
        case $p in
        */udp) printf '  %-9s %s\n' "$p" "the openfsd client: pilots and controllers" ;;
        80/tcp | 443/tcp) printf '  %-9s %s\n' "$p" "the website, with HTTPS" ;;
        *) if list_has "$(fsd_public_ports | paste -sd, -)" "${p%/*}"; then printf '  %-9s %s\n' "$p" "classic clients (port ${p%/*}): officially unsupported"; else printf '  %-9s %s\n' "$p" "the website"; fi ;;
        esac
    done
    if in_cluster; then printf '  %-9s %s\n' "$CLUSTER_PORT/udp" "only from the other servers of the cluster"; fi
}

# HTTPS through Caddy: certificates from Let's Encrypt, renewed by Caddy. The
# server then listens on 127.0.0.1 only and trusts Caddy's X-Forwarded-For.
caddy_install() {
    have caddy && return 0
    case $PKG in
    apt-get)
        if ! pkg_install caddy 2>/dev/null; then
            # Caddy's own repository (docs: caddyserver.com/docs/install)
            pkg_install debian-keyring debian-archive-keyring apt-transport-https gnupg || return 1
            curl -fsSL 'https://dl.cloudsmith.io/public/caddy/stable/gpg.key' |
                as_root gpg --dearmor --yes -o /usr/share/keyrings/caddy-stable-archive-keyring.gpg || return 1
            curl -fsSL 'https://dl.cloudsmith.io/public/caddy/stable/debian.deb.txt' |
                as_root tee /etc/apt/sources.list.d/caddy-stable.list >/dev/null || return 1
            as_root apt-get update -q && pkg_install caddy
        fi
        ;;
    dnf | yum)
        pkg_install caddy 2>/dev/null || { as_root dnf -y copr enable @caddy/caddy && pkg_install caddy; }
        ;;
    *) pkg_install caddy ;;
    esac
}
# caddy_setup DOMAIN PORT: Caddy serves https://DOMAIN and passes it on to the website on PORT. HTTPS_WHY: why not; then
# Caddy's files are as they were: an operator's other sites must also come up at its next start.
caddy_setup() {
    local had=1 ran=0 was f cf=$CADDY_DIR/Caddyfile
    have caddy || had=0
    caddy_install || { HTTPS_WHY="Caddy, the web server for it, could not be installed"; return 1; }
    [ $had = 1 ] || KV_MODE=0640 as_root_kv set "$CONF" CADDY ours
    ! systemctl is-active -q caddy 2>/dev/null || ran=1
    as_root install -d -m 0755 "$CADDY_DIR"
    was=$(mktemp -d "${RUN:-/tmp}/caddy.XXXXXX") || { HTTPS_WHY="there is no room for Caddy's settings"; return 1; }
    for f in "$CADDY_DIR/openfsd.caddy" "$cf" "$cf.openfsdctl-orig"; do [ ! -f "$f" ] || as_root cp -p "$f" "$was/"; done
    if caddy_site "$1" "$2"; then rm -rf "$was"; return 0; fi
    for f in "$CADDY_DIR/openfsd.caddy" "$cf" "$cf.openfsdctl-orig"; do
        if [ -f "$was/${f##*/}" ]; then root_fn put_file "$was/${f##*/}" "$f"; else as_root rm -f "$f"; fi
    done
    as_root rm -rf "$was"
    if [ $had = 0 ]; then as_root systemctl disable --now caddy >/dev/null 2>&1
    elif [ $ran = 1 ]; then as_root systemctl reload-or-restart caddy 2>/dev/null; fi
    return 1
}
caddy_site() { # DOMAIN PORT (of caddy_setup)
    local cf=$CADDY_DIR/Caddyfile site=$CADDY_DIR/openfsd.caddy out
    printf '%s\n' "# openfsd web interface (written by openfsdctl)" "$1 {" \
        "    encode gzip" "    reverse_proxy 127.0.0.1:$2" "}" | as_root tee "$site" >/dev/null
    if [ ! -f "$cf" ] || { grep -q '^:80 {' "$cf" && grep -q 'root \* /usr/share/caddy' "$cf"; }; then
        # the package's example site: replace it
        [ -f "$cf" ] && as_root cp -p "$cf" "$cf.openfsdctl-orig"
        printf '%s\n' "import $site" | as_root tee "$cf" >/dev/null
    elif ! grep -qF "import $site" "$cf"; then
        as_root cp -p "$cf" "$cf.openfsdctl-orig"
        printf '\n%s\n' "import $site" | as_root tee -a "$cf" >/dev/null
    fi
    # Caddy reads them as a user of its own; an earlier version could leave them unreadable
    as_root chmod 0644 "$site"
    [ "$(cat "$cf")" != "import $site" ] || as_root chmod 0644 "$cf"
    if ! out=$(as_root caddy validate --config "$cf" --adapter caddyfile 2>&1); then
        printf '%s\n' "$out" | tail -n 3
        out=${out##*$'\n'}
        HTTPS_WHY="Caddy does not accept the website in $cf (${out#Error: }). That file is as it was"
        return 1
    fi
    as_root systemctl reload-or-restart caddy || { HTTPS_WHY="Caddy does not start with the website in $cf (sudo journalctl -u caddy). That file is as it was"; return 1; }
    as_root systemctl enable caddy >/dev/null 2>&1
    return 0
}
# caddy_works DOMAIN [SECONDS]: Caddy here has a certificate for it, now or within that time. Getting one takes that
# the name leads to this machine and that its ports 80 and 443 are open to the internet, so this checks those too.
caddy_works() {
    local end=$(($(now) + ${2:-0}))
    while :; do
        curl -s -o /dev/null -m 5 --resolve "$1:443:127.0.0.1" "https://$1/" && return 0
        [ "$(now)" -lt "$end" ] || return 1
        sleep 1
    done
}
# Take the openfsd site out of Caddy. Status 1: there is none
caddy_remove() {
    local cf=$CADDY_DIR/Caddyfile site=$CADDY_DIR/openfsd.caddy rest
    as_root test -f "$site" || return 1
    as_root rm -f "$site"
    rest=$(as_root grep -vxF "import $site" "$cf" 2>/dev/null)
    if [ -n "${rest//[[:space:]]/}" ]; then
        printf '%s\n' "$rest" | as_root tee "$cf" >/dev/null
        as_root systemctl reload-or-restart caddy 2>/dev/null
        return 0
    fi
    # nothing else is in it: as the package had it
    if [ -f "$cf.openfsdctl-orig" ]; then as_root mv -f "$cf.openfsdctl-orig" "$cf"; else as_root rm -f "$cf"; fi
    if [ "$(conf_or CADDY "")" = ours ]; then as_root systemctl disable --now caddy 2>/dev/null; else as_root systemctl reload-or-restart caddy 2>/dev/null; fi
    return 0
}

# ----------------------------------------------------------------------------
# Older openfsd servers (v1.0 and the Go development line; v0.1-alpha)
# ----------------------------------------------------------------------------
#
# legacy_scan finds the ones on this machine: Docker or Podman containers,
# systemd services and plain programs, by the settings only they had. One
# server is usually two parts (fsd and fsdweb). What it finds is in
# LG["N|FIELD"], N from 0 to LG_N - 1:
#
#   title   for people
#   parts   one per line: "container ENGINE NAME", "unit NAME", "process PID"
#   src     sqlite, postgres, mysql or none (it kept everything in memory)
#   db      the SQLite file on this machine
#   cp      "ENGINE NAME PATH" instead, when only the container has the file
#   dsn     how it reaches PostgreSQL, or its MYSQL_* settings (one per line).
#           The password is in there: never print or log it
#   via     "ENGINE NAME": a container on the database's network
#   fsd web its listen addresses on this machine ("" none), and idle seconds
#
# legacy_look adds what is in it: accounts, ident, host, location, url.
#
# The order of a move (setup_apply): a full trial import while the old server
# runs; the ports; only then the old server stops, its data is copied once
# more, and the new one starts. If anything fails before the new server is
# healthy, or this script is interrupted, legacy_back brings the old one back
# as it was. The old server's data is only read, and nothing of it is deleted.
# What was stopped is recorded in $OLDD, so `openfsdctl legacy-rollback` can
# still do that later.
#
# Functions marked (root) run as root, through root_fn.

# Run one of this script's functions as root.
root_fn() {
    # "return" alone would, in the EXIT trap, give the status from before the trap
    if [ "$(id -u)" = 0 ]; then "$@"; return $?; fi
    local f
    run_dir
    f=$(mktemp "$RUN/fn.XXXXXX") || return 1
    { # LG has secrets: a file only this user can read, not an argument
        declare -f
        declare -p LG LG_N RUN RUN_LOG 2>/dev/null | sed 's/^declare /declare -g /'
        declare -p "${!W_@}" 2>/dev/null | sed 's/^declare /declare -g /'
        echo 'ctl_consts; sys_detect; C_0= C_B= C_D= C_ACC= C_OK= C_ERR='
        printf '%q ' "$@"
        echo
    } >"$f"
    as_root bash "$f"
    local rc=$?
    rm -f "$f"
    return $rc
}

# A program or unit under our names that is not ours: the older release's
# v0.1 program is called openfsd too, and so is many an operator's unit.
bin_is_ours() { grep -aq OPENFSD_V2_PUBLIC_HOST "$1" 2>/dev/null; }
unit_is_ours() { grep -qF 'EnvironmentFile=-/etc/openfsd/openfsd.env' "$1" 2>/dev/null; }
# Is a place the new server needs in the older one's use? Then nothing changes there until that is stopped: the new
# files wait in $SHARE/staged (bundle_install), and legacy_take_places puts them in place.
unit_taken() {
    local f=$UNIT
    if [ ! -f "$f" ] && [ "$HAS_SYSTEMD" = 1 ]; then f=$(systemctl show openfsd.service -p FragmentPath --value 2>/dev/null); fi
    [ -n "$f" ] && [ -f "$f" ] && ! unit_is_ours "$f"
}
places_taken() {
    { [ -e "$BIN" ] && ! bin_is_ours "$BIN" && ! unit_is_ours "$UNIT"; } && return 0 # (with our unit it is ours, but damaged)
    unit_taken && return 0
    as_root test -f "$DATA/openfsd.db" && { [ "$(as_root stat -c %U "$DATA")" != "$SVC_USER" ] || db_is_old "$DATA/openfsd.db"; }
}
# A database an older server wrote (this one's users table has a password_hash; the word can still be in the -wal only)
db_is_old() { as_root test -s "$1" && ! as_root grep -aqs password_hash "$1" "$1-wal"; }
# (root) What was on this machine before the first installation is not ours to remove: noted once, before anything is
# put there. No such list: installed before there was one, so nobody can tell.
note_not_ours() {
    local d l=''
    if [ -e "$NOT_OURS" ] || unit_is_ours "$UNIT" || bin_is_ours "$BIN"; then return 0; fi
    id "$SVC_USER" >/dev/null 2>&1 && l+="user $SVC_USER"$'\n'
    for d in "$DATA" "$ETC" "$SHARE"; do
        [ -n "$(ls -A "$d" 2>/dev/null)" ] && l+="folder $d"$'\n'
    done
    [ -d "$ETC" ] || install -d -m 0750 "$ETC" || return 1
    printf '%s' "$l" >"$NOT_OURS.new" && mv -f "$NOT_OURS.new" "$NOT_OURS"
}
# The new server's program: beside its place while something else has that.
new_bin() { # never an older server's program: asked for its version, that one would start
    if [ -x "$SHARE/staged/openfsd" ]; then
        printf '%s' "$SHARE/staged/openfsd"
    elif bin_is_ours "$BIN"; then
        printf '%s' "$BIN"
    else
        printf '%s' "$SHARE/none-installed"
    fi
}

# ---- finding them ----

# (root) The older servers' parts among the containers, one JSON object each.
legacy_parts_containers() {
    local eng ids
    for eng in docker podman; do
        have $eng || continue
        # podman's own "docker" command would show everything twice
        [ $eng = docker ] && grep -qi podman < <(docker --version 2>/dev/null) && continue
        ids=$($eng ps -aq 2>/dev/null)
        [ -n "$ids" ] || continue
        # shellcheck disable=SC2086
        $eng inspect $ids 2>/dev/null | jq -c --arg eng $eng '
            def base: sub("^.*/"; "");
            def hostport: (.HostIp // "") as $ip
                | (if $ip == "" or $ip == "0.0.0.0" or $ip == "::" then "" else $ip end) + ":" + (.HostPort // "");
            .[]
            | ([.Config.Env[]? | capture("^(?<key>[^=]+)=(?<value>.*)$"; "p")] | from_entries) as $e
            | ((.Config.Entrypoint // []) | if type == "string" then [.] else . end) as $ep
            | (($ep + (.Config.Cmd // []))[0] // "" ) as $prog
            | ((.Config.Image // "") + " " + (.ImageName // "")) as $img
            | (if $prog == "/usr/local/bin/openfsd" then null
               elif $e.FSD_HTTP_SERVICE_ADDRESS or ($prog | base) == "fsdweb" or ($img | test("openfsd:web-")) then "web"
               elif ($prog | base) == "fsd" or ($img | test("openfsd:fsd-"))
                    or ($e.DATABASE_SOURCE_NAME and ($e.FSD_LISTEN_ADDRS or $e.DATABASE_AUTO_MIGRATE)) then "fsd"
               elif ($prog | base) == "openfsd" and ($e.MYSQL_USER or $e.IN_MEMORY_DB or ($img | test("renorris/openfsd")))
                    then "v0.1"
               else null end) as $role
            | select($role)
            | (.HostConfig.NetworkMode // "") as $net
            | (.HostConfig.PortBindings // {}) as $pb
            | def published($port): if $net == "host" then [":" + $port]
                  else [($pb[$port + "/tcp"] // [])[] | hostport] end;
              ((.Name // "") | ltrimstr("/")) as $name
            | (.Config.Labels["com.docker.compose.project"] // .Config.Labels["io.podman.compose.project"] // "") as $proj
            | {kind: "container", id: ($eng + " " + $name), eng: $eng, name: $name, group: ($eng + "/" + $proj), role: $role,
               env: ($e | with_entries(select(.key | test("^(DATABASE_|FSD_|LISTEN_ADDR|MYSQL_|IN_MEMORY_DB|HTTP_|DOMAIN_NAME|TLS_|MOTD$|CONNECTION_TIMEOUT)")))),
               cwd: (.Config.WorkingDir // "/"), active: (.State.Running // false),
               mounts: [.Mounts[]? | {s: .Source, d: .Destination}],
               fsd: [(if $role == "v0.1" then ($e.FSD_ADDR // ":6809") else ($e.FSD_LISTEN_ADDRS // ":6809") end)
                     | split(",")[] | sub("^.*:"; "") | published(.)[]],
               web: [(if $role == "v0.1" then ($e.HTTP_ADDR // ":8080") else ($e.LISTEN_ADDR // ":8000") end)
                     | sub("^.*:"; "") | published(.)[]]}'
    done
}

# (root) The same among this machine's processes, systemd services included,
# and the services that are installed but not running now.
legacy_parts_host() {
    local p pid exe unit self seen=' ' f name envf role
    self=$(readlink /proc/self/ns/pid)
    for p in /proc/[0-9]*; do
        pid=${p#/proc/}
        # a container's processes have a PID namespace of their own
        [ "$(readlink "$p/ns/pid" 2>/dev/null)" = "$self" ] || continue
        grep -zqE '^(DATABASE_SOURCE_NAME|FSD_HTTP_SERVICE_ADDRESS|MYSQL_USER|IN_MEMORY_DB)=' "$p/environ" 2>/dev/null || continue
        exe=$(readlink "$p/exe" 2>/dev/null)
        exe=${exe% (deleted)}
        role=$(legacy_role "$exe" "$p/environ") || continue
        # a shell that started one has the same environment: only the program counts
        bin_is_ours "$p/exe" && continue
        unit=$(sed -n 's#^.*/\([^/]*\.service\).*$#\1#p' "$p/cgroup" 2>/dev/null | tail -n1)
        case $unit in user@*) unit='' ;; esac
        [ -n "$unit" ] && grep -q '/user\.slice/' "$p/cgroup" && unit='' # a user's own service: handled as a program
        seen="$seen$unit "
        jq -n -c --rawfile env "$p/environ" --arg unit "$unit" --arg pid "$pid" --arg exe "$exe" --arg role "$role" \
            --arg cwd "$(readlink "$p/cwd")" '{kind: (if $unit != "" then "unit" else "process" end),
                id: (if $unit != "" then $unit else $pid end), name: ($exe | sub("^.*/"; "")), role: $role, cwd: $cwd, active: true,
                env: ([$env | split("\u0000")[] | capture("^(?<key>[^=]+)=(?<value>.*)$"; "p")] | from_entries)}'
    done
    [ "$HAS_SYSTEMD" = 1 ] || return 0
    for f in /etc/systemd/system/*.service /usr/local/lib/systemd/system/*.service; do
        [ -f "$f" ] && ! unit_is_ours "$f" || continue
        name=$(basename "$f")
        case $seen in *" $name "*) continue ;; esac
        envf=$(mktemp "$RUN/unit.XXXXXX") || return 1
        # KEY=VALUE per line: the environment files, then Environment=, which systemd lets win the other way round
        systemctl show "$name" -p Environment --value 2>/dev/null | xargs -n1 printf '%s\n' 2>/dev/null >"$envf"
        systemctl show "$name" -p EnvironmentFiles --value 2>/dev/null | sed 's/ (ignore_errors=.*$//' | while read -r p; do
            [ -f "$p" ] && sed -E 's/^export +//; s/^([A-Z_]+)="(.*)"$/\1=\2/; s/^([A-Z_]+)='"'(.*)'"'$/\1=\2/' "$p"
        done >>"$envf"
        exe=$(systemctl show "$name" -p ExecStart --value 2>/dev/null | sed -n 's/^{ path=\([^ ;]*\).*/\1/p' | head -n1)
        tr '\n' '\0' <"$envf" >"$envf.0"
        if role=$(legacy_role "$exe" "$envf.0"); then
            jq -n -c --rawfile env "$envf" --arg unit "$name" --arg exe "$exe" --arg role "$role" \
                --arg cwd "$(systemctl show "$name" -p WorkingDirectory --value 2>/dev/null)" '{kind: "unit", id: $unit, name: ($exe | sub("^.*/"; "")),
                    role: $role, cwd: (if $cwd == "" then "/" else $cwd end), active: false,
                    env: ([$env | split("\n")[] | capture("^(?<key>[A-Z_]+)=(?<value>.*)$")] | from_entries)}'
        fi
        rm -f "$envf" "$envf.0"
    done
    return 0
}
# legacy_role PROGRAM ENVIRON(NUL-separated): fsd, web or v0.1; status 1 for anything else
legacy_role() {
    local b=${1##*/}
    has() { grep -zqE "^$1=" "$2" 2>/dev/null; }
    if has FSD_HTTP_SERVICE_ADDRESS "$2"; then
        case $b in *sh | sudo | su | env | screen | tmux* | go) return 1 ;; esac
        echo web
    elif has DATABASE_SOURCE_NAME "$2"; then
        case $b in
        *sh | sudo | su | env | screen | tmux* | go) return 1 ;;
        fsd* | openfsd*) echo fsd ;;
        *) if has FSD_LISTEN_ADDRS "$2" || has DATABASE_AUTO_MIGRATE "$2"; then echo fsd; else return 1; fi ;;
        esac
    elif has MYSQL_USER "$2" || has IN_MEMORY_DB "$2"; then
        case $b in openfsd*) echo v0.1 ;; *) return 1 ;; esac
    else
        return 1
    fi
}

# Parts (JSON, one per line) to servers: N<TAB>FIELD<TAB>VALUE lines, values as jq's @tsv writes them.
legacy_group() {
    jq -r -s '
        def abs($cwd): if startswith("/") then . else ($cwd | sub("/$"; "")) + "/" + . end
            | reduce (split("/")[] | select(. != "" and . != ".")) as $s ([]; if $s == ".." then .[:-1] else . + [$s] end)
            | "/" + join("/");
        def addrs: [.[] | select(. != "" and . != ":")] | unique | join(",");
        map((.env.DATABASE_SOURCE_NAME // "") as $dsn
            | . + (if .role == "v0.1" then (if .env.MYSQL_USER then {src: "mysql",
                       dsn: (.env | to_entries | map(select(.key | startswith("MYSQL_")) | .key + "=" + .value) | join("\n"))} else {src: "none"} end)
                   elif (.env.DATABASE_DRIVER // "sqlite") == "postgres" then {src: "postgres", dsn: $dsn}
                   elif $dsn == "" or ($dsn | startswith(":memory:")) then {src: "none"}
                   else (.cwd // "/") as $cwd | ($dsn | sub("^file:(//)?"; "") | sub("\\?.*$"; "") | abs($cwd)) as $p
                       | if .kind != "container" then {src: "sqlite", db: $p}
                         else ([.mounts[] | . as $m | select($p == $m.d or ($p | startswith($m.d + "/")))] | max_by(.d | length)) as $m
                             | if $m then {src: "sqlite", db: ($m.s + $p[($m.d | length):])} else {src: "sqlite", cp: (.id + " " + $p)} end end end)
            | if .kind == "container" then .via = .id else
                .group = "host/" + (.db // .dsn // "")
                | .fsd = (if .role == "web" then [] elif .role == "v0.1" then [.env.FSD_ADDR // ":6809"] else ((.env.FSD_LISTEN_ADDRS // ":6809") | split(",")) end)
                | .web = (if .role == "fsd" then [] elif .role == "v0.1" then [.env.HTTP_ADDR // ":8080"] else [.env.LISTEN_ADDR // ":8000"] end) end
            | if .role == "web" then .fsd = [] elif .role == "fsd" then .web = [] else . end)
        | group_by(.group) | to_entries[] | .key as $n | .value
        | ([.[] | select(.src == "sqlite" or .src == "postgres" or .src == "mysql")] | sort_by(.role)[0]) as $d
        | (if .[0].kind == "container" then (if .[0].eng == "docker" then "Docker" else "Podman" end) + " container" + (if length > 1 then "s " else " " end)
               + (map(.name) | join(" and "))
           else map(if .kind == "unit" then "the service " + (.id | sub("\\.service$"; "")) else "the program " + .name + " (process " + .id + ")" end) | join(" and ") end) as $title
        | {title: $title, parts: (map(.kind + " " + .id) | unique | join("\n")), src: ($d.src // "none"), db: ($d.db // ""), cp: ($d.cp // ""),
           dsn: ($d.dsn // ""), via: ($d.via // ""), fsd: (map(.fsd[]) | addrs), web: (map(.web[]) | addrs | split(",")[0] // ""),
           idle: (map(.env.CONNECTION_TIMEOUT_SECONDS // empty)[0] // ""), host: (map(.env.FSD_DOMAIN_NAME // .env.DOMAIN_NAME // empty)[0] // ""),
           url: (map(select(.role == "v0.1" and ((.env.TLS_ENABLED // "") | test("^(1|t|true)$"; "i"))) | .env.HTTP_DOMAIN_NAME // .env.DOMAIN_NAME // empty | "https://" + .)[0] // ""),
           tls: (map(select(.role == "v0.1" and (.env.TLS_CERT_FILE // "") != "") | .env.HTTP_DOMAIN_NAME // .env.DOMAIN_NAME // empty)[0] // ""),
           motd: (map(select(.role == "v0.1") | .env.MOTD // empty)[0] // ""),
           active: (if any(.[]; .active) then "1" else "0" end)}
        | to_entries[] | [$n, .key, .value] | @tsv'
}

legacy_scan() {
    local n k v f
    declare -gA LG=()
    LG_N=0
    run_dir
    while IFS=$'\t' read -r n k v; do
        printf -v v '%b' "$v"
        LG["$n|$k"]=$v
        LG_N=$((n + 1))
    done < <({ root_fn legacy_parts_containers; root_fn legacy_parts_host; } 2>/dev/null | legacy_group)
    # databases of servers that are gone or were started by hand
    while IFS= read -r f; do
        for ((n = 0; n < LG_N; n++)); do [ "${LG["$n|db"]}" = "$f" ] && continue 2; done
        [ "$(root_fn legacy_json "$f" 2>/dev/null | jq -r '.older' 2>/dev/null)" = true ] && legacy_add_file "$f"
    done < <(as_root sh -c 'for f in /opt/openfsd/openfsd.db /srv/openfsd/openfsd.db /root/openfsd/openfsd.db /home/*/openfsd/openfsd.db; do [ -f "$f" ] && echo "$f"; done' 2>/dev/null)
    return 0
}

# A database given by its path (or found lying about), with whoever has it open.
legacy_add_file() {
    local f=$1 n=$LG_N pids p
    LG["$n|title"]=$f LG["$n|src"]=sqlite LG["$n|db"]=$f LG["$n|active"]=0
    pids=$(root_fn legacy_file_users "$f")
    for p in $pids; do
        LG["$n|parts"]+="${LG["$n|parts"]:+$'\n'}process $p"
        LG["$n|active"]=1
    done
    LG_N=$((n + 1))
}
# (root) PIDs that have FILE open, containers' processes too
legacy_file_users() {
    local id l
    id=$(stat -Lc '%d:%i' "$1" 2>/dev/null) || return 0
    for l in /proc/[0-9]*/fd/*; do
        [ "$(stat -Lc '%d:%i' "$l" 2>/dev/null)" = "$id" ] && printf '%s\n' "$l"
    done | sed 's#^/proc/\([0-9]*\)/.*#\1#' | sort -un
}

# legacy_pick PATH|URL: the server whose database that is, as an index in REPLY. PATH may be an export
# (legacy-export.sh) too.
legacy_pick() {
    local f n
    case $1 in
    postgres://* | postgresql://*)
        n=$LG_N LG_N=$((LG_N + 1)) REPLY=$n
        LG["$n|title"]="its PostgreSQL database" LG["$n|src"]=postgres LG["$n|dsn"]=$1 LG["$n|active"]=0
        # a password in the address would stay in the shell's history: it can be left out
        if ! grep -q '^PGPASSWORD=' <<<"$(dsn_pg_env "$1")"; then
            LG["$n|pw"]=${PGPASSWORD:-}
            if [ -z "${LG["$n|pw"]}" ] && [ "${UI_ACTIVE:-0}" = 0 ] && [ -t 0 ]; then
                read -rsp "Password of that database (empty for none): " f && echo >&2
                LG["$n|pw"]=$f
            fi
        fi
        return 0
        ;;
    esac
    f=$(as_root readlink -f "$1" 2>/dev/null)
    as_root test -f "$f" || { log "no such file: $1"; return 1; }
    for ((n = 0; n < LG_N; n++)); do
        if [ "$(as_root readlink -f "${LG["$n|db"]:-/}" 2>/dev/null)" = "$f" ]; then REPLY=$n; return 0; fi
    done
    legacy_add_file "$f"
    REPLY=$((LG_N - 1))
}

# ---- reading them ----

# (root) What `openfsd migrate` says is in SOURCE, as one JSON object
legacy_json() { "$(new_bin)" migrate --dry-run --json "$1"; }

# (root) Write server N's data to a source `openfsd migrate` reads; its path is printed.
legacy_source() {
    local n=$1 out eng name path s
    case ${LG["$n|src"]} in
    sqlite)
        if [ -n "${LG["$n|db"]}" ]; then
            [ -f "${LG["$n|db"]}" ] || { log "the old server's database ${LG["$n|db"]} is not there"; return 1; }
            printf '%s\n' "${LG["$n|db"]}"
            return 0
        fi
        read -r eng name path <<<"${LG["$n|cp"]}"
        out=$(mktemp -d "$RUN/old.XXXXXX") || return 1
        $eng cp "$name:$path" "$out/openfsd.db" >/dev/null || { log "cannot copy $path out of the container $name"; return 1; }
        $eng cp "$name:$path-wal" "$out/openfsd.db-wal" >/dev/null 2>&1
        printf '%s\n' "$out/openfsd.db"
        ;;
    postgres | mysql)
        out=$(mktemp "$RUN/export.XXXXXX") || return 1
        legacy_export "$n" "$out" || return 1
        printf '%s\n' "$out"
        ;;
    *) log "this old server kept its accounts in memory only: there is nothing to bring over"; return 1 ;;
    esac
}

# legacy_look N: what is in it, into LG. Changes nothing.
legacy_look() {
    local n=$1 j k v
    [ -n "${LG["$n|accounts"]:-}" ] && return 0
    j=$(root_fn legacy_look_json "$n" 2>>"${RUN_LOG:-/dev/null}") || return 1
    while IFS=$'\t' read -r k v; do
        printf -v v '%b' "$v"
        LG["$n|$k"]=$v
    done < <(printf '%s' "$j" | jq -r '[["accounts", .accounts], ["from", .source], ["admin", (.administrators[0] // "")],
        ["ident", (.settings.FSD_SERVER_IDENT // "")], ["location", (.settings.FSD_SERVER_LOCATION // "")],
        ["url", .settings.API_SERVER_BASE_URL], ["host", .settings.FSD_SERVER_HOSTNAME]][] | select((.[1] // "") != "" or (.[0] | IN("url", "host") | not)) | @tsv')
    # what an old server came with, when nobody set it
    case ${LG["$n|host"]:-} in localhost | 127.* | myopenfsdserver.com) LG["$n|host"]='' ;; esac
    case ${LG["$n|url"]:-} in http://localhost* | http://127.* | http*://myopenfsdserver.com*) LG["$n|url"]='' ;; esac
    if [ -z "${LG["$n|host"]:-}" ] && [ -n "${LG["$n|url"]:-}" ]; then # the website's name is on this machine too
        v=${LG["$n|url"]#*://} v=${v%%/*}
        case $v in \[*) ;; *) LG["$n|host"]=${v%:*} ;; esac
    fi
    [ -n "${LG["$n|accounts"]:-}" ]
}
# (root)
legacy_look_json() {
    local s
    s=$(legacy_source "$1") || return 1
    legacy_json "$s"
}

url_decode() { # %XX to bytes
    local s=${1//\\/\\\\}
    printf '%b' "${s//%/\\x}"
}
# dsn_pg_env DSN: a Go server's PostgreSQL setting, URL or key=value form, as
# the PG* variables psql reads, one per line
dsn_pg_env() {
    local d=$1 rest q auth host port k v kv
    case $d in
    postgres://* | postgresql://*)
        rest=${d#*://}
        q=''
        case $rest in *\?*) q=${rest#*\?} rest=${rest%%\?*} ;; esac
        case $rest in */*) printf 'PGDATABASE=%s\n' "$(url_decode "${rest#*/}")"; rest=${rest%%/*} ;; esac
        case $rest in
        *@*)
            auth=${rest%@*} rest=${rest##*@}
            printf 'PGUSER=%s\n' "$(url_decode "${auth%%:*}")"
            case $auth in *:*) printf 'PGPASSWORD=%s\n' "$(url_decode "${auth#*:}")" ;; esac
            ;;
        esac
        case $rest in
        \[*\]*) host=${rest%%\]*} host=${host#\[} port=${rest##*\]} port=${port#:} ;;
        *:*) host=${rest%:*} port=${rest##*:} ;;
        *) host=$rest port='' ;;
        esac
        [ -n "$host" ] && printf 'PGHOST=%s\n' "$host"
        [ -n "$port" ] && printf 'PGPORT=%s\n' "$port"
        while [ -n "$q" ]; do
            kv=${q%%&*}
            case $q in *\&*) q=${q#*&} ;; *) q='' ;; esac
            dsn_pg_key "${kv%%=*}" "$(url_decode "${kv#*=}")"
        done
        ;;
    *=*)
        # key=value pairs; a value may be in single quotes, with \ before ' and \
        while :; do
            d=${d#"${d%%[![:space:]]*}"}
            case $d in *=*) ;; *) break ;; esac
            k=${d%%=*} d=${d#*=} v=''
            k=${k%"${k##*[![:space:]]}"}
            d=${d#"${d%%[![:space:]]*}"}
            if [ "${d:0:1}" = "'" ]; then
                d=${d:1}
                while [ -n "$d" ] && [ "${d:0:1}" != "'" ]; do
                    [ "${d:0:1}" = "\\" ] && d=${d:1}
                    v+=${d:0:1} d=${d:1}
                done
                d=${d:1}
            else
                while [ -n "$d" ]; do
                    case ${d:0:1} in [[:space:]]) break ;; \\) d=${d:1} ;; esac
                    v+=${d:0:1} d=${d:1}
                done
            fi
            dsn_pg_key "$k" "$v"
        done
        ;;
    *) return 1 ;;
    esac
}
dsn_pg_key() {
    case $1 in
    host) printf 'PGHOST=%s\n' "$2" ;;
    port) printf 'PGPORT=%s\n' "$2" ;;
    user) printf 'PGUSER=%s\n' "$2" ;;
    password) printf 'PGPASSWORD=%s\n' "$2" ;;
    dbname) printf 'PGDATABASE=%s\n' "$2" ;;
    sslmode) printf 'PGSSLMODE=%s\n' "$2" ;;
    sslrootcert) printf 'PGSSLROOTCERT=%s\n' "$2" ;;
    esac
}

# (root) legacy_export N OUT: export server N's PostgreSQL or MySQL database
# with whatever can reach it: a client on this machine, the database's own
# container, or a client in a container on its network. The password goes
# through files only root can read and the environment, never an argument.
legacy_export() {
    local d rc
    d=$(mktemp -d "$RUN/db.XXXXXX") || return 1
    legacy_export_with "$1" "$2" "$d/env" "$d/err"
    rc=$?
    rm -rf "$d"
    return $rc
}
legacy_export_with() { # N OUT ENVFILE ERRFILE
    local n=$1 out=$2 ef=$3 err=$4 src=${LG["$1|src"]} host port eng='' via='' net c img tool
    if [ "$src" = postgres ]; then
        tool=psql img=docker.io/library/postgres:17-alpine
        dsn_pg_env "${LG["$n|dsn"]}" >"$ef" || { log "cannot make out the old server's DATABASE_SOURCE_NAME (its form, not shown here)"; return 1; }
        [ -n "${LG["$n|pw"]:-}" ] && printf 'PGPASSWORD=%s\n' "${LG["$n|pw"]}" >>"$ef"
        host=$(sed -n 's/^PGHOST=//p' "$ef" | tail -n1) port=$(sed -n 's/^PGPORT=//p' "$ef" | tail -n1)
        port=${port:-5432}
    else
        tool=mysql img=docker.io/library/mysql:8.4
        my() { printf '%s\n' "${LG["$n|dsn"]}" | sed -n "s/^MYSQL_$1=//p" | tail -n1; }
        host=$(my ADDR)
        case $host in *:*) port=${host##*:} host=${host%:*} ;; *) port=3306 ;; esac
        host=${host:-127.0.0.1}
        printf 'MYSQL_PWD=%s\nMYSQL_HOST=%s\nDB_USER=%s\nDB_NAME=%s\n' "$(my PASS)" "$host" "$(my USER)" "$(my DBNAME)" >"$ef"
    fi
    read -r eng via <<<"${LG["$n|via"]}"
    if [ -n "$via" ]; then
        # the database's own container has a client that fits
        for net in $($eng inspect -f '{{range $k, $v := .NetworkSettings.Networks}}{{$k}} {{end}}' "$via" 2>/dev/null); do
            c=$($eng ps -q | xargs -r "$eng" inspect 2>/dev/null | jq -r --arg net "$net" --arg h "$host" '.[]
                | select((.Name | ltrimstr("/")) == $h or ((.NetworkSettings.Networks[$net].Aliases // []) | index($h))) | .Name | ltrimstr("/")' | head -n1)
            if [ -n "$c" ]; then
                legacy_export_run "$src" "$ef" "$out" "$err" "$port" "$eng exec -i --env-file $ef $c $tool" && return 0
                img=$($eng inspect -f '{{.Config.Image}}' "$c")
            fi
            legacy_export_run "$src" "$ef" "$out" "$err" "$port" "$eng run --rm -i --network $net --env-file $ef $img $tool" && return 0
        done
    else
        if ! have $tool; then
            # a database in a container that publishes its port here
            for eng in docker podman; do
                have $eng || continue
                case $host in localhost | 127.* | '') ;; *) continue ;; esac
                c=$($eng ps -q | xargs -r "$eng" inspect 2>/dev/null | jq -r --arg p "$port" --arg t "$tool" '.[]
                    | select(.Config.Image | test(if $t == "psql" then "postg" else "mysql|maria" end))
                    | select([.HostConfig.PortBindings[]?[]?.HostPort] | index($p)) | .Name | ltrimstr("/")' | head -n1)
                [ -n "$c" ] || continue
                grep -vE '^(PGHOST|PGPORT|MYSQL_HOST)=' "$ef" >"$ef.local"
                legacy_export_run "$src" "$ef.local" "$out" "$err" "" "$eng exec -i --env-file $ef.local $c $tool" && return 0
            done
            if [ $tool = psql ]; then pkg_install postgresql-client || pkg_install postgresql; else pkg_install default-mysql-client || pkg_install mariadb-client || pkg_install mysql; fi
        fi
        legacy_export_run "$src" "$ef" "$out" "$err" "$port" "$tool" && return 0
    fi
    log "cannot read the old server's $src database${host:+ on $host}: $(tail -n 2 "$err" | tr '\n' ' ')"
    log "is the database running? If it needs something this script cannot do: $SHARE/legacy-export.sh, then openfsdctl migrate-legacy EXPORT"
    return 1
}
# (root) legacy_export_run KIND ENVFILE OUT ERR PORT CLIENT...: status 0 with a complete export in OUT
legacy_export_run() {
    local kind=$1 ef=$2 out=$3 err=$4 port=$5 cmd=$6 script=$SHARE/legacy-export.sh
    [ -f "$script" ] || script=$SHARE/staged/legacy-export.sh
    (
        local kv host user name
        while IFS= read -r kv; do export "${kv?}"; done <"$ef"
        if [ "$kind" = postgres ]; then
            PSQL=$cmd sh "$script" postgres "${PGDATABASE:-${PGUSER:-postgres}}"
        else
            host=${MYSQL_HOST:-} user=${DB_USER:-root} name=${DB_NAME:-openfsd}
            unset MYSQL_HOST
            MYSQL=$cmd sh "$script" mysql ${host:+-h "$host"} ${port:+-P "$port"} -u "$user" "$name"
        fi
    ) >"$out" 2>"$err" </dev/null || return 1
    grep -q openfsd_export < <(head -n1 "$out")
}

# ---- ports ----

# port_holder tcp|udp PORT: who listens there, "NAME PID" (PID 0: not known), or nothing
port_holder() {
    local fl=-t l
    [ "$1" = udp ] && fl=-u
    have ss || return 0
    l=$(as_root ss -H -l -n -p $fl "sport = :$2" 2>/dev/null | head -n1)
    [ -n "$l" ] || return 0
    if [[ $l =~ \(\(\"([^\"]+)\",pid=([0-9]+) ]]; then printf '%s %s\n' "${BASH_REMATCH[1]}" "${BASH_REMATCH[2]}"; else echo "another program 0"; fi
}
# The ports the new server will listen on, "tcp 8000" lines, from the answers (W_*)
want_ports() {
    local a v=${W_V2:-$(env_or OPENFSD_V2_LISTEN 0.0.0.0:6810)}
    [ "$v" = off ] || echo "udp ${v##*:}"
    printf 'tcp %s\n' "${W_WEB##*:}"
    [ "$W_LEGACY" = 1 ] && for a in ${W_FSD//,/ }; do printf 'tcp %s\n' "${a##*:}"; done
    [ "$W_HTTPS" = caddy ] && printf 'tcp 80\ntcp 443\n'
    return 0
}
# port_taken tcp|udp PORT [N]: does another program have it? PORT_NAME and PORT_PID (0: not known) say which. This
# server itself, Caddy on its own two ports and, before it stops, the old server N do not count.
port_taken() {
    local l n=${3:-} exe
    l=$(port_holder "$1" "$2")
    PORT_NAME=${l% *} PORT_PID=${l##* }
    [ -n "$l" ] || return 1
    case $PORT_NAME:$2 in caddy:80 | caddy:443) return 1 ;; esac
    exe=$(as_root readlink "/proc/$PORT_PID/exe" 2>/dev/null)
    # "(deleted)": its file was just replaced by a newer one
    if [ "${exe% (deleted)}" = "$BIN" ] && ! legacy_owns "$n" "$PORT_PID" && [ -z "${PORTS_STRICT:-}" ]; then return 1; fi
    if [ -n "$n" ] && { legacy_owns "$n" "$PORT_PID" || legacy_publishes "$n" "$2"; }; then return 1; fi
    return 0
}
# ports_free [N]: nobody else has a port the server needs
# shellcheck disable=SC2120
ports_free() {
    local proto port bad=0
    while read -r proto port; do
        port_taken "$proto" "$port" "${1:-}" || continue
        [ -n "${PORTS_QUIET:-}" ] || log "port $port is in use by $PORT_NAME$([ "$PORT_PID" = 0 ] || echo " (process $PORT_PID)"). Stop that program, or choose another port"
        bad=1
    done < <(want_ports)
    return $bad
}
legacy_owns() { # N PID
    local p
    [ -n "$1" ] || return 1
    while IFS= read -r p; do
        case $p in
        "process $2") return 0 ;;
        "unit "*) as_root grep -q "/${p#unit }\$" "/proc/$2/cgroup" 2>/dev/null && return 0 ;;
        esac
    done <<<"${LG["$1|parts"]:-}"
    return 1
}
legacy_publishes() { # N PORT: one of its containers' ports
    local a
    [ -n "${LG["$1|via"]:-}" ] || return 1
    for a in ${LG["$1|fsd"]//,/ } ${LG["$1|web"]}; do [ "${a##*:}" = "$2" ] && return 0; done
    return 1
}

# ---- stopping one, and bringing it back ----
#
# Whatever a move changes is written down first, in $OLDD/parts, and done second. So wherever it is cut short (a full
# disk, Ctrl-C, kill -9, the power), the record says what to put back, and legacy_back can itself be cut short and run
# again. Nothing here deletes a database: one that is in the way gets another name in its own folder. That is a rename
# on one disk, so a database is always whole, at one name or at the other.
#
# A line of the record, tab-separated:
#   stamp TIME               part of the names this move gives
#   by PID START             the openfsdctl that makes it
#   before PATH              the record of an earlier move, kept there
#   ours ACTIVE ENABLED      this server, when it was installed already
#   container ENGINE NAME RUNNING RESTART-POLICY
#   unit NAME ACTIVE ENABLED
#   process DIRECTORY        its program, environment, arguments, user
#   place PATH KEPT          a unit or program of the old server's under our name; KEPT "-": there was none
#   owner PATH UID:GID MODE
#   olddb PATH KEPT          the old server's database, which was where ours goes
#   owndb PATH KEPT          the database this server had; KEPT "-": none
#   file PATH KEPT           a settings file (KEPT is a copy of it as it was); "-": there was none
#   port PORT/PROTO          opened in the firewall
#   done                     the new server runs and was checked: from here on only legacy-rollback goes back

exists() { [ -e "$1" ] || [ -L "$1" ]; }
# For the drills (tests/upgrade/installer.sh): a program that runs between two steps, and may fail or kill us there.
at() { [ -z "${OPENFSD_TEST_AT:-}" ] || "$OPENFSD_TEST_AT" "$1"; }
rec() { awk -F'\t' -v k="$1" '$1 == k { print $2; exit }' "${2:-$OLDD/parts}" 2>/dev/null; } # KEY [FILE]: its first field
proc_start() { sed 's/.*) //' "/proc/$1/stat" 2>/dev/null | cut -d' ' -f20; }

# (root) note KIND FIELD...: a line in the record, on the disk before what it describes is done
note() {
    local l=$1 f
    shift
    for f in "$@"; do
        case $f in *$'\t'* | *$'\n'*) log "cannot handle a name with a tab or a line break: $f"; return 1 ;; esac
        l+=$'\t'$f
    done
    if { cat "$OLDD/parts" && printf '%s\n' "$l"; } >"$OLDD/parts.new" && sync "$OLDD/parts.new" &&
        [ "$(tail -n 1 "$OLDD/parts.new")" = "$l" ] && mv -f "$OLDD/parts.new" "$OLDD/parts" && sync "$OLDD"; then
        return 0
    fi
    rm -f "$OLDD/parts.new"
    log "cannot write to $OLDD (is the disk full?)"
    return 1
}
legacy_unfinished() { [ -f "$OLDD/parts" ] && ! grep -qx 'done' "$OLDD/parts"; }

# (root) db_aside DB KEPT: a database gets another name in its folder, its -wal and -shm before the file itself. So as
# long as the file is at DB, a -wal at either name is its own; once it is at KEPT, all of it is.
db_aside() {
    local s
    for s in -wal -shm ''; do
        at "aside${s:--db}" || return 1
        exists "$1$s" || continue
        if exists "$2$s"; then log "$2$s is there already: not touching it"; return 1; fi
        mv "$1$s" "$2$s" || return 1
    done
}
# (root) db_putback DB KEPT NEW: the way back, also from half of db_aside or half of itself. What is at DB when the old
# file is at KEPT is another database: it goes to NEW, with its -wal, which must not stay beside the old one.
db_putback() {
    local s
    if exists "$2"; then
        db_aside "$1" "$3" || return 1
        at put-db || return 1
        mv "$2" "$1" || return 1
    fi
    for s in -wal -shm; do
        at "put$s" || return 1
        exists "$2$s" || continue
        if exists "$1$s"; then log "both $1$s and $2$s are there: not touching them"; return 1; fi
        mv "$2$s" "$1$s" || return 1
    done
}
# Without such a record, one database takes the place of another so that at DB there is a whole one at every moment. After a
# power cut the server starts with the machine, before anything of ours, and would begin an empty one in an empty place.
#
# (root) db_replace DB FILE KEPT: a copy of FILE becomes the database; the one that was there is at KEPT
db_replace() {
    if ! db_ready "$2" "$1.restore"; then
        log "cannot copy $2 to $1.restore (is the disk full?); the database is as it was"
        return 1
    fi
    if db_swap "$1" "$1.restore" "$3"; then return 0; fi
    rm -f "$1.restore"
    log "cannot put $2 in the place of $1 (is the disk full?); the database is as it was"
    return 1
}
# (root) db_swap DB NEW KEPT: NEW, a file beside it, becomes the database; the one that was there is at KEPT
db_swap() {
    local s how="ln"
    db_twins "$1"
    if exists "$3" || exists "$3-wal"; then log "$3 is there already: not touching it"; return 1; fi
    db_fold "$1" || how="cp" # it is damaged, or there is no room: it keeps its -wal
    for s in '' -wal; do
        ! exists "$1$s" || db_second $how "$1$s" "$3$s" || { rm -f "$3" "$3-wal"; return 1; }
    done
    db_fold "$2"
    on_disk "${1%/*}"
    at db-swap || return 1
    rm -f "$1-wal" "$1-shm" # KEPT has all of it
    mv -f "$2" "$1" || { db_twins "$1"; return 1; }
    [ ! -e "$2-wal" ] || mv -f "$2-wal" "$1-wal" || return 1
    on_disk "${1%/*}"
}
db_second() { # (root) ln|cp FROM TO: a second name, which needs no room, or a copy: this one, or else the other
    if [ "$1" = ln ] && ln "$2" "$3" 2>/dev/null; then return 0; fi
    if cp -p "$2" "$3" && cmp -s "$2" "$3"; then on_disk "$3"; return 0; fi
    rm -f "$3"
    [ "$1" = cp ] && ln "$2" "$3"
}
# (root) db_fold DB: what is only in its -wal, after a crash, goes into the file. The copy has the same pages: the -wal
# changes nothing in it while it is still there
db_fold() {
    if [ -s "$1-wal" ]; then db_ready "$1" "$1.whole" 2>/dev/null && mv -f "$1.whole" "$1" && on_disk "${1%/*}" || return 1; fi
    rm -f "$1-wal" "$1-shm" "$1.whole"*
}
db_twins() { # (root) DB: a swap that was cut short before NEW came leaves the database a second name
    local f
    for f in "$1".from-* "$1".before-* "$1".unused.*; do [ ! "$f" -ef "$1" ] || rm -f "$f" "$f-wal"; done
}
db_ready() { # (root) FROM TO: a copy that can become the database: in one file, the server's, and on the disk
    rm -f "$2"
    if db_copy "$1" "$2" && chown "$SVC_USER:$SVC_USER" "$2" && chmod 0600 "$2"; then on_disk "$2"; return 0; fi
    rm -f "$2"
    return 1
}
db_copy() { # FROM TO: a database kept aside after a crash has its last changes in a -wal beside it
    # (not cp -p: a USB disk or a network folder may know no owners. The caller sets those it needs)
    if [ -s "$1-wal" ]; then "$BIN" backup --db "$1" "$2" >/dev/null; else (umask 077; cp "$1" "$2") && cmp -s "$1" "$2"; fi
}
# (root) put_file FROM TO: replace a file whole or not at all
put_file() {
    if cp -p "$1" "$2.new" && cmp -s "$1" "$2.new" && mv -f "$2.new" "$2"; then return 0; fi
    rm -f "$2.new"
    log "cannot write $2 (is the disk full?)"
    return 1
}
# (root) keep_files FILE...: during a move, a copy of each settings file as it is, before we change it
keep_files() {
    local f kept
    legacy_unfinished || return 0
    for f in "$@"; do
        grep -qF $'file\t'"$f"$'\t' "$OLDD/parts" && continue
        kept=-
        if [ -f "$f" ]; then
            kept=$OLDD/was.$(basename "$f")
            put_file "$f" "$kept" && sync "$kept" || return 1
        fi
        note file "$f" "$kept" || return 1
    done
}

# (root) legacy_record N: start the record, with every part of old server N (none: "") as it is now. Changes nothing.
legacy_record() {
    local n=$1 kind a b d s new=$OLDD.new stamp prev=''
    stamp=$(date +%Y%m%d-%H%M%S)
    [ -d "$ETC" ] || install -d -m 0750 "$ETC" || return 1
    rm -rf "$new" # half a record: that run had not changed anything yet
    install -d -m 0700 "$new" || return 1
    printf '%s\n' "${LG["$n|title"]:-}" >"$new/title" && printf '%s\n' "${LG["$n|fsd"]:-}" >"$new/fsd" || return 1
    printf 'stamp\t%s\nby\t%s\t%s\n' "$stamp" "${W_MOVER:-$$}" "$(proc_start "${W_MOVER:-$$}")" >"$new/parts" || return 1
    if [ "$HAS_SYSTEMD" = 1 ] && unit_is_ours "$UNIT"; then
        printf 'ours\t%s\t%s\n' "$(systemctl is-active openfsd.service)" "$(systemctl is-enabled openfsd.service 2>/dev/null)" >>"$new/parts" || return 1
    fi
    while read -r kind a b; do
        case $kind in
        container)
            s=$($a inspect -f '{{.State.Running}}{{"\t"}}{{.HostConfig.RestartPolicy.Name}}' "$b") || return 1
            printf 'container\t%s\t%s\t%s\n' "$a" "$b" "$s" || return 1
            ;;
        unit)
            printf 'unit\t%s\t%s\t%s\n' "$a" "$(systemctl is-active "$a")" "$(systemctl is-enabled "$a" 2>/dev/null)" || return 1 ;;
        process)
            d=$new/process-$a
            install -d -m 0700 "$d"
            cat "/proc/$a/environ" >"$d/environ" && cat "/proc/$a/cmdline" >"$d/cmdline" && readlink "/proc/$a/cwd" >"$d/cwd" &&
                awk '/^Uid:/{u=$2} /^Gid:/{g=$2} END{print u, g}' "/proc/$a/status" >"$d/ids" && cp "/proc/$a/exe" "$d/exe" &&
                readlink "/proc/$a/exe" >"$d/path" || { log "cannot see enough of process $a to start it again later: not stopping it"; return 1; }
            printf 'process\t%s\n' "$OLDD/process-$a" || return 1
            ;;
        esac
    done <<<"${LG["$n|parts"]:-}" >>"$new/parts" || return 1
    if exists "$OLDD"; then
        prev=$OLDD.$stamp
        printf 'before\t%s\n' "$prev" >>"$new/parts" || return 1
    fi
    find "$new" -exec sync {} + && : >"$RUN/old-stopped" || return 1 # from here on a failure puts everything back
    if [ -n "$prev" ]; then mv "$OLDD" "$prev" || return 1; fi
    at record || return 1
    mv "$new" "$OLDD" && sync "$ETC"
}

# (root) legacy_stop N: stop old server N, and this one if it runs
legacy_stop() {
    local n=$1 kind a b i
    legacy_record "$n" || { log "nothing was stopped"; return 1; }
    at recorded || return 1
    if grep -q $'^ours\t' "$OLDD/parts"; then systemctl stop openfsd.service || return 1; fi
    while read -r kind a b; do
        case $kind in
        container) $a stop "$b" >/dev/null || return 1; log "stopped the container $b" ;;
        unit) systemctl stop "$a" || return 1; log "stopped the service $a" ;;
        process)
            kill "$a" 2>/dev/null
            for ((i = 0; i < 100; i++)); do kill -0 "$a" 2>/dev/null || break; sleep 0.1; done
            kill -0 "$a" 2>/dev/null && kill -9 "$a"
            log "stopped the program $(cat "$OLDD/process-$a/path") (process $a)"
            ;;
        esac
    done <<<"${LG["$n|parts"]:-}"
    # gone for good, or does something start it again?
    for ((i = 0; i < 20; i++)); do
        PORTS_STRICT=1 PORTS_QUIET=1 ports_free && break
        sleep 0.5
    done
    sleep 1
    PORTS_STRICT=1 ports_free || {
        log "something started the old server again, or took its port. Stop what starts it (a supervisor, a script with a loop), then try again"
        return 1
    }
    at stopped || return 1
    legacy_take_places
}

# (root) Put the new server's files where the old one had its own under the same names.
legacy_take_places() {
    local st=$SHARE/staged
    [ -d "$st" ] || return 0
    legacy_unfinished || legacy_record "" || return 1
    place() { # PATH: an old server's file, out of our way
        local kept=-
        if exists "$1"; then kept=$1.old-server.$(rec stamp); fi
        note place "$1" "$kept" || return 1
        at "place-${1##*/}" || return 1
        [ "$kept" = - ] || mv "$1" "$kept"
    }
    if unit_taken; then
        grep -q $'^unit\topenfsd.service\t' "$OLDD/parts" ||
            note unit openfsd.service inactive "$(systemctl is-enabled openfsd.service 2>/dev/null)" || return 1
        systemctl disable openfsd.service >/dev/null 2>&1
        place "$UNIT" && place "$DROPIN_DIR" || return 1
    fi
    if [ -e "$BIN" ] && ! bin_is_ours "$BIN"; then place "$BIN" || return 1; fi
    at placed || return 1
    install -m 0755 "$st/openfsd" "$BIN.new" && mv -f "$BIN.new" "$BIN" || return 1
    if [ "$HAS_SYSTEMD" = 1 ]; then NO_ENABLE=1 write_units "$st/openfsd.service" || return 1; fi
    at units || return 1
    if [ -d "$DATA" ]; then
        note owner "$DATA" "$(stat -c %u:%g "$DATA")" "$(stat -c %a "$DATA")" || return 1
    fi
    install -d -m 0700 -o "$SVC_USER" -g "$SVC_USER" "$DATA" || return 1
    at owner || return 1
    rm -rf "$st"
}

# (root) What we put at PATH goes. Only files that are ours are removed; anything else there stays, or gets another
# name when the old server's file is waiting for the place (KEPT).
ours_away() { # PATH KEPT STAMP
    exists "$1" || return 0
    case $1 in
    "$BIN") if bin_is_ours "$1"; then rm -f "$1"; return $?; fi ;;
    "$UNIT") if unit_is_ours "$1"; then rm -f "$1"; return $?; fi ;;
    "$DROPIN_DIR") rm -f "$DROPIN" "$DROPIN_DIR/20-low-ports.conf"; rmdir "$1" 2>/dev/null && return 0 ;;
    esac
    [ "$2" = - ] || mv "$1" "$1.new-server.$3"
}

# (root) legacy_back: the old server as it was, from whatever point of a move. After a finished move the new server's
# database and settings stay; before that they were this move's, and everything is put back.
legacy_back() {
    local r=$OLDD/parts kind a b c d i ok=1 undo=1 up=1 stamp line prev
    [ -f "$r" ] || { log "no older server was replaced on this machine, or it is back already"; return 1; }
    trap '' INT TERM HUP PIPE # not to be cut short in turn
    grep -qx 'done' "$r" && undo=0
    stamp=$(rec stamp) prev=$(rec before)
    line='everything as it was'
    grep -qE $'^(container|unit|process)\t' "$r" && line=$(cat "$OLDD/title" 2>/dev/null)
    log "bringing back $line"
    if [ "$HAS_SYSTEMD" = 1 ]; then
        if unit_is_ours "$UNIT"; then
            systemctl stop openfsd.service || { log "the new server does not stop"; return 1; }
            systemctl disable openfsd.service >/dev/null 2>&1
            systemctl reset-failed openfsd.service >/dev/null 2>&1
        fi
        systemctl disable --now openfsd-update.timer >/dev/null 2>&1
    fi
    at back-stopped || return 1
    # while the settings still say which rules are ours
    [ $undo = 0 ] || while IFS=$'\t' read -r kind a _; do [ "$kind" != port ] || fw_close "$a"; done <"$r"
    # databases and settings first: nothing may start without them
    while IFS=$'\t' read -r kind a b c; do
        case $kind in
        olddb) # both servers' databases had the same place
            db_putback "$a" "$b" "$a.new-server.$stamp" || ok=0
            exists "$a.new-server.$stamp" && log "the new server's database is kept: $a.new-server.$stamp"
            ;;
        owndb)
            [ $undo = 1 ] || continue
            if [ "$b" = - ]; then db_aside "$a" "$a.new-server.$stamp" || ok=0; else db_putback "$a" "$b" "$a.new-server.$stamp" || ok=0; fi
            exists "$a.new-server.$stamp" && log "the database this move made is kept: $a.new-server.$stamp"
            ;;
        file)
            [ $undo = 1 ] || continue
            if [ "$b" = - ]; then rm -f "$a"; else put_file "$b" "$a" || ok=0; fi
            ;;
        owner) chown "$b" "$a" && chmod "$c" "$a" || ok=0 ;;
        esac
    done <"$r"
    if [ $ok = 0 ]; then
        log "not everything could be put back, so nothing was started. Free some space or see $r, then: openfsdctl legacy-rollback"
        return 1
    fi
    at back-files || return 1
    if grep -q $'^place\t' "$r"; then
        # the new server's files make room again, and wait where setup finds them
        install -d -m 0755 "$SHARE/staged"
        if { bin_is_ours "$BIN" && ! put_file "$BIN" "$SHARE/staged/openfsd"; } ||
            { unit_is_ours "$UNIT" && ! put_file "$UNIT" "$SHARE/staged/openfsd.service"; }; then
            rm -rf "$SHARE/staged" # half of it is of no use
            log "there was no room to keep the new server's program: to try it again, install openfsd again"
        fi
        while IFS=$'\t' read -r kind a b _; do
            [ "$kind" = place ] || continue
            at "back-${a##*/}" || return 1
            if [ "$b" = - ]; then
                ours_away "$a" - "$stamp" || ok=0
            elif exists "$b"; then
                ours_away "$a" "$b" "$stamp" && mv "$b" "$a" || ok=0
            fi
        done <"$r"
    fi
    [ "$HAS_SYSTEMD" = 1 ] && systemctl daemon-reload
    at back-start || return 1
    while IFS=$'\t' read -r kind a b c d; do
        case $kind in
        container)
            $a update --restart="${d:-no}" "$b" >/dev/null 2>&1
            [ "$c" = true ] && { (apart $a start "$b") >/dev/null || ok=0; }
            ;;
        unit)
            case $c in enabled*) systemctl enable "$a" >/dev/null 2>&1 ;; esac
            case $b in active | activating | reloading) systemctl start "$a" || ok=0 ;; esac
            ;;
        process) legacy_process_start "$a" || ok=0 ;;
        ours)
            [ $undo = 1 ] || continue
            case $b in enabled*) systemctl enable openfsd.service openfsd-update.timer >/dev/null 2>&1; systemctl start openfsd-update.timer ;; esac
            case $a in active | activating | reloading) systemctl start openfsd.service && wait_healthy 60 || up=0 ;; esac
            ;;
        esac
    done <"$r"
    at back-started || return 1
    [ $ok = 1 ] || { log "not everything could be started again (see above); to try once more: openfsdctl legacy-rollback"; return 1; }
    # it answers again
    line=$(cat "$OLDD/fsd" 2>/dev/null)
    line=${line%%,*}
    if [ -n "$line" ] && grep -qE $'^(container\t.*\ttrue(\t|$)|unit\t[^\t]*\tactive|process)' "$r"; then
        for ((i = 0; i < 60; i++)); do fsd_answers "$line" && break; sleep 0.5; done
        if fsd_answers "$line"; then
            log "the old server runs again, with its own data as it was"
        else
            log "the old server has its data and was started, but does not answer on $line yet: look at its own log"
            up=0
        fi
    elif [ $up = 1 ]; then
        log "everything is as it was before"
    else
        log "everything is in its place again, but the server does not run: ${HEALTH:-it does not start} (is the disk full?). When that is fixed: sudo openfsdctl start"
    fi
    sync # what was put back, on every disk, before the record of it is closed
    mv "$r" "$OLDD/parts.done" && sync "$OLDD" || return 1
    # an earlier move is again the last one
    if [ $undo = 1 ] && [ -n "$prev" ] && exists "$prev"; then mv "$OLDD" "$OLDD.undone.$stamp" && mv "$prev" "$OLDD"; fi
    [ $up = 1 ]
}
# (root) Before anything new: a move that was killed, or that the power cut short, is taken back.
legacy_settle() {
    local pid start prev
    if ! exists "$OLDD"; then # cut short between the two renames of legacy_record
        prev=$(rec before "$OLDD.new/parts")
        if [ -n "$prev" ] && exists "$prev"; then mv "$prev" "$OLDD" || return 1; fi
    fi
    legacy_unfinished || return 0
    IFS=$'\t' read -r _ pid start < <(grep $'^by\t' "$OLDD/parts")
    if [ "${pid:-0}" != "${W_MOVER:-$$}" ] && [ -n "$start" ] && [ "$(proc_start "$pid")" = "$start" ]; then
        log "another openfsdctl (process $pid) is moving this machine's server right now"
        return 1
    fi
    log "an earlier move was cut short: putting everything back first"
    legacy_back
}
# fsd_answers ADDR: an FSD server greets there
fsd_answers() {
    local h=${1%:*} l
    h=${h#\[} h=${h%\]}
    case $h in '' | 0.0.0.0 | ::) h=127.0.0.1 ;; esac
    l=$(timeout 3 bash -c 'exec 3<>"/dev/tcp/$0/$1" && head -c 3 <&3' "$h" "${1##*:}" 2>/dev/null)
    [ "$l" = '$DI' ]
}
# (root) Start a program legacy_stop ended: same user, folder, arguments and environment.
legacy_process_start() {
    local d=$1 path uid gid cwd p log=/var/log/openfsd-old-server.log
    path=$(cat "$d/path") cwd=$(cat "$d/cwd")
    for p in /proc/[0-9]*; do # by an earlier try to bring it back
        [ "$(readlink "$p/cwd" 2>/dev/null)" = "$cwd" ] && cmp -s "$p/cmdline" "$d/cmdline" && return 0
    done
    [ -x "$path" ] || path=$d/exe
    [ "$path" = "$d/exe" ] && chmod 0755 "$d/exe" # its original is gone ("go run"): the copy runs
    if [ "$path" = "$d/exe" ]; then cp "$d/exe" /usr/local/bin/openfsd-old-server && path=/usr/local/bin/openfsd-old-server; fi
    read -r uid gid <"$d/ids"
    # the environment (it may hold a password) is read from the file, never an argument
    # shellcheck disable=SC2016
    local run='cd "$(cat "$1/cwd")" || exit 1
        args=()
        while IFS= read -r -d "" kv; do args+=("$kv"); done <"$1/cmdline"
        while IFS= read -r -d "" kv; do export "$kv" 2>/dev/null; done <"$1/environ"
        exec setpriv --reuid="$3" --regid="$4" --init-groups -- "$2" "${args[@]:1}"'
    [ -e "$log" ] || (umask 077; : >"$log") # what it prints may be a password
    if [ "$HAS_SYSTEMD" = 1 ]; then
        (apart systemd-run --scope --quiet --collect env -i bash -c "$run" bash "$d" "$path" "$uid" "$gid") >>"$log" 2>&1 </dev/null &
    else
        (apart setsid env -i bash -c "$run" bash "$d" "$path" "$uid" "$gid") >>"$log" 2>&1 </dev/null &
    fi
    disown
    sleep 0.5
    log "started $path again (its output: $log)"
}

# (root) The new server is healthy: the old one must not start by itself again. This ends the move.
legacy_retire() {
    local kind a b stamp prev
    legacy_unfinished || return 0
    while IFS=$'\t' read -r kind a b _; do
        case $kind in
        container) $a update --restart=no "$b" >/dev/null 2>&1 ;;
        unit) [ "$a" = openfsd.service ] || systemctl disable "$a" >/dev/null 2>&1 ;;
        esac
    done <"$OLDD/parts"
    at retired || return 1
    sync
    note 'done' || return 1
    if grep -qE $'^(container|unit|process|place|olddb)\t' "$OLDD/parts"; then
        log "the old server is stopped and does not start by itself any more; nothing of it was deleted"
        grep -q $'^process\t' "$OLDD/parts" && log "if a script or a cron job started it at boot, take it out there"
    else
        # only a database was brought over: there is no server to go back to, except one replaced earlier
        stamp=$(rec stamp) prev=$(rec before)
        mv "$OLDD" "$OLDD.import.$stamp" && [ -n "$prev" ] && exists "$prev" && mv "$prev" "$OLDD"
    fi
    return 0
}

# (root) legacy_import N [KEY=VALUE...]: server N's accounts and settings, with those settings changed, into the
# server's database. Both servers are stopped. The database that is in its place keeps its files, under another name.
legacy_import() {
    local n=$1 src db new stamp kind=owndb kept=- s
    shift
    local -a sets=()
    for s in "$@"; do sets+=(--set "$s"); done
    legacy_unfinished || { log "no record of this move in $OLDD"; return 1; }
    stamp=$(rec stamp)
    src=$(legacy_source "$n") || return 1
    db=$(env_or OPENFSD_STORE "$(env_or OPENFSD_DB "$DATA/openfsd.db")")
    case $db in
    postgres://* | postgresql://*) # it must be empty (migrate checks); the address has a password: not an argument
        OPENFSD_STORE=$db "$BIN" migrate "${sets[@]}" "$src"
        return
        ;;
    esac
    new=$db.incoming
    rm -f "$new" "$new-wal" "$new-shm" # an import that was cut short: never in use
    at import || return 1
    "$BIN" migrate --db "$new" "${sets[@]}" "$src" || return 1
    chown "$SVC_USER:$SVC_USER" "$new" && chmod 0600 "$new" && sync "$new" || return 1
    at import-done || return 1
    if exists "$db"; then
        kept=$db.before-import.$stamp
        # its own or, after a way back, that of another older server
        if [ "$src" -ef "$db" ] || db_is_old "$db"; then kind=olddb kept=$db.old-server.$stamp; fi
    else # a -wal nobody has the database of would be read into the new one
        for s in -wal -shm; do if exists "$db$s"; then mv "$db$s" "$db.stray.$stamp$s" || return 1; fi; done
    fi
    note $kind "$db" "$kept" || return 1
    at db-recorded || return 1
    if [ "$kept" != - ]; then
        db_aside "$db" "$kept" || return 1
        log "the $([ $kind = olddb ] && echo "old server's database" || echo "database this server had") is kept: $kept"
    fi
    at new-db || return 1
    mv "$new" "$db" || return 1
    at imported
}

# Called when a move fails or is interrupted: everything as it was before.
legacy_undo() {
    [ -n "${RUN:-}" ] && [ -e "$RUN/old-stopped" ] || return 0
    rm -f "$RUN/old-stopped"
    root_fn legacy_unfinished || return 0
    trap : INT TERM HUP PIPE
    root_fn legacy_back
}
# The steps of a move failed: put everything back and say so.
move_failed() {
    [ -e "$RUN/old-stopped" ] || return 0
    ui_stop
    echo "The move did not work out. Putting everything back..."
    if legacy_undo; then
        echo "Nothing was lost: everything runs as before. The log: $RUN_LOG"
    else
        echo "Your data is untouched, but the server is not running as before yet. The log: $RUN_LOG" >&2
    fi
}

# ----------------------------------------------------------------------------
# Cluster helpers (this node is a member)
# ----------------------------------------------------------------------------

# The group as its leader sees it (JSON), or nothing.
cluster_status_leader() {
    local s l
    s=$(ocluster status 2>/dev/null) || return 1
    l=$(printf '%s' "$s" | jq -r '.leader // 0')
    [ "$l" != 0 ] || return 1
    if [ "$(printf '%s' "$s" | jq -r '.state')" = leader ]; then printf '%s' "$s"; return 0; fi
    ocluster status --node "$l" 2>/dev/null
}

# group_heard CMD...: the group as CMD says that its leader sees it, where a voting member is connected only when it has
# answered since we asked. One that has just stopped looks connected for seconds, and those are the seconds that matter
# before another one goes. (They answer every 250 ms, so this takes a second when all are well.)
group_heard() {
    local i s=''
    for i in 1 2 3 4; do
        sleep 1
        s=$("$@") || return 1
        s=$(jq -c --argjson ms $((i * 1000)) '.members |= map(if (.raft == "voter" or .raft == "witness")
            and ((.last_ack_ms // 0) < 0 or (.last_ack_ms // 0) >= $ms) then .connected = false else . end)' <<<"$s" 2>/dev/null) || return 1
        ! jq -e 'any(.members[]; (.raft == "voter" or .raft == "witness") and (.connected | not))' >/dev/null <<<"$s" || continue
        break
    done
    printf '%s' "$s"
}

# cluster_caught_up: every member is connected and has the leader's log (a
# spare may lag). CLUSTER_WHY says why not.
cluster_caught_up() {
    local s
    CLUSTER_WHY=''
    s=$(cluster_status_leader) || { CLUSTER_WHY="no leader"; return 1; }
    CLUSTER_WHY=$(printf '%s' "$s" | jq -r '
        .commit as $c | [.members[] | select(.role != "spare")
        | select((.connected | not) or ((.match // $c) < $c) or ((.last_ack_ms // 0) > 3000))
        | "member \(.id) behind or away"] | join("; ")')
    [ -z "$CLUSTER_WHY" ]
}

# cluster_spare_me: can this member restart without the group losing its
# majority? The other voting members (voters and witnesses) that answer the
# leader must be a majority by themselves. CLUSTER_WHY says why not.
cluster_spare_me() {
    local s me l i
    CLUSTER_WHY=''
    in_cluster || return 0
    if [ "$HAS_SYSTEMD" = 1 ] && ! systemctl is-active --quiet openfsd; then return 0; fi # it is down already
    me=$(env_or OPENFSD_CLUSTER_NODE_ID "")
    for i in 1 2 3 4 5; do
        s=$(ocluster status 2>/dev/null) && l=$(jq -r '.leader // 0' <<<"$s" 2>/dev/null) && [ -n "$l" ] || {
            CLUSTER_WHY="member $me does not say how the group is, so nobody knows whether the others can do without it"
            return 1
        }
        [ "$l" = 0 ] || break
        [ $i != 5 ] || return 0 # nobody leads, and this is no election (1 to 2 s): a restart cannot make it worse
        sleep 1
    done
    s=$(group_heard cluster_status_leader) && jq -e '.members | length > 0' >/dev/null 2>&1 <<<"$s" || {
        CLUSTER_WHY="member $l, which leads the group, does not say how the others are, so nobody knows whether they can do without member $me"
        return 1
    }
    printf '%s' "$s" | jq -e --arg me "$me" '
        [.members[] | select(.raft == "voter" or .raft == "witness")] as $v
        | ([$v[] | select((.id|tostring) != $me and .connected and ((.last_ack_ms // 0) < 3000))] | length)
          >= (($v | length) / 2 | floor) + 1' >/dev/null && return 0
    CLUSTER_WHY=$(printf '%s' "$s" | jq -r --arg me "$me" '[.members[] | select((.raft == "voter" or .raft == "witness")
        and (.id|tostring) != $me and ((.connected | not) or ((.last_ack_ms // 0) >= 3000))) | "member \(.id)"]
        | join(", ") | if . == "" then "" else . + " down: restarting member " + $me + " would leave the group without a majority" end')
    [ -n "$CLUSTER_WHY" ] && return 1
    # everyone is well, there are just too few of them: with two members this is the only way to ever restart one
    case $(jq '[.members[] | select(.raft == "voter" or .raft == "witness")] | length' <<<"$s") in
    1) log "this is the only server of the core: nobody can log in for the seconds that it restarts" ;;
    *) log "the core has only two members: nobody can log in for the seconds that this one restarts" ;;
    esac
    return 0
}

# Hand leadership away from this node, to a caught-up voter, before a restart.
cmd_cluster() { # 'openfsd cluster' with this server's settings
    local s off cmd='' id=''
    local -a args=("$@")
    while [ $# -gt 0 ]; do # its words among its options, as openfsd reads them
        case $1 in
        --cluster-bootstrap) ;;
        --cluster-* | --node-id | --node | --peers) [ $# -lt 2 ] || shift ;;
        -*) ;;
        *) if [ -z "$cmd" ]; then cmd=$1; else id=${id:-$1}; fi ;;
        esac
        shift
    done
    set -- "${args[@]}"
    if [ "$cmd" = remove ] && [[ $id =~ ^[0-9]{1,18}$ ]]; then
        id=$((10#$id))
        s=$(group_heard cluster_status_leader) || die "nobody leads the group now: more than half of its members have to be there, or it takes no change. Nothing was changed"
        off=$(group_short "$s" "$id")
        s=$(group_names <<<"$off")
        [ -z "$off" ] || die "nothing was changed: $s $(are_ "$s") away. Without member $id as well, too few members would be left, and nobody could log in. Take out the one that is away first: openfsdctl cluster remove ${off%% *}"
    fi
    ocluster "$@"
}
cluster_step_down() {
    local s me l to
    in_cluster || return 0
    s=$(cluster_status_leader) || return 0
    me=$(env_or OPENFSD_CLUSTER_NODE_ID "")
    l=$(printf '%s' "$s" | jq -r '.leader')
    [ "$l" = "$me" ] || return 0
    to=$(printf '%s' "$s" | jq -r --arg me "$me" '.commit as $c | [.members[]
        | select((.id|tostring) != $me and .raft == "voter" and .connected and ((.match // 0) >= $c))][0].id // empty')
    [ -n "$to" ] || { [ "$(jq '.members | length' <<<"$s")" = 1 ] || log "no caught-up voter to hand leadership to"; return 0; }
    log "handing leadership from $me to $to"
    ocluster transfer "$to" >/dev/null 2>&1 || true
    local i
    for i in 1 2 3 4 5 6 7 8 9 10; do
        s=$(ocluster status 2>/dev/null)
        [ "$(printf '%s' "$s" | jq -r '.leader')" != "$me" ] && [ "$(printf '%s' "$s" | jq -r '.leader')" != 0 ] && return 0
        sleep 1
    done
    return 0
}

# ----------------------------------------------------------------------------
# Updates
# ----------------------------------------------------------------------------

# One update at a time on a machine: by hand, by the timer or by another server. The lock is this process's until it ends.
# Whatever else must not run beside one (setup, restore, uninstall) takes it too, and waits a little: the hourly look at
# GitHub has it for a few seconds.
update_lock() { # [SECONDS TO WAIT]
    [ -z "${UPD_LOCKED:-}" ] || return 0
    have flock || return 0
    { exec 9>"$UPD_LOCK"; } 2>/dev/null || return 1
    if ! flock -n 9; then
        [ "${1:-0}" = 0 ] || log "openfsd is looking for an update or installing one: waiting for that"
        [ "${1:-0}" != 0 ] && flock -w "$1" 9 || { exec 9>&-; return 1; }
    fi
    UPD_LOCKED=1
}
update_unlock() { # for the console, which goes on
    [ -z "${UPD_LOCKED:-}" ] || exec 9>&-
    UPD_LOCKED=''
}

# What openfsdctl remembers about updates, for status, the facts and the Updates screen.
upd_conf() { KV_MODE=0640 as_root_kv set "$CONF" "$1" "$2"; }
upd_say() { upd_conf UPDATE_KIND "$1"; upd_conf UPDATE_STATUS "$2"; } # KIND (as REL_KIND, and: updated, undone) SENTENCE
# A version this server went back from is not offered again (BAD_VERSIONS) until somebody asks for it by name.
upd_bad() {
    upd_conf BAD_VERSIONS "$(list_add "$(conf_or BAD_VERSIONS "")" "$1")"
    [ "$(cat "$(notice_file)" 2>/dev/null)" != "$1" ] || as_root rm -f "$(notice_file)"
}
upd_good() { case ,$(conf_or BAD_VERSIONS ""), in *",$1,"*) upd_conf BAD_VERSIONS "$(list_del "$(conf_or BAD_VERSIONS "")" "$1")" ;; esac; }
# The last update that was undone, as a sentence ("" when the one after it worked)
upd_undone() {
    local at v why
    read -r at v why <<<"$(conf_or UPDATE_FAILED "")"
    [ -n "$v" ] || return 0
    printf 'openfsd %s was installed on %s and taken back: %s' "$v" "$(when "$(epoch "$at")")" "$why"
}

# What "rollback" goes by, put aside during an update: the program from before, its version, and the name of the database's
# copy that fits it. An update that undoes itself puts it back: what is in its place then belongs to the version that just
# failed.
prev_files() { printf '%s\n' openfsd.prev openfsd.prev.version "$PRE_UPDATE_FILE"; }
prev_aside() {
    local f
    for f in $(prev_files); do
        as_root rm -f "$SHARE/$f.before"
        [ ! -e "$SHARE/$f" ] || as_root mv -f "$SHARE/$f" "$SHARE/$f.before" || return 1
        at "upd-$f"
    done
}
prev_back() {
    local f
    for f in $(prev_files); do
        as_root rm -f "$SHARE/$f"
        [ ! -e "$SHARE/$f.before" ] || as_root mv -f "$SHARE/$f.before" "$SHARE/$f"
    done
}

# prog_put FILE: that program takes the place of $BIN, also on a full disk: a second name for a file needs no room, and
# last of all the program that is there makes it.
prog_put() {
    local ran=0
    as_root test -s "$1" || return 1
    as_root rm -f "$BIN.new"
    if as_root install -m 0755 "$1" "$BIN.new" 2>/dev/null; then as_root mv -f "$BIN.new" "$BIN" && return 0; fi
    as_root rm -f "$BIN.new"
    if as_root ln "$1" "$BIN.new" 2>/dev/null; then
        as_root chmod 0755 "$BIN.new" && as_root mv -f "$BIN.new" "$BIN" && return 0
        as_root rm -f "$BIN.new"
    fi
    ! systemctl is-active -q openfsd 2>/dev/null || { ran=1; svc stop 2>/dev/null; } # a program that runs keeps its room
    as_root rm -f "$BIN"
    as_root install -m 0755 "$1" "$BIN" 2>/dev/null || { as_root rm -f "$BIN"; return 1; }
    [ $ran = 0 ] || svc start 2>/dev/null
    return 0
}
on_disk() { as_root sync "$@" 2>/dev/null || :; } # what must be there after a power cut

# The record of an update that is going on: FROM and TO (versions), AT and BOOT (when it began), STEP (aside: the way back is
# put aside; files: the new files are put in place; check: the new version has to show that it runs), UP once the new version
# ran (or "neither", when the old one turned out not to run any more), WHY once it goes back, and ASIDE (where the live
# database is while a copy has its place). It is written before what it describes is done, and goes at the end. So whoever has
# the lock and finds one knows that a power cut, a shutdown or kill -9 cut an update short, and finishes it: update_settle,
# which the timer's next run begins with.
UPD_MARK=update-unfinished
upd_mark() { kv_get "$SHARE/$UPD_MARK" "$1"; } # KEY
upd_step() { # KEY VALUE
    KV_MODE=0644 as_root_kv set "$SHARE/$UPD_MARK" "$1" "$2" 2>/dev/null || return 1
    on_disk "$SHARE/$UPD_MARK"
    case $1 in STEP) at "upd-$2" ;; WHY) at upd-why ;; esac
}
upd_unstep() { KV_MODE=0644 as_root_kv unset "$SHARE/$UPD_MARK" "$1"; }
upd_begin() { # FROM TO
    printf 'FROM=%s\nTO=%s\nSTEP=aside\nAT=%s\nBOOT=%s\n' "$1" "$2" "$(now)" "$(cat /proc/sys/kernel/random/boot_id 2>/dev/null | tr -d -)" | as_root tee "$SHARE/$UPD_MARK.new" >/dev/null 2>&1 &&
        as_root mv -f "$SHARE/$UPD_MARK.new" "$SHARE/$UPD_MARK" || { as_root rm -f "$SHARE/$UPD_MARK.new"; return 1; }
    on_disk "$SHARE/$UPD_MARK" "$SHARE"
    at upd-aside
}
upd_end() {
    local f
    for f in $(prev_files); do as_root rm -f "$SHARE/$f.before"; done
    as_root rm -f "$SHARE/$PRE_UPDATE_FILE.new" "$SHARE/$UPD_MARK"
}
upd_running() { have flock && [ -e "$UPD_LOCK" ] && ! flock -n "$UPD_LOCK" true 2>/dev/null; }
update_unfinished() { [ -f "$SHARE/$UPD_MARK" ]; }

# update_apply BUNDLE: install, restart, check; on failure go back to the
# binary that ran before and mark the version bad on this node. UPDATE_WHY says what went wrong.
update_apply() {
    local b=$1 d new old min
    UPDATE_WHY=''
    update_lock || { UPDATE_WHY="another update is running"; log "not updating: $UPDATE_WHY"; return 1; }
    update_settle
    [ $? != 1 ] || { log "not updating: $UPDATE_WHY"; return 1; }
    old=$(bin_version)
    d=$(bundle_unpack "$b") || { UPDATE_WHY="the file $b cannot be used"; return 1; }
    new=$(bin_version "$d/openfsd")
    min=$(jq -r '.min_upgrade_from // empty' "$d/release.json" 2>/dev/null)
    rm -rf "$(dirname "$d")"
    if [ -n "$min" ] && [ "${UPDATE_FORCE:-0}" != 1 ] && [ "$new" != "$old" ] && ver_is_release "$old" && ver_lt "$old" "$min"; then
        UPDATE_WHY="openfsd $new can be installed only over $min or newer, and $old runs here"
        log "not updating: $UPDATE_WHY. First: sudo openfsdctl update --version $min"
        return 1
    fi
    if [ "$new" = "$old" ]; then
        log "openfsd $new runs here already"
        ctl_install_from_bundle "$b"
        return 0
    fi
    if in_cluster && [ "${UPDATE_FORCE:-0}" != 1 ] && ! cluster_spare_me; then
        UPDATE_WHY=$CLUSTER_WHY
        log "not updating: $CLUSTER_WHY (bring it back first, or --force)"
        return 1
    fi
    if ! pre_update_backup "$old" && [ "${UPDATE_FORCE:-0}" != 1 ]; then
        UPDATE_WHY="the backup before it failed"
        log "not updating: the backup before it failed (--force to update anyway)"
        return 1
    fi
    log "updating $old -> $new"
    held update_swap "$b" "$old" "$new" || return
    update_unlock # the update is finished, whatever comes of the rest, and nobody has to wait for a download
    terrain_step || true
}
update_swap() { # BUNDLE OLD NEW (of update_apply): from the first change until the new version is checked, or the old one is back
    local b=$1 old=$2 new=$3 kind say
    if in_cluster; then
        cluster_caught_up || log "warning: the cluster is not fully caught up ($CLUSTER_WHY)"
        cluster_step_down
    fi
    if ! upd_begin "$old" "$new"; then
        UPDATE_WHY="there is no room for it on the disk"
        log "openfsd $new was not installed: $UPDATE_WHY. This server stays on $old"
        return 1
    fi
    kind=$(conf_or UPDATE_KIND "") say=$(conf_or UPDATE_STATUS "")
    upd_say unfinished "the update from $old to $new, begun on $(when "$(now)"), is not finished. If it was cut short, it is finished within the hour, or now with: sudo openfsdctl update"
    if ! { prev_aside && pre_update_named && upd_step STEP files && bundle_install "$b"; }; then
        UPDATE_WHY="its files could not be put in place (is the disk full?)"
        as_root rm -f "$BIN.new" "$CTL.new"
        if [ "$(bin_version)" = "$old" ] || prog_put "$SHARE/openfsd.prev"; then
            if [ "$(upd_mark STEP)" = aside ]; then prev_return; else prev_back; fi
            version_note
            log "openfsd $new was not installed: $UPDATE_WHY. This server stays on $old"
        else
            log "openfsd $new was not installed: $UPDATE_WHY. The program of $old could not be put back either: make room, then run the installer again"
        fi
        upd_say "$kind" "$say"
        upd_end
        return 1
    fi
    upd_step STEP check
    ! svc restart 2>/dev/null || upd_step UP 1 # when it fails, wait_healthy says what is wrong, in the server's words
    at upd-restarted
    update_check "$old" "$new"
}
prev_return() { # cut short while it was put aside: whatever is aside comes back, and the rest never went
    local f
    for f in $(prev_files); do [ ! -e "$SHARE/$f.before" ] || as_root mv -f "$SHARE/$f.before" "$SHARE/$f"; done
}
update_check() { # OLD NEW: the new version was started just now. It runs, or the old one comes back
    local old=$1 new=$2
    if wait_healthy "${UPDATE_WAIT:-180}"; then update_good "$old" "$new"; return 0; fi
    if sys_stopping; then update_later; return 1; fi
    upd_step WHY "$HEALTH"
    log "openfsd $new does not work here ($HEALTH): going back to $old"
    rollback_binary
    update_undone $? "$old" "$new"
}
update_good() { # OLD NEW: the new version runs
    local i=0
    if in_cluster && ! is_witness; then
        while ! cluster_caught_up && [ $i -lt 60 ]; do
            [ $((i % 10)) != 1 ] || log "waiting until this server has what the others of the core have: $CLUSTER_WHY"
            sleep 2; i=$((i + 1))
        done
    fi
    upd_conf LAST_UPDATE "$(date -u +%Y-%m-%dT%H:%M:%SZ) $1 -> $2"
    KV_MODE=0640 as_root_kv unset "$CONF" UPDATE_FAILED
    upd_good "$2"
    upd_say updated "updated from $1 to $2"
    upd_end
    notice_settle "$2"
    log "updated to $2"
}
update_later() { UPDATE_WHY="this machine is shutting down"; log "this machine is shutting down: the update is finished after its next start"; }
update_undone() { # STATUS OLD NEW: what is known when the way back is through (WHY in the record: what was wrong with NEW)
    if [ "$1" != 0 ] && sys_stopping; then update_later; return 1; fi
    UPDATE_WHY=$(upd_mark WHY)
    UPDATE_WHY=${UPDATE_WHY:-the update was cut short}
    if [ "$1" = 0 ]; then log "openfsd $2 runs again"
    elif [ "$(bin_version)" = "$2" ]; then log "openfsd $2 is in its place again, but does not run well either ($HEALTH). See: sudo openfsdctl status"
    else log "openfsd $2 could not be put back (see above). See: sudo openfsdctl status"; fi
    [ "$(bin_version)" != "$2" ] || prev_back
    upd_bad "$3" # also when there was no way back
    upd_conf UPDATE_FAILED "$(date -u +%Y-%m-%dT%H:%M:%SZ) $3 $UPDATE_WHY"
    upd_say undone "$(upd_undone)"
    upd_end
    return 1
}

# update_settle: finishes an update that was cut short. The caller has the lock, so no update is going on. Status 1: that
# failed, and nothing else may be done with the program now. 2: it is left as it is, and the next run looks again.
#
# The timer does this without anybody watching, perhaps long after the update. So first of all: a version that ran here is
# not taken back, because people have worked with its database since, and what is wrong with it now may be something else.
# And what does not help is undone: this never leaves a server worse than it found it.
update_settle() {
    update_unfinished || return 0
    held update_settle_now
}
update_settle_now() {
    local old new step why cur ran=1 rc=0 up=0 # rc: going back did not help. up: 1 when what is there now does not run well
    old=$(upd_mark FROM) new=$(upd_mark TO) step=$(upd_mark STEP) why=$(upd_mark WHY) cur=$(bin_version)
    if [ -z "$old" ] || [ -z "$new" ] || { [ -n "$cur" ] && [ "$cur" != "$old" ] && [ "$cur" != "$new" ]; }; then
        upd_end # another version was installed since
        return 0
    fi
    # (on the way back we stop it too, so there it counts only when somebody did: srv_halt)
    if { [ "$cur" != "$old" ] || [ -n "$why" ]; } && srv_stopped && { [ -z "$why" ] || [ -n "$(upd_mark STOPPED)" ]; }; then
        upd_waits "on $(when "$(now)") openfsd was not running, so the update from $old to $new could not be finished. Start it (sudo openfsdctl start): the rest is done within the hour"
        return
    fi
    log "the update from openfsd $old to $new was cut short: finishing it"
    as_root rm -f "$BIN.new" "$CTL.new"
    if [ "$cur" = "$old" ] && [ -z "$why" ]; then # the new program never got to its place
        srv_stopped || { srv_fresh; settle_wait || log "openfsd $old has a problem: $HEALTH"; }
        if [ "$step" = aside ]; then prev_return; else prev_back; fi
        settle_held "$old" "$new"
        return 0
    fi
    if [ "$cur" != "$old" ]; then
        upd_ran "$new"; ran=$?
        HEALTH=''
        if [ -z "$cur" ]; then HEALTH="its program is damaged"
        elif [ "$step" = check ] || [ $ran = 0 ] || srv_runs_it; then
            srv_fresh
            if settle_wait; then update_good "$old" "$new"; return 0; fi
            if sys_stopping; then update_later; return 1; fi
            if health_others; then
                upd_waits "whether openfsd $new works here is not known yet: this server does not reach its core, or too few members of the core answer$([ ! -x "$SHARE/openfsd.prev" ] || echo ". When the others are well and it stays like this, $new can be the reason. To go back to $old: sudo openfsdctl rollback")"
                return
            fi
            upd_ran "$new"; ran=$?
        fi
        why=$HEALTH
        [ -n "$why" ] || if [ $ran = 1 ]; then why="it has not run yet"; else why="the update was cut short"; fi
        if [ -z "$cur" ] && { [ $ran = 0 ] || [ ! -x "$SHARE/openfsd.prev" ]; }; then
            upd_waits "the program of openfsd here is damaged. To repair it, run the installer again"
            return
        elif [ "$(upd_mark UP)" = neither ]; then settle_neither "$old" "$new"; return
        elif [ $ran = 0 ]; then
            upd_waits "openfsd $new had a problem on $(when "$(now)"): $why. It ran here before, so it is not taken back by itself$([ ! -x "$SHARE/openfsd.prev" ] || echo ". To go back to $old: sudo openfsdctl rollback")"
            return
        fi
        upd_step WHY "$why"
        if [ -n "$HEALTH" ]; then log "openfsd $new does not work here ($why): going back to $old"
        else log "openfsd $new was not put in place completely, and $([ $ran = 1 ] && echo "never ran" || echo "nothing tells whether it ran"): going back to $old"; fi
        ROLL_BAD=0 ROLL_DB=$ran rollback_binary || rc=1 up=1
        if [ "$(bin_version)" != "$old" ]; then
            upd_unstep WHY
            upd_waits "openfsd $new does not work here ($why), and $old could not be put back. The reason is in $LOGF"
            return
        fi
    else # it was on its way back
        ROLL_ASIDE=$(upd_mark ASIDE)
        [ -z "$ROLL_ASIDE" ] || root_fn db_twins "$(db_sqlite_path)" # it was cut short before the copy was in its place
        [ -z "$ROLL_ASIDE" ] || as_root test -e "$ROLL_ASIDE" || ROLL_ASIDE=''
        srv_fresh
        settle_wait || up=1
        # (one that cannot read the database never ran with it, whatever the journal says of the moment the update began)
        if [ $up = 1 ] && ! sys_stopping && { [[ $HEALTH == *"is newer than this binary"* ]] || ! upd_ran "$old"; }; then
            upd_ran "$new"
            if [ $? = 1 ] && [ -z "$ROLL_ASIDE" ] && pre_update_restore; then up=0; else rc=1; fi
        fi
    fi
    if sys_stopping; then update_later; return 1; fi
    if [ $rc != 0 ] && ! health_others; then update_forth "$old" "$new" "$why"; return; fi
    if [ "$step" = check ]; then update_undone $up "$old" "$new"
    else
        [ $up = 0 ] || log "openfsd $old has a problem: $HEALTH"
        prev_back
        settle_held "$old" "$new"
    fi
    return 0
}
settle_held() { # OLD NEW
    version_note
    upd_say held "the update from $1 to $2 was cut short. This server is on $1"
    upd_end
    log "openfsd $2 was not installed. This server stays on $1"
}
settle_wait() { # what has just been started gets the time an update gives it; what runs for longer has had it
    local s=${UPDATE_WAIT:-180} up=0
    srv_unit
    [ "$U_ACTIVE" != active ] || [ -z "$U_SINCE" ] || up=$(($(now) - U_SINCE))
    if [ $up -ge $s ]; then s=5; elif [ $up -gt 0 ]; then s=$((s - up + 5)); fi
    wait_healthy $s
}
upd_waits() { # SENTENCE: why the update stays as it is until the next run. It is shown until then, so it says when that was
    UPDATE_WHY=$1
    log "$1"
    upd_say waits "$1"
    return 2
}
# update_forth OLD NEW WHY: going back did not help, so it was not the update. NEW is put in place again, with the database
# it had, and nothing goes back by itself any more.
update_forth() {
    local old=$1 new=$2 why=$3 rc
    if [ "$(bin_version "$SHARE/openfsd.prev")" != "$new" ]; then update_undone 1 "$old" "$new"; return; fi
    log "openfsd $old does not run here either ($HEALTH): putting $new back"
    upd_step UP neither
    live_back
    ROLL_BAD=0 ROLL_DB=0 rollback_binary
    rc=$?
    upd_unstep WHY
    if [ $rc = 0 ]; then update_good "$old" "$new"; return 0; fi
    if sys_stopping; then update_later; return 1; fi
    settle_neither "$old" "$new"
}
settle_neither() { upd_waits "openfsd $2 did not run on $(when "$(now)") ($HEALTH), and $1 did not either. Nothing goes back by itself now. To try $1 again: sudo openfsdctl rollback"; }
# upd_ran VERSION: did it run here since the update began, so that people may have worked with it? 0: yes. 1: never. 2: nobody
# knows, because the journal does not go back that far (on some systems it is gone after a restart)
upd_ran() {
    local at boot b later
    [ "$1" != "$(upd_mark TO)" ] || [ -z "$(upd_mark UP)" ] || return 0
    at=$(upd_mark AT) boot=$(upd_mark BOOT)
    [ "$HAS_SYSTEMD" = 1 ] && [ -n "$at" ] && [ -n "$boot" ] || return 2
    # by the machine's starts and not only by time: a clock can be wrong for a while after a power cut
    later=$(as_root journalctl -q --no-pager --list-boots 2>/dev/null | grep -oE '(^|[[:space:]])[0-9a-f]{32}([[:space:]]|$)' | tr -d '[:blank:]')
    case $'\n'$later$'\n' in *$'\n'"$boot"$'\n'*) later=${later#*"$boot"} ;; *) later=0 ;; esac
    # systemd says "Started" once the server is ready; the line before it says which version that is
    if {
        as_root journalctl -q -u openfsd --no-pager -o cat -b "$boot" --since "@$at"
        for b in $later; do as_root journalctl -q -u openfsd --no-pager -o cat -b "$b"; done
    } 2>/dev/null | awk -v v="$1" '/openfsd [^ ]+ starting$/ { w = $(NF - 1) } /^Started / { if (w == "" || w == v) y = 1; w = "" } END { exit !y }'; then
        return 0
    fi
    # (backwards: from the front, -n counts from the end of the journal, whatever --until says)
    [ -n "$(as_root journalctl -q --no-pager -o cat -b "$boot" --until "@$at" -r -n 1 2>/dev/null)" ] || return 2
    return 1
}
# health_others: what HEALTH says is about the others of the network. This server runs, and waits for its core, or for
# enough members of it
health_others() {
    case $HEALTH in
    *"; "*) return 1 ;;
    *"not registered with "* | "it lost the core"* | "it reaches no core server"* | "cluster: no leader"* | "cluster: leader without a majority"* | "cluster: catching up"*) return 0 ;;
    esac
    # a member that starts waits for them before it is ready; systemd ends and starts it again meanwhile
    in_cluster && srv_log 120 | awk '/ starting$/ { p = y; y = 0 } / ERROR / { p = y = 0 } /cluster: waiting for a leader/ { y = 1 } END { exit !(y || p) }'
}
srv_stopped() { # by somebody: not one that failed, or is about to start again
    [ "$HAS_SYSTEMD" = 1 ] || return 1
    srv_unit
    [ "$U_ACTIVE" = inactive ]
}
srv_runs_it() { # the program that is installed runs: not one that was replaced meanwhile
    local pid
    [ "$HAS_SYSTEMD" = 1 ] && systemctl is-active -q openfsd || return 1
    pid=$(systemctl show openfsd -p MainPID 2>/dev/null)
    case $(as_root readlink "/proc/${pid#MainPID=}/exe" 2>/dev/null) in *' (deleted)') return 1 ;; esac
}
srv_fresh() {
    srv_runs_it && return 0
    svc restart 2>/dev/null || return 0
    [ "$(bin_version)" != "$(upd_mark TO)" ] || upd_step UP 1
}
# update_repaired: the installer put a whole program in place, so what was cut short is over
update_repaired() {
    update_unfinished || return 0
    if [ "$(bin_version)" = "$(upd_mark FROM)" ]; then
        if [ "$(upd_mark STEP)" = aside ]; then prev_return; else prev_back; fi
    fi
    upd_say "" ""
    upd_end
}

ctl_install_from_bundle() {
    local d
    d=$(bundle_unpack "$1") || return 1
    ctl_install_file "$d/install.sh"
    rm -rf "$(dirname "$d")"
}

# The database as a SQLite file (empty for PostgreSQL).
db_sqlite_path() {
    local db
    db=$(env_or OPENFSD_DB "$DATA/openfsd.db")
    case $db in postgres://* | postgresql://* | pg:*) return 1 ;; esac
    printf '%s' "$db"
}

# Before an update: a copy of the database to go back to if the update has
# to be undone and the older release cannot read what the newer one migrated
# (docs/upgrades.md). A cluster member needs none (it rebuilds from the
# group's log, and the group's schema follows its level); PostgreSQL
# migrations only add, so the older release keeps reading it. The newest
# three are kept.
PRE_UPDATE_FILE='pre-update-backup'
pre_update_backup() { # FROM-VERSION. Its name waits in a file beside the last one's, until the update begins (pre_update_named)
    local f
    as_root rm -f "$SHARE/$PRE_UPDATE_FILE.new"
    in_cluster && return 0
    db_sqlite_path >/dev/null || return 0
    f="$DATA/backups/pre-update-$1-$(date +%Y%m%d-%H%M%S).db"
    cmd_backup "$f" || return 1
    printf '%s\n' "$f" | as_root tee "$SHARE/$PRE_UPDATE_FILE.new" >/dev/null || return 1
    # not the one that "rollback" may need: updates that did not work make copies too
    as_root sh -c 'ls -1t "$1"/pre-update-*.db 2>/dev/null | grep -vxF -e "$(cat "$2")" -e "$(cat "$2.new")" 2>/dev/null | tail -n +3 |
        while IFS= read -r f; do rm -f "$f"; done' sh "$DATA/backups" "$SHARE/$PRE_UPDATE_FILE" 2>/dev/null
    return 0
}
pre_update_named() { [ ! -e "$SHARE/$PRE_UPDATE_FILE.new" ] || as_root mv -f "$SHARE/$PRE_UPDATE_FILE.new" "$SHARE/$PRE_UPDATE_FILE"; }

# After going back to the older binary: if it refuses the database because
# the newer one migrated it, put back the copy from before the update. The
# database as the newer release left it is kept beside it: ROLL_ASIDE.
pre_update_restore() {
    local f db aside
    in_cluster || [ "${ROLL_DB:-1}" != 1 ] && return 1
    db=$(db_sqlite_path) || return 1
    f=$(cat "$SHARE/$PRE_UPDATE_FILE" 2>/dev/null)
    [ -n "$f" ] && as_root test -f "$f" || return 1
    # (HEALTH: from its last start; what an earlier version said is still in the log)
    case $HEALTH in *"is newer than this binary"*) ;; *) return 1 ;; esac
    aside="$db.from-$(date +%Y%m%d-%H%M%S)"
    log "openfsd $(bin_version) cannot read the database the update migrated: restoring the copy from before it"
    svc_pause
    ! update_unfinished || upd_step ASIDE "$aside"
    root_fn db_replace "$db" "$f" "$aside" || { svc start 2>/dev/null; return 1; }
    ROLL_ASIDE=$aside
    log "restored $f; the database as the update left it is in $aside (changes made since the update are only there)"
    svc start 2>/dev/null
    wait_healthy 120
}
svc_pause() { # it is started again in a moment: when that is cut short, nobody wanted it stopped (srv_halt)
    ! update_unfinished || upd_unstep STOPPED
    svc stop 2>/dev/null
}
live_back() { # the database that pre_update_restore put aside, in its place again: the copy did not help
    local db bad
    [ -n "$ROLL_ASIDE" ] || return 0
    db=$(db_sqlite_path) bad=$db.unused.$(date +%Y%m%d-%H%M%S)
    svc_pause
    if root_fn db_swap "$db" "$ROLL_ASIDE" "$bad"; then
        log "the database is the one from before again, with every change"
        # the copy is still in the backups; only when somebody worked with this one, there is more in it
        if ! as_root test -s "$bad-wal" && as_root cmp -s "$bad" "$(cat "$SHARE/$PRE_UPDATE_FILE" 2>/dev/null)"; then as_root rm -f "$bad" "$bad-wal" "$bad-shm"
        else log "what was in its place until now is kept in $bad"; fi
    else log "the database from before could not be put back: it is in $ROLL_ASIDE"; fi
}
# back_tells OLD: what going back to OLD can do to the accounts, before anybody agrees to it. One sentence or nothing.
back_tells() {
    local f T R
    ! in_cluster && db_sqlite_path >/dev/null || return 0
    f=$(cat "$SHARE/$PRE_UPDATE_FILE" 2>/dev/null)
    [ -n "$f" ] && as_root test -f "$f" || return 0
    backup_words "$f" "$(as_root stat -c %Y "$f")"
    printf 'If openfsd %s cannot read the database any more, the copy from before the update (%s) takes its place: accounts, passwords and settings that changed since then are not in it. They are kept in a file.' "$1" "$(when "$T")"
}

# Back to the version from before the last update (and forward again, when it is called twice). What it leaves is marked
# bad when it goes back, so that the next automatic update does not bring it again.
rollback_binary() {
    [ -x "$SHARE/openfsd.prev" ] || { log "there is no earlier version on this machine to go back to"; return 1; }
    local cur old level hi gone=$SHARE/openfsd.rolledback
    ROLL_ASIDE=''
    cur=$(bin_version)
    old=$(cat "$SHARE/openfsd.prev.version" 2>/dev/null)
    old=${old:-$(bin_version "$SHARE/openfsd.prev")}
    # A cluster that already runs at a level the older release cannot run
    # would stop it: fix forward instead.
    if in_cluster && level=$(ocluster status 2>/dev/null | jq -er '.level // empty' 2>/dev/null); then
        hi=$(bin_compat "$SHARE/openfsd.prev" | cut -d' ' -f1)
        if [ "$level" -gt "$hi" ]; then
            log "not rolling back: the cluster runs at compatibility level $level and openfsd ${old:-(previous)}" \
                "supports up to $hi; update to a fixed release instead"
            return 1
        fi
    fi
    # what goes is kept, to go forward again: under a second name, which needs no room, or as a copy
    as_root rm -f "$gone"
    if [ -z "$cur" ]; then : # damaged: nothing to go forward to
    elif ! as_root ln "$BIN" "$gone" 2>/dev/null && ! as_root cp -p "$BIN" "$gone" 2>/dev/null; then
        as_root rm -f "$gone"
        if [ "${ROLL_SAFE:-0}" = 1 ]; then
            log "not going back: there is no room on the disk to keep openfsd $cur, which runs. Make room first"
            return 1
        fi
        log "there is no room on the disk to keep openfsd $cur: going back without it"
    fi
    if ! prog_put "$SHARE/openfsd.prev"; then
        log "the program of openfsd ${old:-(previous)} could not be put in place (is the disk full?)"
        [ -e "$BIN" ] || prog_put "$gone"
        return 1
    fi
    if [ -e "$gone" ]; then
        as_root mv -f "$gone" "$SHARE/openfsd.prev"
        printf '%s\n' "$cur" | as_root tee "$SHARE/openfsd.prev.version" >/dev/null
    else as_root rm -f "$SHARE/openfsd.prev" "$SHARE/openfsd.prev.version"; fi
    version_note
    at upd-back
    if [ "${ROLL_BAD:-1}" = 1 ]; then
        upd_good "$old"
        if ver_lt "$old" "$cur"; then upd_bad "$cur"; fi
    fi
    notice_settle "$old"
    svc restart 2>/dev/null || true
    wait_healthy 120 || pre_update_restore || return 1
    upd_conf LAST_UPDATE "$(date -u +%Y-%m-%dT%H:%M:%SZ) $cur -> $old"
    upd_say updated "went from $cur to $old"
}
# rollback_try: rollback_binary, and back again when that version does not work and the one before did
rollback_try() { held rollback_swap; }
rollback_swap() {
    local cur old was=0 why first
    cur=$(bin_version)
    health && was=1
    ! update_unfinished || upd_step WHY "somebody went back from it" # this is how that update ends
    ROLL_SAFE=$was rollback_binary && { upd_end; return 0; }
    why=$HEALTH
    if [ "$(bin_version)" = "$cur" ]; then ! update_unfinished || upd_unstep WHY; return 1; fi # it was refused, nothing has changed
    old=$(bin_version) first=$why
    if [ $was = 0 ] && [ -z "$ROLL_ASIDE" ]; then upd_end; log "openfsd $old does not work here either ($why). See: sudo openfsdctl status"; return 1; fi
    why="openfsd $old does not work here ($why)"
    log "$why: going back to $cur"
    # the copy from before the update did not help: with $cur comes the database that was live until now
    [ $was = 1 ] || ! update_unfinished || upd_step UP neither # and nothing goes back by itself any more
    live_back
    if rollback_binary; then log "$why. openfsd $cur runs again"
    elif [ $was = 1 ]; then log "$why, and openfsd $cur does not come up any more ($HEALTH). See: sudo openfsdctl status"
    else
        if [ "$HEALTH" = "$first" ]; then why="neither openfsd $old nor $cur runs here, so the version is not the reason: $HEALTH"
        else why="neither openfsd $old ($first) nor $cur ($HEALTH) runs here"; fi
        log "$why. openfsd $cur is in its place again, with all its data. See: sudo openfsdctl status"
    fi
    ! update_unfinished || upd_unstep WHY
    return 1
}
# rollback_ready: before a rollback, an update that was cut short. When its version is in place, going back finishes it. Else
# it is finished here, and that is all: what anybody saw and agreed to is not there any more. Status 2: that was done
rollback_ready() {
    update_unfinished || return 0
    if [ -z "${UPD_LOCKED:-}" ] && upd_running; then log "$UPDATE_BUSY"; return 1; fi
    [ "$(bin_version)" != "$(upd_mark TO)" ] || return 0
    update_lock 60 || { log "$UPDATE_BUSY"; return 1; }
    update_settle || return 1
    log "openfsd $(bin_version) is installed now. To go back further, do this again"
    return 2
}
# rollback_same NOW BEFORE: (with the lock) the two versions are still those that somebody was asked about. An update can have
# begun or gone back while the question was open
rollback_same() {
    [ "$(bin_version)" = "$1" ] && { [ "$(cat "$SHARE/openfsd.prev.version" 2>/dev/null)" = "$2" ] || [ "$(bin_version "$SHARE/openfsd.prev")" = "$2" ]; } && return 0
    log "nothing was done: openfsd was updated in the meantime, or went back by itself. $(bin_version) is installed now. Look again before you go back"
    return 1
}
# rollback_go NOW BEFORE [FORCE]: (with the lock) what somebody agreed to, on the command line or in the console. It is a
# restart: not while the group cannot do without this server, and one that leads it hands over first
rollback_go() {
    rollback_same "$1" "$2" && cluster_let_go "${3:-0}" || return 1
    cluster_step_down
    rollback_try
}
cmd_rollback() { # [--force] [--yes]
    local a cur old back force=0
    for a in "$@"; do case $a in --yes | -y) ASSUME_YES=1 ;; --force) force=1 ;; *) bad_use "unknown argument: $a" ;; esac; done
    rollback_ready
    case $? in 1) return 1 ;; 2) health; return ;; esac
    [ -x "$SHARE/openfsd.prev" ] || die "there is no earlier version on this machine to go back to"
    cur=$(bin_version)
    old=$(bin_version "$SHARE/openfsd.prev")
    if ver_lt "$old" "$cur"; then back="Go back from openfsd $cur to $old? $(back_tells "$old")"; else back="Go on to openfsd $old again (this server went back from it)?"; fi
    ask_first "$back The server restarts; everyone online is connected again within seconds." if-asked
    update_lock || die "another update is running"
    rollback_go "$cur" "$old" $force || return 1
    log "openfsd $old runs now"
    ver_lt "$old" "$cur" && log "openfsd $cur is not installed again by itself. To install it all the same: sudo openfsdctl update --version $cur"
    return 0
}

# update_to VERSION: download and install it
update_to() {
    local b
    b=$(rel_fetch "$1" "$ARCH" "$CACHE/$1") || { UPDATE_WHY="it could not be downloaded"; return 1; }
    update_apply "$b"
}

# update_look: asks GitHub what there is for this server (REL_*, status as rel_look) and keeps the answer, so that
# status, the facts, the Updates screen and the notice to administrators all say the same.
update_look() {
    local cur rc say
    cur=$(bin_version)
    update_settings
    rel_look "$cur" "$U_CHANNEL" 0
    rc=$?
    say=$REL_WHY
    [ $rc != 0 ] || say="openfsd $REL_TAG is out${REL_WHY:+. $REL_WHY}"
    if [ $rc != 2 ]; then
        upd_conf LAST_CHECK "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
        # a build from source is not reminded of releases, some of which are older
        if [ $rc = 0 ] && ver_is_release "$cur"; then
            [ "$(cat "$(notice_file)" 2>/dev/null)" = "$REL_TAG" ] || notice_write "$REL_TAG"
        else
            as_root rm -f "$(notice_file)"
        fi
    fi
    upd_say "$REL_KIND" "$say$U_NOTE"
    return $rc
}

cmd_update() {
    local bundle='' version='' force=0 check=0 cur
    while [ $# -gt 0 ]; do
        case $1 in
        --bundle) need_val "$@"; bundle=$2; shift ;;
        --version) need_val "$@"; version=$2; shift ;;
        --force) force=1 ;;
        --yes | -y) ASSUME_YES=1 ;;
        --check) check=1 ;;
        *) bad_use "unknown argument: $1$(case $1 in v[0-9]* | [0-9]*) echo " (a version goes after --version)" ;; esac)" ;;
        esac
        shift
    done
    installed || die "openfsd is not installed on this machine"
    if [ $check = 0 ] && update_unfinished; then
        update_lock 60 || die "$UPDATE_BUSY"
        update_settle
        [ $? != 1 ] || return 1
    fi
    cur=$(bin_version)
    if [ $check = 1 ]; then
        update_look
        case $? in
        0) printf 'openfsd %s is out; this server runs %s. To install it: sudo openfsdctl update\n' "$REL_TAG" "$cur"; [ -z "$REL_WHY" ] || printf '%s\n' "$REL_WHY" ;;
        1) printf '%s\n' "$REL_WHY" ;;
        *) die "$REL_WHY" ;;
        esac
        return 0
    fi
    [ -z "$bundle" ] || [ -f "$bundle" ] || wrong "there is no file $bundle"
    UPDATE_FORCE=$force
    if [ $force = 0 ] && ! health; then
        die "not updating: this server has a problem that an update may make worse ($HEALTH). Put that right first, or update all the same with --force"
    fi
    if [ -n "$bundle" ]; then
        ask_first "Install openfsd from $(basename "$bundle") in place of $cur? $UPDATE_TELL" if-asked
        update_apply "$bundle"
        return
    fi
    if [ -n "$version" ]; then
        case $version in [0-9]*) version=v$version ;; esac
        update_may "$cur" "$version"
    else
        update_look
        case $? in
        0) version=$REL_TAG ;;
        1) log "$REL_WHY"; return 0 ;;
        *) die "$REL_WHY" ;;
        esac
    fi
    [ "$version" != "$cur" ] || { log "openfsd $cur runs here already"; return 0; }
    ask_first "Update openfsd from $cur to $version? $UPDATE_TELL" if-asked
    update_to "$version" || return 1
    [ -z "$REL_WHY" ] || log "$REL_WHY"
}
# update_may CURRENT VERSION: stops when somebody asks for a version that this server cannot, or should not, move to
update_may() {
    local cur=$1 v=$2 min
    REL_WHY=''
    [ "$cur" != "$v" ] || return 0
    rel_ask || return 0 # then the download says whether there is one
    min=$(rel_list dev | awk -F'\t' -v t="$v" '$1 == t { print $3 " "; exit }')
    [ -n "$min" ] || die "there is no openfsd $v for this kind of machine (linux-$ARCH). What there is: https://github.com/$REPO/releases"
    [ "${UPDATE_FORCE:-0}" = 0 ] || return 0
    min=${min% }
    if [ -n "$min" ] && ver_is_release "$cur" && ver_lt "$cur" "$min"; then die "openfsd $v cannot be installed over $cur: $min or newer has to come first (sudo openfsdctl update)"; fi
    if ver_is_release "$cur" && ver_lt "$v" "$cur"; then die "openfsd $v is older than $cur, which runs here, and may not be able to read its database. Back to the version before the last update: sudo openfsdctl rollback. To install $v all the same: sudo openfsdctl update --version $v --force"; fi
}

# The fleet's update order: relays, edges, then cluster members (a witness
# last but one, whoever leads last, by hand-over), then all-in-one servers.
# auto-update waits STAGGER minutes per place in this order after a release
# becomes eligible, and then still only goes ahead while the rest is healthy.
fleet_order_index() {
    local me name role idx=0 r
    me=$(cat "$ETC/node-name" 2>/dev/null)
    [ -z "$me" ] && { echo 0; return; }
    for r in relay edge core witness all; do
        while IFS=$'\t' read -r name role; do
            [ "$role" = "$r" ] || continue
            [ "$name" = "$me" ] && { echo $idx; return; }
            idx=$((idx + 1))
        done < <(fleet_nodes | awk -F'\t' '{print $1"\t"$3}' | sort)
    done
    echo 0
}

# The update notice: the server tells administrators who log in about the
# release named in $NOTICE_FILE (src/main.c admin_notice). Written by every
# check, so each node of a network knows by itself; removed when there is no
# newer release, and left alone when GitHub cannot be reached (update_look).
NOTICE_FILE_NAME=update-available
notice_file() { printf '%s/%s' "$DATA" "$NOTICE_FILE_NAME"; }
notice_write() { # VERSION
    local f
    f=$(notice_file)
    printf '%s\n' "$1" | as_root tee "$f.tmp" >/dev/null && as_root chmod 0644 "$f.tmp" && as_root mv -f "$f.tmp" "$f"
}
notice_settle() { # VERSION now running: drop a notice that is not newer
    local f n
    f=$(notice_file)
    n=$(cat "$f" 2>/dev/null) || return 0
    [ -n "$n" ] && ver_lt "$1" "$n" && return 0
    as_root rm -f "$f"
}

# The settings of automatic updates in U_CHANNEL, U_WINDOW, U_SOAK, U_STAGGER. One that nobody can understand (an older
# openfsdctl took anything, and the file can be edited) counts as the default, and U_NOTE says so.
v_channel() { ch_valid "$1" || { echo "stable, beta or dev"; return 1; }; }
v_window() { # HH-HH: from the first hour until the second one begins; or any
    [ "$1" = any ] && return 0
    [[ $1 =~ ^([0-9]{1,2})-([0-9]{1,2})$ ]] && [ $((10#${BASH_REMATCH[1]})) -le 23 ] && [ $((10#${BASH_REMATCH[2]})) -le 24 ] &&
        [ $((10#${BASH_REMATCH[1]} % 24)) != $((10#${BASH_REMATCH[2]} % 24)) ] && return 0
    [ "$1" = 0-24 ] || [ "$1" = 00-24 ] || { echo "two hours of the day such as 02-05, or any"; return 1; }
}
v_soak() { case $1 in "" | *[!0-9]* | ?????*) ;; *) [ $((10#$1)) -le 720 ] && return 0 ;; esac; echo "a number of hours from 0 to 720"; return 1; }
v_stagger() { case $1 in "" | *[!0-9]* | ?????*) ;; *) [ $((10#$1)) -le 720 ] && return 0 ;; esac; echo "a number of minutes from 0 to 720"; return 1; }
update_settings() {
    local k d fn what v
    U_NOTE=''
    while read -r k d fn what; do
        v=$(conf_or "$k" "$d")
        "$fn" "$v" >/dev/null || { U_NOTE+=". The $what of automatic updates is set to \"$v\", which does not count: it has to be $("$fn" "$v")"; v=$d; }
        case $k in CHANNEL) U_CHANNEL=$v ;; WINDOW) U_WINDOW=$v ;; SOAK_HOURS) U_SOAK=$((10#$v)) ;; *) U_STAGGER=$((10#$v)) ;; esac
    done <<'LIST'
CHANNEL stable v_channel channel
WINDOW any v_window update window
SOAK_HOURS 24 v_soak waiting time
STAGGER_MIN 30 v_stagger time between servers
LIST
}
in_window() { # HOUR WINDOW
    [ "$2" = any ] && return 0
    local h=$((10#$1)) from=$((10#${2%-*})) to=$((10#${2#*-}))
    if [ $from -lt $to ]; then [ $h -ge $from ] && [ $h -lt $to ]; else [ $h -ge $from ] || [ $h -lt $to ]; fi
}

# Is this openfsd-update.service, which the timer starts? Anybody else who runs auto-update wants to see the settings, and
# not have the server restarted. Its name is in our control group, also with the units of older versions.
by_timer() { grep -qs '/openfsd-update\.service' "$OWN_CGROUP"; }

# auto-update: what the timer runs every hour. It always looks, and installs what there is when automatic updates are on
# and nothing speaks against it now; UPDATE_STATUS says what does.
cmd_auto_update() {
    local cur target at
    installed || return 0
    terrain_due # before the lock: it may take minutes, and nobody has to wait for it
    update_lock || { log "another update is running"; return 0; }
    auto_say() { upd_say "$1" "$2$U_NOTE"; log "auto-update: $2$U_NOTE"; }
    update_settle
    case $? in 0) ;; 2) return 0 ;; *) return 1 ;; esac
    cur=$(bin_version)
    update_look || { log "auto-update: $(conf_or UPDATE_STATUS "")"; return 0; }
    if [ "$(conf_or AUTO_UPDATE on)" != on ]; then log "auto-update: $(conf_or UPDATE_STATUS ""); automatic updates are off"; return 0; fi
    if ! ver_is_release "$cur"; then auto_say held "openfsd $cur was built from source, so it is not updated by itself. The newest release is $REL_TAG"; return 0; fi
    # now only what has been out long enough
    rel_look "$cur" "$U_CHANNEL" "$U_SOAK" || { auto_say "$REL_KIND" "$REL_WHY"; return 0; }
    target=$REL_TAG
    if ! in_window "$(date +%H)" "$U_WINDOW"; then auto_say held "openfsd $target is out; it is installed in the update window, $U_WINDOW h"; return 0; fi
    at=$((REL_PUB + (U_SOAK * 60 + $(fleet_order_index) * U_STAGGER) * 60))
    if [ "$(now)" -lt $at ]; then auto_say held "openfsd $target is out; this server's turn in the network is after $(when $at)"; return 0; fi
    if ! health; then auto_say held "openfsd $target is out; it is not installed while this server has a problem ($HEALTH)"; return 0; fi
    if in_cluster && ! cluster_caught_up; then auto_say held "openfsd $target is out; it is installed when the whole cluster is up to date ($CLUSTER_WHY)"; return 0; fi
    log "auto-update: installing $target"
    UPDATE_FORCE=0
    if update_to "$target"; then log "auto-update: updated to $target"; return 0; fi
    case $(conf_or UPDATE_KIND "") in undone) log "auto-update: $(upd_undone)" ;; *) auto_say held "openfsd $target is out; it could not be installed: $UPDATE_WHY. The next try is in an hour" ;; esac
    return 1
}

# ----------------------------------------------------------------------------
# Terrain
#
# The heights of the whole earth, so that hills block radio in the voice system
# (docs/install.md, "Terrain"). It does not change from release to release, so
# it is in no bundle: it is fetched once, from a GitHub release that holds
# nothing else, and stays beside the database, where updates and backups leave
# it alone. The server looks there by itself (find_terrain in src/main.c), also
# while it runs: nothing is restarted for it. Without it voice works over a
# smooth earth, so nothing here makes an installation or an update fail.
# ----------------------------------------------------------------------------

# What to fetch, and the SHA-256 of what has to be in it. Other data gets a new tag (tools/terrain-pack.sh, which
# reads these lines).
terrain_pin() {
    TERRAIN_TAG=terrain-1
    T_NAME=openfsd-terrain.bin.gz
    T_PACKED=76 # MB to fetch
    T_SIZE=102249504 # bytes unpacked
    T_SHA=c205e2d83e1fa3aa185e7395cbc6052b738fe6f06b60c2d99ac77f5a7c5c18fc
    T_SECONDS=600 # for one try of the download
}
terrain_is() { [ -f "$1" ] && [ "$(wc -c <"$1")" -eq "$T_SIZE" ] && [ "$(sha256_of "$1")" = "$T_SHA" ]; } # FILE
terrain_free_mb() { df -Pm "$1" 2>/dev/null | awk 'NR==2{print $4}'; }

# (root) Does our file belong on this server? T_AT is its path. 1: no, as voice or terrain is off, no clients come
# here, or the owner names a file or has one beside the program (that one wins).
terrain_wanted() {
    local db
    terrain_pin
    db=$(env_or OPENFSD_STORE "$(env_or OPENFSD_DB "$DATA/openfsd.db")")
    case $db in
    postgres://* | postgresql://* | pg:*) db=$DATA/ ;;
    /*) ;;
    *) db=$DATA/$db ;;
    esac
    T_AT=${db%/*}/terrain.bin
    [ "$(env_or OPENFSD_VOICE on)" = on ] && [ "$(env_or OPENFSD_V2_LISTEN on)" != off ] || return 1
    case $(node_role) in core | relay) return 1 ;; esac
    if is_witness; then return 1; fi
    [ "$(env_or OPENFSD_TERRAIN "$T_AT")" = "$T_AT" ] && [ ! -e "${BIN%/*}/terrain.bin" ]
}

# At most 15 minutes, whatever happens on the way: a new try starts in the first five only, and takes ten at most.
terrain_download() { # FILE
    curl -fsSL --connect-timeout 10 --speed-limit 20000 --speed-time 30 -m "$T_SECONDS" \
        --retry 2 --retry-delay 3 --retry-max-time 300 -o "$1" "$GH_DL/$TERRAIN_TAG/$T_NAME"
}

# (root) Fetch the terrain file if this server lacks it; with PACKED-FILE, take it from that instead of GitHub.
# 0: done, 3: nothing to do, 1: it did not work, and why is in the log, 4: another openfsdctl is at it. A subshell: its
# lock ends with it.
terrain_get() ( # [PACKED-FILE]
    gz=${1:-}
    no() {
        why="Hills do not block radio yet, because the terrain file $*. openfsdctl tries again in a day; to try now: sudo openfsdctl terrain"
        log "$why"
        [ ! -d "${RUN:-/nonexistent}" ] || printf '%s\n' "$why" >"$RUN/terrain-failed"
        exit 1
    }
    terrain_wanted && ! terrain_is "$T_AT" || exit 3
    install -d -m 0755 "$CACHE"
    exec 8>"$CACHE/terrain.lock"
    if have flock && ! flock -n 8; then log "another openfsdctl is fetching the terrain file"; exit 4; fi
    clean() { rm -f "$CACHE/terrain.gz"; as_svc rm -f "$T_AT.part"; }
    clean # what an attempt that was killed has left takes room, too
    trap clean EXIT
    need=$((T_PACKED + T_SIZE / 1000000 + 200)) # and some room for the server
    for d in "$CACHE" "${T_AT%/*}"; do
        free=$(terrain_free_mb "$d")
        [ "${free:-$need}" -ge "$need" ] || no "needs $need MB of free disk space, and $d has $free"
    done
    if [ -z "$gz" ]; then
        gz=$CACHE/terrain.gz
        log "fetching the terrain file ($T_PACKED MB)"
        terrain_download "$gz" || no "could not be downloaded"
    fi
    # written as the server's user: the folder is that user's. Never more than its size, whatever arrived
    gzip -dc "$gz" 2>/dev/null | head -c "$T_SIZE" | as_svc sh -c 'umask 077; cat >"$1"' sh "$T_AT.part"
    [ "${PIPESTATUS[2]}" = 0 ] || no "could not be written to ${T_AT%/*}"
    terrain_is "$T_AT.part" || no "arrived damaged"
    as_svc mv -f "$T_AT.part" "$T_AT" || no "could not be put in its place"
    log "terrain file: $T_AT. The server takes it within a minute, without a restart"
)

# After an update, and after a change of the settings: 0, or 3 when nothing changed. Never a failure, and never one of the
# steps that are undone when the user stops: what it follows is finished. openfsdctl.conf has notes for terrain_due:
# TERRAIN_STARTED=VERSION:ATTEMPTS from before each attempt, and once one came to its end TERRAIN_TRIED=VERSION, with
# TERRAIN_AGAIN=TIME when that was a bad one. After a KILL, Ctrl-C or a power cut there is only the first.
terrain_step() {
    local v rc=0
    v=$(bin_version)
    run_dir
    rm -f "$RUN/terrain-failed"
    KV_MODE=0640 as_root_kv set "$CONF" TERRAIN_STARTED "$v:$(($(terrain_started "$v") + 1))"
    root_fn terrain_get || rc=$?
    terrain_ended $rc
    [ $rc = 0 ] || return 3
}
terrain_ended() { # STATUS of terrain_get
    case $1 in
    0 | 3) KV_MODE=0640 as_root_kv unset "$CONF" TERRAIN_AGAIN ;;
    1) KV_MODE=0640 as_root_kv set "$CONF" TERRAIN_AGAIN $(($(now) + 86400)) ;;
    *) return 0 ;;
    esac
    KV_MODE=0640 as_root_kv set "$CONF" TERRAIN_TRIED "$(bin_version)"
}
terrain_started() { # VERSION -> how many attempts were started for it
    local s
    s=$(conf_or TERRAIN_STARTED "")
    [ "${s%:*}" = "$1" ] && [[ ${s##*:} =~ ^[0-9]{1,4}$ ]] && echo "$((10#${s##*:}))" || echo 0
}
# From the hourly check: until one attempt for this version came to its end, as an update is made by the openfsdctl from
# before it, which may not know of terrain, and the setup leaves it to this. A bad end: again a day later. Three are
# started at most: where each is killed (a time limit, too little memory) the download would go on every hour for ever.
terrain_due() {
    local v again
    systemctl is-active --quiet openfsd || return 0
    v=$(bin_version)
    if [ "$(conf_or TERRAIN_TRIED "")" = "$v" ]; then
        again=$(conf_or TERRAIN_AGAIN "")
        ! [[ $again =~ ^[0-9]{1,12}$ ]] || [ "$(now)" -lt "$again" ] || terrain_step || true
        return 0
    fi
    if [ "$(terrain_started "$v")" -lt 3 ]; then terrain_step || true; return 0; fi
    log "Hills do not block radio yet, because fetching the terrain file was cut short three times; the next update tries again, and so does: sudo openfsdctl terrain"
    KV_MODE=0640 as_root_kv unset "$CONF" TERRAIN_AGAIN
    KV_MODE=0640 as_root_kv set "$CONF" TERRAIN_TRIED "$v"
}
# After the setup: the hourly check fetches it, and is started now. Nobody waits for that before seeing the join link.
terrain_soon() {
    rm -f "$RUN/terrain-soon"
    [ "$HAS_SYSTEMD" = 1 ] && [ "$(root_fn terrain_need)" = yes ] || return 0
    as_root systemctl start --no-block openfsd-update.service >/dev/null 2>&1 && : >"$RUN/terrain-soon"
    return 0
}
# After cmd_set and cmd_unset, which leave in CHANGED what they changed and the server took: is there a file to fetch now?
terrain_chosen() {
    case " ${CHANGED:-} " in *" OPENFSD_VOICE "* | *" OPENFSD_TERRAIN "*) terrain_step ;; esac
    return 0
}
terrain_with() { "$@" || return 1; terrain_chosen; } # CMD...: both, as one step of the console
terrain_said() { # for scr_do: SAY, and what became of the terrain
    printf '%s' "$SAY"
    [ ! -s "$RUN/terrain-failed" ] || printf ' %s' "$(cat "$RUN/terrain-failed")"
}
# (root) For a manager: "yes" when this server lacks its file, "tried" when it could not fetch that itself either.
terrain_need() {
    terrain_wanted && ! terrain_is "$T_AT" || return 0
    if [ "$(conf_or TERRAIN_TRIED "")" = "$(bin_version)" ]; then echo tried; else echo yes; fi
}
# (root) At uninstall. By its contents: a file of the owner's own stays.
terrain_remove() {
    terrain_wanted
    if terrain_is "$T_AT"; then rm -f "$T_AT"; fi
}
cmd_terrain() { # [need | take PACKED-FILE]
    local rc
    installed || die "openfsd is not installed here"
    run_dir
    case ${1:-} in
    need) root_fn terrain_need; return ;;
    take) root_fn terrain_get "$2"; rc=$?; as_root rm -f "$2" ;;
    "") root_fn terrain_get; rc=$? ;;
    *) bad_use "unknown argument: $1" ;;
    esac
    terrain_ended $rc
    [ $rc != 4 ] || return 0
    [ $rc = 3 ] || return $rc
    log "nothing to do: the terrain file is here already, or this server uses none (OPENFSD_VOICE, OPENFSD_TERRAIN)"
}

# A packed copy on this machine, for servers that do not reach GitHub: made from this server's own file, or fetched.
terrain_packed() { # -> its path
    local dir=$CACHE gz at
    terrain_pin
    [ -w "$CACHE" ] || dir=${XDG_CACHE_HOME:-$HOME/.cache}/openfsd
    mkdir -p "$dir" || return 1
    gz=$dir/$T_NAME
    if [ "$(gzip -dc "$gz" 2>/dev/null | sha256_of -)" != "$T_SHA" ]; then
        at=$DATA/terrain.bin
        if installed && [ "$(as_root cat "$at" 2>/dev/null | sha256_of -)" = "$T_SHA" ]; then
            as_root cat "$at" | gzip -n >"$gz.part"
        else
            terrain_download "$gz.part"
        fi
        [ "$(gzip -dc "$gz.part" 2>/dev/null | sha256_of -)" = "$T_SHA" ] && mv -f "$gz.part" "$gz" || { rm -f "$gz.part"; return 1; }
    fi
    printf '%s\n' "$gz"
}
# Servers of the network get their files: by themselves, else from here, as with bundles. Never a failure.
fs_terrain() { # NAME...
    local n rc=3
    for n in "$@"; do
        grep -qxF -- "$n" "$RUN/left" 2>/dev/null || ! fs_terrain_one "$n" || rc=0
    done
    return $rc
}
fs_terrain_one() {
    local need gz to=$CACHE/terrain.pushed
    need=$(node_ctl "$1" terrain need 2>/dev/null)
    case $need in yes | tried) ;; *) return 3 ;; esac # it lacks none, or its openfsdctl does not know of terrain
    if [ "$need" = yes ] && node_ctl "$1" terrain; then return 0; fi
    [ "$1" != "$(fleet_self)" ] || return 3
    log "giving $1 the terrain file from here"
    gz=$(terrain_packed) && push_file "$(fleet_field "$1" 2)" "$gz" "$to" 0644 && node_ctl "$1" terrain take "$to" && return 0
    log "$1 has no terrain file yet, so hills do not block radio there; the next update of the network tries again"
    return 3
}
# After a change of the network that is finished: not one of its steps, for stopping one of those takes all of it back.
terrain_nodes() { # NAME...
    [ $# -gt 0 ] || return 0
    steps_reset
    step_add "See that $(printf '%s\n' "$@" | paste -sd, - | sed 's/,/, /g') $([ $# = 1 ] && echo has its terrain file || echo have their terrain files)" fs_terrain "$@"
    steps_run "Terrain" "Hills block radio on a server that has it." || true
}

# ----------------------------------------------------------------------------
# HTTP API (as a signed-in administrator)
#
# Calls go to API_NODE ("" = this machine) with the token and body passed on
# curl's stdin (never on a command line). Results: API_CODE and API_BODY.
# ----------------------------------------------------------------------------

API_TOKEN='' API_REFRESH='' API_EXP=0 API_NODE='' API_CID='' API_RATING='' API_NAME=''
api_raw() { # METHOD PATH [JSON]
    local m=$1 p=$2 body=${3:-} cfg base out
    API_CODE=000 API_BODY=''
    if [ -z "$API_NODE" ]; then base=$(http_base) || return 1; else base=$(fleet_fact "$API_NODE" http_base); fi
    cfg="url = $(curlq "$base$p")"$'\n'"request = $(curlq "$m")"$'\n'
    cfg+="header = \"Content-Type: application/json\""$'\n'
    [ -n "$API_TOKEN" ] && cfg+="header = $(curlq "Authorization: Bearer $API_TOKEN")"$'\n'
    [ -n "$body" ] && cfg+="data-binary = $(curlq "$body")"$'\n'
    cfg+="write-out = \"\\n%{http_code}\""$'\n'
    if [ -z "$API_NODE" ]; then
        out=$(printf '%s' "$cfg" | curl -sS -m 20 -K - 2>&1)
    else
        out=$(printf '%s' "$cfg" | node_ssh "$API_NODE" "curl -sS -m 20 -K -" 2>&1)
    fi
    API_CODE=${out##*$'\n'}
    API_BODY=${out%$'\n'*}
    [ "$API_CODE" -ge 200 ] 2>/dev/null && [ "$API_CODE" -lt 300 ]
}
api_err() { # why the last call did not work, for people
    local e
    e=$(jq -r '.err // empty' <<<"$API_BODY" 2>/dev/null)
    case $API_CODE:$e in
    2*) ;;
    401:*CID*) echo "Wrong CID or password." ;;
    401:*) echo "You are not signed in any more, so nothing was changed." ;;
    403:forbidden) echo "This account may not do that${API_CID:+: you are signed in as CID $API_CID$([ -z "$API_RATING" ] || echo " ($(rating_name "$API_RATING"))")}." ;;
    403:*suspended*) echo "This account is suspended or inactive, so it cannot sign in." ;;
    403:*"higher than your own"*) echo "Nobody can give a higher rating than their own." ;;
    403:*"equal or higher"*) echo "Only an administrator can do that to somebody with the same rating or a higher one." ;;
    400:*"delete yourself"*) echo "Nobody can delete the account they are signed in with." ;;
    400:*"too long"*) echo "That is too long." ;;
    400:*"invalid JSON"*) echo "The server cannot use one of these values. Perhaps it is too long." ;;
    400:*"not allowed"*) echo "The server does not take this value: a ':' or another character in it is not allowed here." ;;
    404:*allsign*) echo "They are not online any more." ;;
    404:*) echo "That is not there any more." ;;
    429:*) echo "Too many attempts. Wait a minute, then try again." ;;
    503:*) echo "The server is busy, or its database does not answer. Try again in a moment.${e:+ ($e)}" ;;
    [1-9]*:?*) echo "The server says: $e." ;;
    [1-9]*) echo "The server answered with an error ($API_CODE). The logs may say more." ;;
    *) echo "The server does not answer, so nothing was changed." ;;
    esac
}

api_login() { # CID PASSWORD
    local tok=$API_TOKEN
    API_TOKEN=''
    if ! api_raw POST /api/v1/auth/login "$(P=$2 jq -cn --argjson c "$1" '{cid:$c,password:env.P,remember_me:true}')"; then
        API_TOKEN=$tok
        return 1
    fi
    API_TOKEN=$(printf '%s' "$API_BODY" | jq -r '.data.access_token')
    API_REFRESH=$(printf '%s' "$API_BODY" | jq -r '.data.refresh_token')
    API_EXP=$(($(now) + 840))
    API_CID=$1
}
api_forget() { API_TOKEN='' API_REFRESH='' API_RATING='' API_NAME=''; } # signed out here; the CID stays as the next default
api_call() { # METHOD PATH [JSON]: refreshes the access token when it is due
    if [ -n "$API_REFRESH" ] && [ "$(now)" -ge "$API_EXP" ]; then
        local t=$API_TOKEN
        API_TOKEN=''
        if api_raw POST /api/v1/auth/refresh "$(P=$API_REFRESH jq -cn '{refresh_token:env.P}')"; then
            API_TOKEN=$(printf '%s' "$API_BODY" | jq -r '.data.access_token')
            API_EXP=$(($(now) + 840))
        else
            API_TOKEN=$t
        fi
    fi
    api_raw "$@"
}
api() { # METHOD PATH [JSON]: in the console, a sign-in that has expired is asked for again, and the call is made again
    api_call "$@" && return 0
    [ "$API_CODE" = 401 ] && [ "${UI_ACTIVE:-0}" = 1 ] && [ -n "$API_TOKEN" ] || return 1
    api_forget
    need_api "Your sign-in is not valid any more (it expired, the password was changed, or everyone was signed out)." || { API_CODE=401 API_BODY=''; return 1; }
    api_raw "$@"
}

# ----------------------------------------------------------------------------
# Fleet: the servers of one network, managed over SSH
#
# /etc/openfsd/fleet.conf lists them; every node keeps a copy and the one with
# the highest serial wins, so any node (or your own computer) can manage the
# network. Lines (tab-separated):
#
#   serial  N
#   network NAME
#   node    NAME SSH ROLE HOST EDGE_ID REGION CLUSTER_NODE CLUSTER_ROLE CLUSTER_ADDR V2_KEY CLUSTER_KEY
#
# ROLE: all, core, edge, relay or witness; "-" for an empty field. SSH is
# user@host[:port]; a user other than root needs passwordless sudo. Keys are
# public keys.
# ----------------------------------------------------------------------------

fleet_serial() { awk -F'\t' '$1=="serial"{print $2; f=1} END{if(!f)print 0}' "$FLEET" 2>/dev/null || echo 0; }
fleet_network() { awk -F'\t' '$1=="network"{print $2}' "$FLEET" 2>/dev/null; }
fleet_nodes() { awk -F'\t' 'BEGIN{OFS="\t"} $1=="node"{$1=""; sub(/^\t/,""); print}' "$FLEET" 2>/dev/null; }
fleet_count() { fleet_nodes | grep -c . ; }
fleet_field() { # NAME COLUMN(1-based after "node": 1 name 2 ssh 3 role 4 host 5 edge 6 region 7 cnode 8 crole 9 caddr 10 v2key 11 ckey)
    fleet_nodes | awk -F'\t' -v n="$1" -v c="$2" '$1==n{v=$c; if(v=="-")v=""; print v}'
}
fleet_sum() { fleet_nodes | LC_ALL=C sort | cksum | cut -d' ' -f1; } # the same on two servers: the same list
fleet_self() { cat "$ETC/node-name" 2>/dev/null; }

fleet_write() { # [HIGHEST-MEMBER-NUMBER]: writes stdin (node lines) as the new inventory, newer than every list we have seen
    local serial name s k m nodes gone
    nodes=$(cat)
    [ -n "$nodes" ] || [ "$(fleet_count)" = 0 ] || { log "the list of servers would be empty: it stays as it is"; return 1; }
    serial=$(fleet_serial)
    for k in "${!FACTS[@]}"; do
        case $k in *'|fleet_serial') s=${FACTS[$k]}; ! [ "${s:-0}" -gt "$serial" ] 2>/dev/null || serial=$s ;; esac
    done
    name=$(fleet_network)
    [ "${name:-openfsd}" != openfsd ] || name=$(conf_or SERVER_NAME openfsd) # the name people gave their server
    m=$(($(next_cluster_node) - 1))
    [ "${1:-0}" -le "$m" ] || m=$1
    gone=$(awk -F'\t' '$1=="gone"{print $2}' "$FLEET" 2>/dev/null)
    for k in ${FLEET_GONE:-}; do gone=$(list_add "$gone" "$k"); done
    for k in ${gone//,/ }; do ! grep -qF -- "$k" <<<"$nodes" || gone=$(list_del "$gone" "$k"); done
    {
        printf '# openfsd fleet (openfsdctl). The same on every node; the highest serial wins.\n'
        printf 'serial\t%s\nnetwork\t%s\nmembers\t%s\n' "$((serial + 1))" "$name" "$m"
        [ -z "$gone" ] || printf 'gone\t%s\n' "$gone"
        sed $'/^$/d;s/^/node\t/' <<<"$nodes"
    } | fleet_put
}
fleet_put() { # stdin: the whole list, in place of the one there. A full disk leaves the old one
    local new high
    new=$(cat) high=$(fleet_high)
    fleet_put_list "$new" || return 1
    [ "$(fleet_high)" -le "$high" ] || high=$(fleet_high)
    [ "$high" != "$(cat "$FLEET.members" 2>/dev/null || echo 0)" ] || return 0
    if [ "$FLEET" = "$ETC/fleet.conf" ]; then as_root tee "$FLEET.members" >/dev/null <<<"$high"; else echo "$high" >"$FLEET.members"; fi
    return 0
}
fleet_put_list() { # LIST
    local new=$1
    if [ "$FLEET" = "$ETC/fleet.conf" ]; then
        as_root install -d -m 0750 "$ETC" && printf '%s\n' "$new" | as_root tee "$FLEET.new" >/dev/null && as_root chmod 0640 "$FLEET.new" &&
            [ "$(as_root cat "$FLEET.new")" = "$new" ] && as_root mv -f "$FLEET.new" "$FLEET" && return 0
        as_root rm -f "$FLEET.new"
    else
        mkdir -p "$(dirname "$FLEET")" && (umask 077; printf '%s\n' "$new" >"$FLEET.new") && [ "$(cat "$FLEET.new")" = "$new" ] && mv -f "$FLEET.new" "$FLEET" && return 0
        rm -f "$FLEET.new"
    fi
    log "the list of servers could not be written: it is as it was before (is the disk full?)"
    return 1
}

# fleet_upsert NAME SSH ROLE HOST EDGE REGION CNODE CROLE CADDR V2KEY CKEY
fleet_upsert() {
    local line i a=("$@")
    for i in "${!a[@]}"; do [ -z "${a[$i]}" ] && a[$i]=-; done
    line=$(printf '%s\t' "${a[@]}")
    line=${line%$'\t'}
    { fleet_nodes | awk -F'\t' -v n="$1" '$1!=n'; printf '%s\n' "$line"; } | fleet_write
}
fleet_remove() { fleet_nodes | awk -F'\t' -v n="$1" '$1!=n' | fleet_write; }
fleet_set_field() { # NAME COLUMN VALUE
    fleet_nodes | awk -F'\t' -v n="$1" -v c="$2" -v v="${3:--}" 'BEGIN{OFS="\t"} $1==n{$c=v} {print}' | fleet_write
}

# ---- reaching nodes ----------------------------------------------------------

# SSH_QUICK=1 is for questions somebody waits for: a server that is off is given up after a few seconds, not a minute.
ssh_args() { # TARGET -> arguments for ssh (in SSH_ARGS) and the host (SSH_DEST)
    local t=$1 port=''
    case $t in
    *@\[*\]:*) port=${t##*:}; t=${t%:*} ;;
    *@*:*) port=${t##*:}; t=${t%:*} ;;
    esac
    [ -d "$HOME/.ssh" ] || mkdir -m 0700 "$HOME/.ssh" 2>/dev/null
    SSH_ARGS=(-o BatchMode=yes -o ConnectTimeout=$((${SSH_QUICK:-0} ? 4 : 10)) -o ServerAliveInterval=5 -o ServerAliveCountMax=3
        -o StrictHostKeyChecking=accept-new -o ControlMaster=auto -o "ControlPath=$HOME/.ssh/openfsdctl-%C"
        -o ControlPersist=120)
    [ -n "$port" ] && SSH_ARGS+=(-p "$port")
    [ -n "${OPENFSD_SSH_KEY:-}" ] && SSH_ARGS+=(-i "$OPENFSD_SSH_KEY")
    SSH_DEST=$t
}
ssh_sudo() { case ${1%%@*} in root | "$1") echo "" ;; *) echo "sudo -n " ;; esac; }

# own_group CMD...: in a step (IN_STEP) as a group of processes of its own. Ctrl-C and a lost terminal go to the whole group
# in front, and an ssh that uses a shared connection ends then with status 255 even where signals are ignored: the step
# would count as failed, and be undone, while its command goes on over there. (Not with setsid: macOS has none.)
own_group() {
    local m=''
    [ "${IN_STEP:-0}" = 1 ] || { "$@"; return; }
    case $- in *m*) m=1 ;; esac
    set -m
    "$@" <&0 &
    [ -n "$m" ] || set +m
    wait $!
}

# ssh_to TARGET CMD: run a shell command on TARGET as root. Keep its errors in a file, never in $(... 2>&1): the
# connection that ssh leaves open for the next command holds on to that pipe for two minutes.
ssh_to() {
    local -a limit=()
    ssh_args "$1"
    if [ "${SSH_QUICK:-0}" = 1 ] && have timeout; then limit=(timeout 8); fi
    own_group "${limit[@]}" ssh "${SSH_ARGS[@]}" "$SSH_DEST" "$(ssh_sudo "$1")bash -c $(printf '%q' "$2")"
}

# ssh_why TARGET ERRORS: what ssh meant, for people. SSH_KIND: key, changed, sudo, name, away or other. SSH_SHORT: a few
# words for a table. SSH_WHY: a sentence. SSH_FIX: what to do, one line of text each (may be empty).
ssh_why() {
    local e=${2//$'\r'/} h user
    ssh_args "$1"
    h=${SSH_DEST#*@} user=${SSH_DEST%@*}
    [ "$user" != "$SSH_DEST" ] || user=$(id -un)
    SSH_FIX=''
    case $e in
    *"HOST IDENTIFICATION HAS CHANGED"* | *"Host key verification failed"* | *"Host key for "*" has changed"*)
        SSH_KIND=changed SSH_SHORT="another machine at its address?"
        SSH_WHY="The machine at $h is not the one that was there before (its SSH host key is another one). Either it was installed again, or somebody else answers at this address."
        SSH_FIX="If you installed it again, forget the old key, then try once more:"$'\n'"  ssh-keygen -R $(ssh_known_as "$1")"
        ;;
    *"Permission denied ("* | *"Too many authentication failures"* | *"no such identity"*)
        SSH_KIND=key SSH_SHORT="does not accept our SSH key"
        SSH_WHY="$h does not accept the SSH key of this machine for the user $user."
        SSH_FIX=$(ssh_key_fix "$1" "$user")
        ;;
    *"a password is required"* | *"a terminal is required"* | *"must have a tty"* | *"not in the sudoers"* | *"not allowed to execute"*)
        SSH_KIND=sudo SSH_SHORT="sudo wants a password"
        SSH_WHY="The login on $h works, but $user may use sudo only with a password, and nobody is there to type it."
        SSH_FIX="Use root@$h instead, or allow it there:"$'\n'"  echo '$user ALL=(ALL) NOPASSWD: ALL' | sudo tee /etc/sudoers.d/openfsdctl"
        ;;
    *"sudo: not found"* | *"sudo: command not found"*)
        SSH_KIND=sudo SSH_SHORT="sudo is missing there"
        SSH_WHY="$user is not root on $h, and sudo is not installed there. Use root@$h instead."
        ;;
    *"bash: not found"* | *"bash: command not found"*) SSH_KIND=other SSH_SHORT="bash is missing there" SSH_WHY="$h has no bash, which openfsdctl needs there." ;;
    *"Could not resolve hostname"* | *"ame or service not known"*) SSH_KIND=name SSH_SHORT="address not found" SSH_WHY="There is no machine called $h: check the spelling." ;;
    *"Connection refused"*) SSH_KIND=away SSH_SHORT="SSH is refused" SSH_WHY="$h is there, but nothing answers to SSH (is sshd running, and is it another port? USER@HOST:PORT)." ;;
    *"No route to host"* | *"Network is unreachable"*) SSH_KIND=away SSH_SHORT="no answer" SSH_WHY="There is no way to $h from here (no route to it): is it switched on, and is the address right?" ;;
    '' | *"timed out"* | *"not responding"* | *"onnection closed"* | *"onnection reset"* | *"roken pipe"*)
        SSH_KIND=away SSH_SHORT="no answer"
        SSH_WHY="$h does not answer: it is off, or a firewall between here and there stops SSH."
        ;;
    *"openfsdctl: No such file"* | *"openfsdctl: not found"*) SSH_KIND=other SSH_SHORT="openfsdctl is missing there" SSH_WHY="openfsdctl is not installed on $h any more." ;;
    *)
        SSH_KIND=other SSH_WHY=$(printf '%s\n' "$e" | sed '/^[[:space:]]*$/d' | tail -n 1)
        SSH_SHORT=$SSH_WHY
        ;;
    esac
}
ssh_known_as() { # TARGET: how known_hosts calls it
    local t=${1#*@} port=22
    case $t in \[*\]:*) port=${t##*:} t=${t%:*} t=${t#[} t=${t%]} ;; \[*\]) t=${t#[} t=${t%]} ;; *:*:*) ;; *:*) port=${t##*:} t=${t%:*} ;; esac
    if [ "$port" = 22 ]; then printf '%s' "$t"; else printf "'[%s]:%s'" "$t" "$port"; fi
}
ssh_pubkey() { # the file with the public key this machine shows to others; status 1 when it has none
    local f
    for f in ${OPENFSD_SSH_KEY:+"$OPENFSD_SSH_KEY.pub"} "$HOME"/.ssh/id_{ed25519,ecdsa,rsa}.pub; do [ -s "$f" ] && { printf '%s\n' "$f"; return 0; }; done
    return 1
}
ssh_key_fix() { # TARGET USER: how its key gets there
    local f home=/home/$2 port=''
    [ "$2" != root ] || home=/root
    if ! f=$(ssh_pubkey); then
        printf 'This machine has no SSH key yet. Make one, then try again:\n  ssh-keygen -t ed25519\n'
        return
    fi
    case $1 in *@*:*[0-9]) port=" -p ${1##*:}" ;; esac
    printf 'With its password once:\n  ssh-copy-id -i %s%s %s\n' "$f" "$port" "$SSH_DEST"
    printf 'Or add this line to %s/.ssh/authorized_keys there:\n  %s\n' "$home" "$(cat "$f")"
}

# How this computer logs in at a server: with an address of its own (fleet connect: a name from its SSH settings, say, that
# the servers do not know), or else with the one in the list. These are in a file of their own, by the servers' public
# keys, which no list from another server replaces and nobody else gets.
fleet_ssh() { # NAME
    local k t=''
    if [ -s "$FLEET.here" ]; then
        k=$(fleet_field "$1" 10)
        t=$(awk -F'\t' -v k="${k:-$1}" '$1==k{print $2; exit}' "$FLEET.here")
    fi
    [ -n "$t" ] || t=$(fleet_field "$1" 2)
    printf '%s' "$t"
}
fleet_ssh_here() { # NAME [TARGET]: from now on, on this computer; without TARGET as in the list
    local k old
    k=$(fleet_field "$1" 10) old=$(cat "$FLEET.here" 2>/dev/null)
    [ -n "$old${2:-}" ] || return 0
    { awk -F'\t' -v k="${k:-$1}" 'NF && $1!=k' <<<"$old"; [ -z "${2:-}" ] || printf '%s\t%s\n' "${k:-$1}" "$2"; } >"$FLEET.here.new" && mv -f "$FLEET.here.new" "$FLEET.here" && return 0
    rm -f "$FLEET.here.new"
    log "the address of $1 could not be written down (is the disk full?)"
    return 1
}
fs_note_ssh() { fleet_set_field "$1" 2 "$2" && fleet_ssh_here "$1"; } # NAME TARGET

# node_ssh NAME CMD: as ssh_to, by inventory name; this node itself runs it here.
node_ssh() {
    if [ "$1" = "$(fleet_self)" ] || [ "$1" = local ]; then
        as_root bash -c "$2"
        return
    fi
    local t
    t=$(fleet_ssh "$1")
    [ -n "$t" ] || { log "no SSH address for $1"; return 1; }
    ssh_to "$t" "$2"
}

# node_ctl NAME ARGS...: run `openfsdctl ARGS` on a node.
node_ctl() {
    local n=$1 q
    shift
    q=$(printf '%q ' "$@")
    node_ssh "$n" "OPENFSD_CTL_CALLER=1 $CTL $q"
}
target_ctl() { # TARGET ARGS... (a machine not in the inventory yet)
    local t=$1 q
    shift
    q=$(printf '%q ' "$@")
    ssh_to "$t" "OPENFSD_CTL_CALLER=1 $CTL $q"
}

# Copy a local file to TARGET as root (PATH there); checks its sha256.
push_file() { # TARGET LOCAL REMOTE MODE
    local want got
    want=$(sha256_of "$2")
    ssh_args "$1"
    own_group ssh "${SSH_ARGS[@]}" "$SSH_DEST" "$(ssh_sudo "$1")bash -c $(printf '%q' "cat > $3.part && chmod $4 $3.part && mv -f $3.part $3")" <"$2" || return 1
    got=$(ssh_to "$1" "sha256sum $3 | cut -d' ' -f1")
    [ "$want" = "$got" ] || { log "copy of $2 to $1 is damaged"; return 1; }
}

self_script() { self_file || { [ -f "$CTL" ] && echo "$CTL"; }; }

# Make sure TARGET has openfsdctl with our interface (or newer).
push_ctl() {
    local t=$1 theirs me
    me=$(self_script) || return 1
    theirs=$(ssh_to "$t" "sed -n 's/^    CTL_PROTO=\\([0-9]*\\).*/\\1/p' $CTL 2>/dev/null | head -n1")
    if [ -n "$theirs" ] && [ "$theirs" -gt "$CTL_PROTO" ]; then
        log "$t has a newer openfsdctl (interface $theirs > $CTL_PROTO): update this one first"
        return 1
    fi
    [ "$theirs" = "$CTL_PROTO" ] && [ -z "${FORCE_PUSH:-}" ] && return 0
    ssh_to "$t" "install -d -m 0755 /usr/local/bin" && push_file "$t" "$me" "$CTL" 0755
}

# ---- bundles -------------------------------------------------------------------

# A bundle of what is installed here (binary, script, unit, tools).
bundle_make() { # OUT (bundle_for runs it as root on its own: it may use only the functions named there)
    local out=$1 d rc
    d=$(mktemp -d) && mkdir "$d/openfsd" || return 1
    cp -p "$BIN" "$d/openfsd/openfsd"
    cp -p "$(self_script)" "$d/openfsd/install.sh"
    cp -p "$UNIT" "$d/openfsd/openfsd.service"
    [ -f "$SHARE/legacy-export.sh" ] && cp -p "$SHARE/legacy-export.sh" "$d/openfsd/"
    bin_version >"$d/openfsd/VERSION"
    # (after a rollback the one there is of the other version)
    ! grep -qF "\"version\":\"$(bin_version)\"" "$SHARE/release.json" 2>/dev/null || cp -p "$SHARE/release.json" "$d/openfsd/"
    tar -czf "$out" -C "$d" openfsd
    rc=$?
    rm -rf "$d"
    [ $rc = 0 ] || { rm -f "$out"; return 1; }
    printf '%s\n' "$out"
}
cmd_bundle() { # [FILE]
    local a out=''
    for a in "$@"; do
        case $a in -*) bad_use "unknown option: $a" ;; esac
        [ -z "$out" ] || bad_use "one FILE, please"
        out=$a
    done
    out=${out:-/tmp/openfsd-$(bin_version)-linux-$ARCH.tar.gz}
    [ -d "$(dirname -- "$out")" ] || wrong "there is no folder $(dirname -- "$out")"
    [ ! -d "$out" ] || wrong "$out is a folder; give the name of a file"
    bundle_make "$out" || die "$out could not be written: is the disk full?"
    log "to install it on another machine, copy the file there and run: tar -xzf $(basename -- "$out") && sudo bash openfsd/install.sh install --bundle $(basename -- "$out")"
}

# bundle_for VERSION ARCH: a bundle to give a node (prints its path). A
# release comes from GitHub (checked); the version running here is bundled
# from this machine when the architecture matches.
bundle_for() {
    local ver=$1 tarch=$2 cdir
    cdir=$CACHE
    [ -w "$CACHE" ] 2>/dev/null || cdir=${XDG_CACHE_HOME:-$HOME/.cache}/openfsd
    mkdir -p "$cdir/$ver" 2>/dev/null || as_root install -d -m 0755 "$cdir/$ver"
    if [ -f "$cdir/$ver/openfsd-linux-$tarch.tar.gz" ]; then printf '%s\n' "$cdir/$ver/openfsd-linux-$tarch.tar.gz"; return 0; fi
    if installed && [ "$(bin_version)" = "$ver" ] && [ "$tarch" = "$ARCH" ]; then
        as_root bash -c "$(declare -f bundle_make bin_version new_bin self_file self_script); BIN=$BIN CTL=$CTL UNIT=$UNIT SHARE=$SHARE ARCH=$ARCH; bundle_make $cdir/$ver/openfsd-linux-$tarch.tar.gz" >/dev/null || return 1
        printf '%s\n' "$cdir/$ver/openfsd-linux-$tarch.tar.gz"
        return 0
    fi
    if ver_is_release "$ver" && rel_fetch "$ver" "$tarch" "$cdir/$ver"; then return 0; fi
    # a build that is no release, or no way to GitHub: a server that runs it can give it away
    local n
    for n in $(fleet_names); do
        [ "$(fleet_fact "$n" version)|$(fleet_fact "$n" arch)|$(fleet_fact "$n" unreachable)" = "$ver|$tarch|" ] || continue
        node_ctl "$n" bundle "$CACHE/for-manager.tar.gz" >/dev/null && node_ssh "$n" "cat $CACHE/for-manager.tar.gz && rm -f $CACHE/for-manager.tar.gz" >"$cdir/$ver/part" &&
            mv "$cdir/$ver/part" "$cdir/$ver/openfsd-linux-$tarch.tar.gz" && { printf '%s\n' "$cdir/$ver/openfsd-linux-$tarch.tar.gz"; return 0; }
        rm -f "$cdir/$ver/part"
    done
    log "no openfsd $ver for $tarch: it is no release, and no server of that kind runs it"
    return 1
}

fleet_version() { # the version the fleet should run: this node's, else the newest one a server runs
    local n v best=''
    if installed; then bin_version; return; fi
    for n in $(fleet_names); do
        v=$(fleet_fact "$n" version)
        [ -n "$v" ] || v=$(SSH_QUICK=1 node_ctl "$n" version 2>/dev/null </dev/null)
        [ -z "$v" ] || { [ -n "$best" ] && ! ver_lt "$best" "$v"; } || best=$v
    done
    printf '%s\n' "$best"
}

# ---- facts ---------------------------------------------------------------------

# FACTS[name|key]: what each server said about itself last. `facts` gives the keys; added here: unreachable=1 when it did
# not answer this time (the other facts are then those of its last answer), short, why and fix (ssh_why), and seen, when
# it last answered. The last answers are kept in files, so that a server that is off still has a version and a past.
#
# fleet_ask starts asking and returns at once; fleet_heard takes in what has come (status 1: nothing new; ASK_OPEN: how
# many answers are still out). fleet_refresh asks and waits.
declare -A FACTS ASK_PID 2>/dev/null
ASK_OPEN=0
fleet_seen_dir() {
    if [ "$FLEET" = "$ETC/fleet.conf" ] && [ "$(id -u)" = 0 ]; then printf '%s' "$CACHE/servers"; else printf '%s' "${XDG_CACHE_HOME:-$HOME/.cache}/openfsd/servers"; fi
}
fleet_names() { fleet_nodes | cut -f1; }
fleet_ask() { # [NAME...]: default all
    local n
    run_dir
    [ -d "$RUN/ask" ] || { mkdir "$RUN/ask"; ASK_PID=(); }
    [ $# -gt 0 ] || { mapfile -t ASK_NAMES < <(fleet_names); set -- "${ASK_NAMES[@]}"; }
    for n in "$@"; do
        [ -z "${ASK_PID[$n]:-}" ] || continue # it has not answered the last question yet
        rm -f "$RUN/ask/$n.rc"
        (
            SSH_QUICK=1
            node_ctl "$n" facts >"$RUN/ask/$n" 2>"$RUN/ask/$n.err" </dev/null
            echo $? >"$RUN/ask/$n.rc"
        ) 2>/dev/null &
        ASK_PID[$n]=$!
    done
    ASK_OPEN=${#ASK_PID[@]}
}
# What each server said last is what the screen starts with ("old"), until it answers.
fleet_recall() {
    local n d
    d=$(fleet_seen_dir)
    for n in $(fleet_names); do
        [ -z "${FACTS[$n|ctl_proto]:-}${FACTS[$n|unreachable]:-}" ] && [ -r "$d/$n" ] || continue
        facts_read "$n" <"$d/$n"
        FACTS["$n|old"]=1
    done
}
fleet_heard() {
    local n new=1
    [ -d "${RUN:-}/ask" ] || ASK_PID=() # another operation has begun (run_dir new)
    for n in "${!ASK_PID[@]}"; do
        [ -s "$RUN/ask/$n.rc" ] || ! kill -0 "${ASK_PID[$n]}" 2>/dev/null || continue
        facts_take "$n"
        unset "ASK_PID[$n]"
        new=0
    done
    ASK_OPEN=${#ASK_PID[@]}
    return $new
}
fleet_refresh() { # [NAME...]
    local n i=0
    fleet_ask "$@"
    [ $# -gt 0 ] || FACTS=()
    while :; do
        fleet_heard
        [ "$ASK_OPEN" -gt 0 ] || return 0
        if [ "${UI_ACTIVE:-0}" = 1 ]; then
            i=$((i + 1))
            UI_BODY=("" "  $C_ACC${G_SPIN[i % ${#G_SPIN[@]}]}$C_0 Asking the servers how they are$G_ELL") UI_HINT="waiting for $(printf '%s, ' "${!ASK_PID[@]}" | sed 's/, $//')"
            ui_draw
            ui_key 0.12 || true
        else
            for n in "${ASK_PID[@]}"; do wait "$n" 2>/dev/null; done
        fi
    done
}
facts_read() { # NAME < facts
    local k v
    while IFS='=' read -r k v; do [ -z "$k" ] || FACTS["$1|$k"]=$v; done
}
facts_take() { # NAME: its answer is in $RUN/ask
    local n=$1 k f=$RUN/ask/$1 old seen
    old=$(fleet_seen_dir)/$n
    for k in "${!FACTS[@]}"; do case $k in "$n|"*) unset "FACTS[$k]" ;; esac; done
    if grep -q '^ctl_proto=' "$f" 2>/dev/null; then
        facts_read "$n" <"$f"
        seen=$(now)
        FACTS["$n|seen"]=$seen
        (umask 077; mkdir -p "${old%/*}" && { cat "$f"; echo "seen=$seen"; } >"$old") 2>/dev/null
        return
    fi
    [ ! -r "$old" ] || facts_read "$n" <"$old"
    ssh_why "$(fleet_ssh "$n")" "$(cat "$f.err" 2>/dev/null)"
    FACTS["$n|unreachable"]=1 FACTS["$n|healthy"]=0 FACTS["$n|health"]=$SSH_SHORT
    FACTS["$n|short"]=$SSH_SHORT FACTS["$n|why"]=$SSH_WHY FACTS["$n|fix"]=$SSH_FIX FACTS["$n|kind"]=$SSH_KIND
}
fleet_fact() { printf '%s' "${FACTS["$1|$2"]:-}"; }
# Does it answer to SSH now? Asked twice when it did a moment ago: one lost packet is not a server that is off.
node_there() { # NAME
    [ "$1" = "$(fleet_self)" ] && return 0
    (SSH_QUICK=1; node_ssh "$1" true || { [ "$(fleet_fact "$1" unreachable)" != 1 ] && sleep 1 && node_ssh "$1" true; }) </dev/null >/dev/null 2>&1
}
# target_look TARGET: what is on that machine? This script runs there once from a temporary file, so that nothing has to
# be installed to know. TF[]: its facts, public_ip, own_data (a database of its own), and mark, which tells two machines
# apart also when one was copied from the other.
declare -A TF 2>/dev/null
machine_mark() { printf '%s/%s/%s' "$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)" "$(hostname 2>/dev/null)" "$(primary_ip)"; }
target_ask() { # TARGET: the lines for facts_target
    local me
    me=$(self_script) || { log "openfsdctl cannot find its own file"; return 1; }
    {
        cat "$me"
        printf '\nOPENFSD_NO_IP_LOOKUP=%q\n' "${OPENFSD_NO_IP_LOOKUP:-}"
        # shellcheck disable=SC2016 # for the other machine
        echo 'ctl_consts; sys_detect; cmd_facts; echo "mark=$(machine_mark)"; echo "public_ip=$(public_ip)"
            [ ! -s "$(env_or OPENFSD_DB "$DATA/openfsd.db")" ] || echo own_data=1'
    } | ssh_to "$1" 'f=$(mktemp) && cat >"$f" && OPENFSDCTL_SOURCE_ONLY=1 OPENFSD_CTL_CALLER=1 bash "$f"; rm -f "$f"'
}
facts_target() { # < facts
    local k v
    TF=()
    while IFS='=' read -r k v; do [ -z "$k" ] || TF[$k]=$v; done
    [ -n "${TF[ctl_proto]:-}" ]
}

# May the machine in TF join as NAME with ROLE? VET_NO: why not. VET_ASK: what to ask first, because something is there.
v_node() { case $1 in "" | [!A-Za-z0-9]* | *[!A-Za-z0-9._-]*) echo "a short name of letters, digits, dots and dashes"; return 1 ;; esac; [ ${#1} -le 40 ] || { echo "40 characters at most"; return 1; }; }
group_ours() { # is the machine in TF a member of our own group? Its name does not say it: two networks can have the same one
    local mine p
    mine=$( (fleet_nodes | awk -F'\t' '$11!="-"{print $11}'; ! in_cluster || env_or OPENFSD_CLUSTER_PEERS "" | tr ',' '\n' | sed 's/^[^#]*#//;s,/.*,,') | grep .)
    for p in "${TF[cluster_key]:-}" $(tr ',' '\n' <<<"${TF[cluster_peers]:-}" | sed 's/^[^#]*#//;s,/.*,,'); do
        [ -n "$p" ] && grep -qxF -- "$p" <<<"$mine" && return 0
    done
    return 1
}
fleet_vet() { # NAME ROLE
    local n k=${TF[v2_key]:-} v why
    VET_NO='' VET_ASK='' VET_GHOST=''
    if ! why=$(v_node "$1"); then VET_NO="\"$1\" cannot be its name: it takes $why."
    elif [ "${TF[systemd]:-0}" != 1 ]; then VET_NO="That machine (${TF[os]:-unknown system}) has no systemd, which starts openfsd: it takes an ordinary Linux such as Debian, Ubuntu or Fedora."
    elif installed && [ "${TF[mark]:-}" = "$(machine_mark)" ]; then VET_NO="That is this server itself. Another machine is needed."
    elif [ -n "$k" ] && n=$(fleet_nodes | awk -F'\t' -v k="$k" '$10==k{print $1}') && [ -n "$n" ]; then
        VET_NO="That machine is in the network already: it is $n. Its address, name and region are changed with: openfsdctl fleet edit $n. To give it another role, take it out first: openfsdctl fleet remove $n"
    elif [ -n "$(fleet_field "$1" 1)" ]; then VET_NO="There is a server called $1 in the network already ($(fleet_field "$1" 2)). Give this one another name."
    fi
    [ -z "$VET_NO" ] || return 1
    [ "${TF[installed]:-0}" = 1 ] || return 0
    v=$(fleet_version)
    if ver_is_release "$v" && ver_is_release "${TF[version]:-}" && ver_lt "$v" "${TF[version]}"; then
        VET_NO="openfsd ${TF[version]} is installed there, which is newer than $v here. Update the network first (openfsdctl fleet update), or take openfsd off that machine (openfsdctl uninstall)."
        return 1
    fi
    if [ "${TF[active]:-}" = active ]; then
        k=${TF[cluster_id]:-}
        if [ -n "$k" ] && group_ours; then
            # an addition that did not finish: it has the network's own data
            case $2 in voter | witness | spare) return 0 ;; esac
            VET_GHOST=$(tr ',' '\n' <<<"${TF[cluster_members]:-}" | awk -F= -v i="${TF[cluster_node]:-}" '$1==i{print $2}')
            VET_ASK="openfsd runs there already, as a member of the core of this network: adding it as one did not finish. It is taken out of the core first."
            return 0
        fi
        VET_ASK="openfsd runs there already, $(case ${k:+group}${TF[role]:-all} in group*) echo "as a member of the group \"$k\"" ;; edge | relay) echo "as the ${TF[role]} of a network" ;; *) echo "as a server of its own" ;; esac)$([ "${TF[fsd_clients]:-0}" = 0 ] || echo " with ${TF[fsd_clients]} clients online")."
    elif [ "${TF[own_data]:-}" = 1 ] && [ "${TF[role]:-all}" = all ]; then VET_ASK="There is an openfsd there already that is stopped, with accounts of its own."
    fi
    [ -z "$VET_ASK" ] || VET_ASK+=" In this network it uses the accounts of this network: its own accounts and settings are out of use then (the files stay there)$([ "${TF[active]:-}" != active ] || [ "${TF[fsd_clients]:-0}" = 0 ] || echo ", and the clients are disconnected")."
}

fleet_cores() { fleet_nodes | awk -F'\t' '$3=="all"||$3=="core"{print $1}'; }
fleet_edges() { fleet_nodes | awk -F'\t' '$3=="edge"||$3=="relay"{print $1}'; }
fleet_members() { fleet_nodes | awk -F'\t' '$7!="-"&&$7!=""{print $1}'; }
fleet_has_cluster() { [ -n "$(fleet_members)" ]; }
fleet_edge_keys() { fleet_nodes | awk -F'\t' '($3=="edge"||$3=="relay")&&$10!="-"{print $10}' | paste -sd, -; }
fleet_peers() {
    fleet_nodes | awk -F'\t' '$7!="-"&&$7!=""{r=($8=="voter"||$8=="-")?"":"/"$8; print $7"@"$9"#"$11 r}' | paste -sd, -
}
fleet_core_links() { # comma-separated join links of the core nodes, in order; also of one that is off
    local n l host key port out=''
    for n in $(fleet_cores); do
        l=$(fleet_fact "$n" join_link)
        [ -n "$l" ] || l=$(SSH_QUICK=1 node_ctl "$n" link 2>/dev/null </dev/null)
        if [ -z "$l" ]; then
            host=$(fleet_field "$n" 4) key=$(fleet_field "$n" 10) port=$(fleet_fact "$n" v2_listen)
            [ -z "$host" ] || [ -z "$key" ] || l="openfsd://$host:${port:+${port##*:}}#$key"
            [ -n "$port" ] || l=${l/:#/:6810#}
        fi
        [ -n "$l" ] && out=${out:+$out,}$l
    done
    printf '%s' "$out"
}
# Every server but a witness has an edge number, core members too, and no two may have the same: the core refuses the
# second one. The number a server really uses comes from the server when it was asked, else from the list. (A member's
# own number in the group is something else.)
fleet_numbers() { # NUMBER NAME ROLE of every server that has one
    local n role num cnode
    while IFS=$'\t' read -r n _ role _ num _ cnode _; do
        [ "$role" != witness ] || continue
        [ -z "$(fleet_fact "$n" edge_id)" ] || num=$(fleet_fact "$n" edge_id)
        [ "$num" != - ] || num=${cnode#-}
        [ -z "$num" ] || printf '%s\t%s\t%s\n' "$num" "$n" "$role"
    done < <(fleet_nodes)
}
next_edge_id() { # [N]: the Nth number nobody has (default: the first)
    { fleet_numbers; fleet_nodes | awk -F'\t' '{print $5; print $7}'; } | awk -v n="${1:-1}" 'BEGIN{m=1} $1+0>m{m=$1+0} END{print m+n}'
}
# Servers that need another number, because one before them has theirs: an edge rather than a core member.
fleet_clashes() { # NUMBER NAME OTHER-NAME
    fleet_numbers | awk -F'\t' '{print ($3=="edge"||$3=="relay") "\t" $0}' | sort -s -n -k1,1 |
        awk -F'\t' '$2 in who{print $2 "\t" $3 "\t" who[$2]; next} {who[$2]=$3}'
}
fs_renumber() { # NAME NUMBER
    node_ctl "$1" set OPENFSD_EDGE_ID="$2" && fleet_set_field "$1" 5 "$2"
}
# A member's number is never used again, not even that of one that left: the list keeps the highest there was.
group_ids() { # NAME: "ID IP:PORT CONNECTED" of every member of the group, as NAME sees it. Status 1: it cannot be asked
    local j
    j=$(node_ctl "$1" cluster status --node "$(fleet_field "$1" 7)" 2>/dev/null) && [ -n "$j" ] || return 1
    jq -r '.members[] | "\(.id) \(.addr // "-") \(.connected // false)"' <<<"$j"
}
fs_claim_member() { # NUMBER: from now on it is taken, whatever comes of it
    fleet_nodes | fleet_write "$1" || return 1
    fleet_push || [ $? = 3 ]
}
# The number of a member is never given out twice: a new member would look for the old one behind it, and never find the
# group. The list has the highest one, and a file beside it, because an older openfsdctl drops what it does not know.
fleet_high() { # the highest number that was given out, as far as is known here
    { cat "$FLEET.members" 2>/dev/null; awk -F'\t' '$1=="members"{print $2}' "$FLEET" 2>/dev/null; fleet_nodes | cut -f7; } | awk 'BEGIN{m=0} $1+0>m{m=$1+0} END{print m}'
}
next_cluster_node() {
    { fleet_high; for k in "${!FACTS[@]}"; do case $k in *'|cluster_high') echo "${FACTS[$k]}" ;; esac; done; } | awk 'BEGIN{m=0} $1+0>m{m=$1+0} END{print m+1}'
}

# Copy the inventory to every node. Status 3 when some did not get it: they do with the next sync, or the next change.
fleet_push() {
    local n s newer=''
    local -a names pids=()
    run_dir
    cat "$FLEET" >"$RUN/list" || return 1
    mapfile -t names < <(fleet_names | grep -vxF -- "$(fleet_self || true)")
    for n in "${names[@]}"; do
        (SSH_QUICK=1 node_ssh "$n" "$CTL fleet-receive" <"$RUN/list" >"$RUN/gets.$n" 2>/dev/null && mv "$RUN/gets.$n" "$RUN/got.$n") &
        pids+=($!)
    done
    for n in "${pids[@]}"; do wait "$n"; done
    pids=()
    for n in "${names[@]}"; do
        [ -e "$RUN/got.$n" ] || { pids+=("$n"); continue; }
        s=$(sed -n 's/^fleet_serial=//p' "$RUN/got.$n") # an older openfsdctl says nothing: then what it said before
        if [ "${s:-$(fleet_fact "$n" fleet_serial)}" -gt "$(fleet_serial)" ] 2>/dev/null; then newer+=", $n"
        elif [ -n "$s" ]; then FACTS["$n|fleet_serial"]=$s FACTS["$n|fleet_sum"]=$(sed -n 's/^fleet_sum=//p' "$RUN/got.$n"); fi
        rm -f "$RUN/got.$n"
    done
    [ -z "$newer" ] || { log "the list on ${newer#, } is newer than the one here, so this one was not taken there. To get the newest one: openfsdctl fleet sync"; return 1; }
    [ ${#pids[@]} = 0 ] && return 0
    log "no answer from $(printf '%s, ' "${pids[@]}" | sed 's/, $//'): the list there is updated by the next 'openfsdctl fleet sync', when it is back"
    return 3
}
cmd_fleet_receive() { # stdin: an inventory; kept when its serial is higher. Says which one is here now
    local new s
    new=$(cat)
    s=$(awk -F'\t' '$1=="serial"{print $2}' <<<"$new")
    if [ "${s:-0}" -gt "$(fleet_serial)" ]; then fleet_put <<<"$new" || return 1; fi
    printf 'fleet_serial=%s\nfleet_sum=%s\ncluster_high=%s\n' "$(fleet_serial)" "$(fleet_sum)" "$(fleet_high)"
}
# The newest list any server has becomes ours (after fleet_refresh). Two managers that changed it at the same time gave
# their lists the same serial: neither is newer then, SYNC_CLASH has a server with each of the two, status 1.
fleet_adopt() {
    local n v best='' best_s sum
    best_s=$(fleet_serial) sum=$(fleet_sum) SYNC_CLASH=()
    for n in $(fleet_names); do
        [ "$n" = "$(fleet_self)" ] || [ "$(fleet_fact "$n" unreachable)" = 1 ] && continue
        v=$(fleet_fact "$n" fleet_serial)
        if [ "${v:-0}" -gt "$best_s" ] 2>/dev/null; then best_s=$v best=$n sum=$(fleet_fact "$n" fleet_sum) SYNC_CLASH=()
        elif [ "$v" = "$best_s" ] && [ -n "$sum" ] && [ -n "$(fleet_fact "$n" fleet_sum)" ] && [ "$(fleet_fact "$n" fleet_sum)" != "$sum" ]; then SYNC_CLASH=("${best:-here}" "$n"); fi
    done
    [ ${#SYNC_CLASH[@]} = 0 ] || return 1
    [ -n "$best" ] || return 0
    fleet_take "$best" && log "took over the newer list of servers from $best"
}
fleet_take() { # NAME: its list becomes ours
    run_dir
    SSH_QUICK=1 node_ssh "$1" "cat $ETC/fleet.conf" >"$RUN/their-list" </dev/null || return 1
    grep -q '^node' "$RUN/their-list" || return 1
    FACTS['/|fleet_serial']=$(fleet_serial) # the next list we write is newer than this one too
    fleet_put <"$RUN/their-list"
}
# What the lists of two servers do not agree on, one line each ("here": the list on this machine).
fleet_differences() { # NAME NAME
    local n i=0
    run_dir
    for n in "$1" "$2"; do
        i=$((i + 1))
        if [ "$n" = here ]; then cat "$FLEET"; else SSH_QUICK=1 node_ssh "$n" "cat $ETC/fleet.conf" </dev/null 2>/dev/null; fi | grep '^node' >"$RUN/list.$i"
    done
    awk -F'\t' -v a="$1" -v b="$2" '
        BEGIN{split("name,SSH address,role,address,number,region,member,member kind,cluster address,key,cluster key", what, ","); if(a=="here")a="this machine"; if(b=="here")b="this machine"}
        NR==FNR{one[$2]=$0; next}
        {if(!($2 in one)){print $2 " is only in the list of " b; next}
         split(one[$2], o, "\t"); for(i=3;i<=NF;i++) if(o[i]!=$i && i<11) print $2 ": " what[i-1] " " o[i] " in the list of " a ", " $i " in that of " b; delete one[$2]}
        END{for(n in one) print n " is only in the list of " a}' "$RUN/list.1" "$RUN/list.2"
}
# Before the list is changed: is it the newest one?
fleet_newest() {
    local n
    fleet_refresh
    if ! fleet_adopt; then
        log "${SYNC_CLASH[0]/#here/this machine} and ${SYNC_CLASH[1]} have different lists of the servers: two people changed it at the same time. Decide first which one is right: openfsdctl fleet sync"
        return 1
    fi
    for n in $(fleet_names); do [ -n "$(fleet_fact "$n" seen)$(fleet_fact "$n" unreachable)" ] || fleet_refresh "$n"; done # new to us
}

# The address and region a server has now, where somebody changed them on the server itself.
fleet_learn() {
    local n f c v changed=''
    fleet_nodes >"$RUN/learn" || return 1
    for n in $(fleet_names); do
        [ "$(fleet_fact "$n" unreachable)" = 1 ] && continue
        for f in 4:v2_host 5:edge_id 6:region; do
            c=${f%%:*} v=$(fleet_fact "$n" "${f#*:}")
            [ -n "$v" ] && [ "$v" != "$(fleet_field "$n" "$c")" ] || continue
            awk -F'\t' -v n="$n" -v c="$c" -v v="$v" 'BEGIN{OFS="\t"} $1==n{$c=v} {print}' "$RUN/learn" >"$RUN/learn.new" && mv "$RUN/learn.new" "$RUN/learn"
            changed=1
        done
    done
    [ -z "$changed" ] || fleet_write <"$RUN/learn"
}

# What NAME missed while it was off: the keys of new edges, the addresses of the core, the members of the group.
fs_mend() { # NAME
    local n=$1 role cur want k
    local -a set=()
    node_there "$n" || { fs_left_out "$n"; return 3; }
    role=$(fleet_field "$n" 3)
    case $role in
    all | core)
        cur=$(node_ctl "$n" get OPENFSD_EDGE_KEYS) || { log "the settings of $n cannot be read"; return 1; }
        want=$cur
        [ "$cur" = any ] || {
            for k in $(fleet_edge_keys | tr ',' ' '); do want=$(list_add "$want" "$k"); done
            for k in $(awk -F'\t' '$1=="gone"{print $2}' "$FLEET" | tr ',' ' '); do want=$(list_del "$want" "$k"); done
        }
        [ "$want" = "$cur" ] || { echo "$n: it accepts the keys of all edges now, and of no other"; set+=(OPENFSD_EDGE_KEYS="$want"); }
        ;;
    edge | relay)
        cur=$(node_ctl "$n" get OPENFSD_CORE) || { log "the settings of $n cannot be read"; return 1; }
        want=$(fleet_core_links)
        [ "$(same_list "$cur")" = "$(same_list "$want")" ] || { echo "$n: it knows every core server now"; set+=(OPENFSD_CORE="$want"); }
        ;;
    esac
    if [ -n "$(fleet_field "$n" 7)" ]; then
        cur=$(node_ctl "$n" get OPENFSD_CLUSTER_PEERS) || { log "the settings of $n cannot be read"; return 1; }
        want=$(fleet_peers)
        # the group keeps its members itself: this is for the next start. Not from a list that has gaps
        case $want in *@-* | *'#-'* | "") want=$cur ;; esac
        [ "$(same_list "$cur")" = "$(same_list "$want")" ] || { echo "$n: it knows every member of the group now"; node_ctl "$n" set --no-restart OPENFSD_CLUSTER_PEERS="$want" || return 1; }
    fi
    [ ${#set[@]} = 0 ] || { node_ctl "$n" set "${set[@]}"; return; }
    return 3
}
same_list() { tr ',' '\n' <<<"${1//\/voter/}" | LC_ALL=C sort | paste -sd, -; } # the order does not matter

# fleet_sync [NAME]: one list on all servers (NAME: the one that counts when two are different), and what each needs of
# the others. Harmless to repeat: what is right already is left alone.
fleet_sync() {
    local num n other i=0
    run_dir
    fleet_refresh
    if [ -n "${1:-}" ]; then
        { [ "$1" = here ] || fleet_take "$1"; } && fleet_nodes >"$RUN/keep" && fleet_write <"$RUN/keep" || { log "cannot read the list on $1"; return 1; }
    else fleet_adopt || return 2; fi
    for n in $(fleet_names); do [ -n "$(fleet_fact "$n" seen)$(fleet_fact "$n" unreachable)" ] || fleet_refresh "$n"; done
    rm -f "$RUN"/{plan,done,failed,left,unsent,key-open,broken,alone,dropped}
    fleet_learn
    # the group is in the list: what was kept to undo it would only undo later settings
    ! fleet_has_cluster || ! installed || ! as_root test -e "$ENVF.before-group" || group_forget
    steps_reset
    S_AFTER="now_ 'Not every server is up to date yet. Do the same again for the rest: openfsdctl fleet sync'"
    while IFS=$'\t' read -r num n other; do
        i=$((i + 1))
        step_add "Give $n an edge number of its own ($other has $num too)" fs_roll "$n" fs_renumber "$n" "$(next_edge_id $i)"
    done < <(fleet_clashes)
    while read -r n num other; do
        [ "$other" = true ] || step_add "Take member $n ($num) out of the core: it is not in the list" fs_ghost_drop "$num" "$num"
    done < <(fleet_ghosts)
    for n in $(fleet_names); do step_add "Bring $n up to date" fs_mend "$n"; done
    step_add "Copy the list to every server" fleet_push
    steps_run "Sync the servers" "Every server gets the same list, and what it missed while it was off. One that needs new keys or addresses restarts; its clients resume." || return 1
    fleet_refresh
    ROLL_SAID=''
    for n in $(fleet_names); do
        fleet_state "$n"
        [ "$(fleet_fact "$n" unreachable)" = 1 ] || case $NS_KIND in ok | '') ;; *) ROLL_SAID+=" $n is not well: ${NS_WHY:-$NS_WORD}" ;; esac
    done
    while read -r n num other; do ROLL_SAID+=" $(ghost_text "$n" "$num" "$other")"; done < <(fleet_ghosts)
    [ -z "$ROLL_SAID" ] || { ROLL_SAID="All servers that answer have the same list, but:$ROLL_SAID"; return 1; }
    ROLL_SAID="All servers have the same list and know each other."
    [ ! -s "$RUN/left" ] || { ROLL_SAID="Done, but $(roll_names left) did not answer: sync again when it is back."; return 1; }
}

# The local node in the inventory (first use of the fleet on a server). The others are told how to log in here; its page on
# the Network screen, or `fleet edit`, changes that.
fleet_ensure_self() { # [SSH_TARGET_FOR_OTHERS]
    local me role cnode t=${1:-}
    installed || return 0
    me=$(fleet_self)
    [ -n "$me" ] && [ -n "$(fleet_field "$me" 1)" ] && return 0
    me=${me:-$(hostname -s)}
    v_node "$me" >/dev/null || me=$(printf '%s' "$me" | tr -c 'A-Za-z0-9.-' - | cut -c1-40)
    [ -n "$t" ] || { t=root@$(primary_ip); log "this server is in the list as $me, $t: that is how the others and your own computer log in here. To change it: openfsdctl fleet edit $me --ssh USER@HOST"; }
    printf '%s\n' "$me" | as_root tee "$ETC/node-name" >/dev/null
    role=$(node_role)
    cnode=$(env_or OPENFSD_CLUSTER_NODE_ID "")
    is_witness && role=witness
    fleet_upsert "$me" "$t" "$role" "$(env_or OPENFSD_V2_PUBLIC_HOST "")" "$(env_or OPENFSD_EDGE_ID 1)" \
        "$(env_or OPENFSD_REGION "")" "$cnode" "${cnode:+voter}" "" "$(v2_pubkey 2>/dev/null)" ""
}

# ---- fleet operations ------------------------------------------------------------
#
# Each operation is a list of steps (steps_add ...; steps_run). A step is a
# function that may run again after a failure without harm: re-running an
# operation picks up where it stopped. Steps hand results on through files in
# $RUN.

# Log in to TARGET as root; when that does not work, say why and what to do.
fs_connect() { # TARGET
    local e
    e=$(mktemp) || { log "cannot write to /tmp"; return 1; }
    if ssh_root "$1" "$e"; then rm -f "$e"; return 0; fi
    rm -f "$e"
    log "$SSH_WHY"
    [ -z "$SSH_FIX" ] || while IFS= read -r e; do log "$e"; done <<<"$SSH_FIX"
    return 1
}
ssh_root() { # TARGET FILE-FOR-WHAT-SSH-SAYS: are we root there, and is an answer the answer? If not, SSH_* say why
    local out
    out=$(SSH_QUICK=1 ssh_to "$1" "id -u" 2>"$2" </dev/null)
    out=${out//$'\r'/}
    [ "$out" != 0 ] || return 0
    ssh_why "$1" "$(cat "$2")"
    case $'\n'"$out"$'\n' in *$'\n0\n'*)
        SSH_KIND=noise SSH_SHORT="its shell prints text"
        SSH_WHY="The login on ${SSH_DEST#*@} works, but the shell there prints text of its own first (\"$(grep . <<<"$out" | head -n 1 | cut -c1-40)\"). It would get into every answer and every file, so nothing was changed there."
        SSH_FIX="Let it print only for people. In ~/.bashrc there (or /etc/bash.bashrc), above what prints:"$'\n'"  [ -t 1 ] || return"
        ;;
    esac
    return 1
}
fs_install() { # TARGET NAME
    local t=$1 n=$2 a v b there=$CACHE/from-manager.tar.gz
    push_ctl "$t" || return 1
    a=$(ssh_to "$t" "uname -m")
    case $a in x86_64 | amd64) a=x86_64 ;; aarch64 | arm64) a=aarch64 ;; esac
    v=$(fleet_version)
    [ -n "$v" ] || { log "no server of the network says which version it runs"; return 1; }
    b=$(bundle_for "$v" "$a") || return 1
    ssh_to "$t" "install -d -m 0755 $CACHE" && push_file "$t" "$b" "$there" 0644 || return 1
    fs_aside "$t" "$n" || return 1
    target_ctl "$t" install --yes --no-start --no-console --bundle "$there" --name "$n" || return 1
    ssh_to "$t" "rm -f $there"
}
# After an addition that did not work out: the machine as it was. A server that ran there runs again as before.
# What a machine was before (a server of its own, or part of another network) goes into a folder of its own there: settings,
# name, list of servers and the data of its group. An earlier list would win over ours when it was changed more often.
# shellcheck disable=SC2016 # for the other machine
fs_aside() { # TARGET NAME
    ssh_to "$1" "ETC=$ETC DATA=$DATA; $(declare -f aside_sh); aside_sh" >"$RUN/$2.aside" && : >"$RUN/$2.installed" && return 0
    log "what is on $2 now could not be kept (is the disk full?), so nothing was changed there"
    return 1
}
aside_sh() { # runs there; says the folder, or nothing on a machine without openfsd
    local d f
    [ -e "$ETC/openfsd.env" ] || [ -e "$ETC/fleet.conf" ] || return 0
    d=$ETC/before-network.$(date +%Y%m%d-%H%M%S)
    mkdir -m 0700 "$d" || return 1
    for f in openfsd.env fleet.conf node-name; do
        [ ! -e "$ETC/$f" ] || { cp -p "$ETC/$f" "$d/$f" && cmp -s "$ETC/$f" "$d/$f"; } || { rm -rf "$d"; return 1; }
    done
    ! systemctl is-active -q openfsd || : >"$d/ran"
    if [ -d "$DATA/cluster" ]; then
        systemctl stop openfsd 2>/dev/null
        mv "$DATA/cluster" "$DATA/cluster.${d##*/}" || { [ ! -e "$d/ran" ] || systemctl start openfsd; rm -rf "$d"; return 1; }
        : >"$d/cluster"
    fi
    rm -f "$ETC/fleet.conf"
    # its part in the other network; the keys of a group member are made anew
    [ ! -e "$ETC/openfsd.env" ] || sed -i -E '/^OPENFSD_(CLUSTER_[A-Z_]*|ROLE|CORE|REGION|EDGE_ID|EDGE_KEYS)=/d;/^OPENFSD_V2_KEY=.*\/cluster\//d' "$ETC/openfsd.env"
    echo "$d"
}
aside_back_sh() { # FOLDER; runs there: all of it as it was. Says whether openfsd ran. The folder stays until it does again
    local d=$1 f
    [ -d "$d" ] || return 1
    if [ -e "$d/back" ]; then [ ! -e "$d/ran" ] || echo ran; return 0; fi # an earlier try got this far
    systemctl stop openfsd 2>/dev/null
    for f in openfsd.env fleet.conf node-name; do
        if [ -e "$d/$f" ]; then cp -p "$d/$f" "$ETC/$f.new" && mv -f "$ETC/$f.new" "$ETC/$f" || return 1; else rm -f "$ETC/$f"; fi
    done
    if [ -e "$d/cluster" ] && { [ -d "$DATA/cluster.${d##*/}" ] || [ ! -d "$DATA/cluster" ]; }; then
        [ ! -d "$DATA/cluster" ] || mv "$DATA/cluster" "$DATA/cluster.failed.$(date +%s)" || return 1
        mv "$DATA/cluster.${d##*/}" "$DATA/cluster" || return 1
    fi
    : >"$d/back"
    [ ! -e "$d/ran" ] || echo ran
}
fs_uninstall() { # TARGET NAME: openfsd there is what it was before
    local d ran
    [ -e "$RUN/$2.installed" ] || return 0
    d=$(cat "$RUN/$2.aside" 2>/dev/null)
    if [ -z "$d" ]; then target_ctl "$1" stop-disable && now_ "openfsd is stopped on $2."; return; fi
    if ran=$(ssh_to "$1" "ETC=$ETC DATA=$DATA; $(declare -f aside_back_sh); aside_back_sh $d"); then
        if [ "$ran" != ran ]; then
            target_ctl "$1" stop-disable && ssh_to "$1" "rm -rf $d" && now_ "openfsd on $2 is stopped, with its old settings, as it was before." && return
            now_ "The old settings are back on $2, but openfsd could not be stopped there. See there: sudo openfsdctl status"
            return 1
        fi
        ssh_to "$1" "systemctl enable -q openfsd; systemctl is-active -q openfsd" || target_ctl "$1" restart >/dev/null
        ran=$?
        ssh_to "$1" "rm -rf $d" || ran=1
        [ $ran != 0 ] || { now_ "The server that ran on $2 before runs again with its old settings and data."; return 0; }
        now_ "The old settings and data are back on $2, but openfsd does not run there as before. See there: sudo openfsdctl status"
        return 1
    fi
    now_ "openfsd on $2 is not as before: its old settings are in $d there."
    return 1
}
fs_key() { target_ctl "$1" key >"$RUN/$2.v2key" && [ -s "$RUN/$2.v2key" ]; }
# What the machine knows of a group it was in before would mislead the new one: it is set aside.
fs_cluster_key() { # TARGET NAME
    ssh_to "$1" "if ls $DATA/cluster/raft* >/dev/null 2>&1; then systemctl stop openfsd; mv $DATA/cluster $DATA/cluster.old.\$(date +%s); fi"
    target_ctl "$1" cluster-key >"$RUN/$2.ckey" && [ -s "$RUN/$2.ckey" ]
}

# Every core node accepts KEY (one at a time; each restart is health-checked,
# and its clients resume). One that is off gets it with the next sync.
fleet_add_ask() { # ROLE: what adding it means for the people online, when a server of the core is off (FLEET_ASK)
    local n off=''
    FLEET_ASK=''
    case $1 in edge | relay) ;; *) return 0 ;; esac
    for n in $(fleet_members); do [ "$(fleet_fact "$n" unreachable)" != 1 ] && [ "$(fleet_fact "$n" healthy)" != 0 ] || off+=", $n"; done
    [ -z "$off" ] || FLEET_ASK="The core is not complete: ${off#, } $(case ${off#, } in *,*) echo "are not well" ;; *) echo "is not well" ;; esac) now. Its servers restart to let the new one in, and nobody can log in for those seconds."
}
fs_cores_accept() { # KEY. CORE_FORCE=1: also while a server of the core is off (fleet_add_ask)
    local n got=''
    for n in $(fleet_cores); do
        node_there "$n" || { fs_left_out "$n" "It gets the key from the next 'openfsdctl fleet sync', when it is back"; continue; }
        log "core $n: accepting the new key"
        node_ctl "$n" list-add OPENFSD_EDGE_KEYS "$1" ${CORE_FORCE:+--force} || return 1
        got=1
    done
    [ -n "$got" ] || { log "no core server answers"; return 1; }
}
fs_cores_forget() { # KEY [now]: from the next restart of the core on. now: they restart, one at a time, when all of them are there
    local n now=${2:-}
    for n in $(fleet_members); do node_there "$n" || now=''; done
    [ -n "$now" ] || : >"$RUN/key-open"
    for n in $(fleet_cores); do
        node_there "$n" || { fs_left_out "$n" "It accepts the key until the next 'openfsdctl fleet sync', when it is back"; continue; }
        if [ -n "$now" ]; then node_ctl "$n" list-del OPENFSD_EDGE_KEYS "$1"; else node_ctl "$n" list-del OPENFSD_EDGE_KEYS "$1" --no-restart; fi || return 1
    done
}
fs_list_drop() { # NAME KEY: off the list; a core server that was off hears from the next sync that the key counts no more
    FLEET_GONE=$2
    fleet_remove "$1" || { FLEET_GONE=''; return 1; }
    FLEET_GONE=''
}

# shared_from NODE TARGET: what TARGET changes to have the settings of the network, as NODE has them, in place of its own
# -> SHARED. Not the demo traffic and the sweatbox: one server flies them, and an edge does not start with them.
shared_from() {
    local k v
    node_ssh "$1" "cat $ENVF" >"$RUN/env.network" 2>/dev/null </dev/null || return 1
    ssh_to "$2" "cat $ENVF" >"$RUN/env.new" 2>/dev/null </dev/null
    SHARED=()
    while IFS='|' read -r k _; do
        case $k in
        OPENFSD_DEMO_PILOTS | OPENFSD_DEMO_CENTER | OPENFSD_SWEATBOX) v='' ;; # what it flew when it was a server of its own
        OPENFSD_TERRAIN) # whether there is terrain is the network's; the place of a file is a machine's own
            v=$(kv_get "$RUN/env.network" "$k")
            if [ "$v" != off ]; then case $(kv_get "$RUN/env.new" "$k") in off) v='' ;; *) continue ;; esac; fi
            ;;
        *) setting_shared "$k" || continue; v=$(kv_get "$RUN/env.network" "$k") ;;
        esac
        [ "$v" != "$(kv_get "$RUN/env.new" "$k")" ] || continue
        if is_secret "$k" "$v" && ! takes_stdin "$2" /; then log "$k is not copied: it is a secret, and the older openfsdctl there would show it to everybody on that machine"; echo "${k#OPENFSD_}" >>"$RUN/unsent"; continue; fi
        SHARED+=("$k=$v")
    done < <(catalog)
    return 0
}
# is_secret KEY VALUE: a token, or an address with a password in it
is_secret() { [ -n "$2" ] && { [ "$(cat_field "$1" 3)" = secret ] || [[ $2 =~ ://[^/@:]*:[^@]*@ ]]; }; }
takes_stdin() { # TARGET NAME
    local can
    can=$(fleet_fact "$2" ctl_can)
    [ -n "$can" ] || can=$(target_ctl "$1" facts 2>/dev/null </dev/null | sed -n 's/^ctl_can=//p')
    list_has "${can// /,}" set-stdin
}
# set_through TARGET NAME [OPTION...] KEY=VALUE...: `set` on another server. The values go through standard input: as
# arguments everybody on both machines could read them in the list of programs. An older openfsdctl there cannot do that:
# it gets them as arguments, but no secret.
set_through() {
    local t=$1 n=$2 kv
    local -a opts=() pairs=()
    shift 2
    for kv in "$@"; do case $kv in --*) opts+=("$kv") ;; *) pairs+=("$kv") ;; esac; done
    if takes_stdin "$t" "$n"; then
        printf '%s\n' "${pairs[@]}" | target_ctl "$t" set "${opts[@]}" --stdin
        return
    fi
    for kv in "${pairs[@]}"; do
        ! is_secret "${kv%%=*}" "${kv#*=}" || { log "${kv%%=*} is a secret, and the older openfsdctl on $n would show it to everybody on that machine: update $n first (openfsdctl fleet update)"; return 1; }
    done
    target_ctl "$t" set "${opts[@]}" "${pairs[@]}"
}
node_set() { # NAME [OPTION...] KEY=VALUE...
    local n=$1
    shift
    if [ "$n" = "$(fleet_self)" ]; then (terrain_with cmd_set "$@"); else set_through "$(fleet_ssh "$n")" "$n" "$@"; fi
}
# target_set TARGET NAME NAME=VALUE...: settings of a machine, and a restart. It does not wait until the server is ready:
# a new member of the core is ready only when the group has accepted it, and that is a later step.
target_set() {
    local t=$1 n=$2 i
    shift 2
    set_through "$t" "$n" --no-restart "$@" || return 1
    ssh_to "$t" "systemctl enable -q openfsd; systemctl reset-failed openfsd 2>/dev/null; systemctl restart --no-block openfsd" </dev/null || return 1
    for i in 1 2 3; do
        sleep 1
        target_runs "$t" "$n" && return 0
        [ $? = 2 ] || return 1
    done
    return 0
}
# target_runs TARGET NAME: 0 healthy, 2 not yet (TARGET_HEALTH), 1 it does not start: says the server's own reason
target_runs() {
    TARGET_HEALTH=$(target_ctl "$1" health 2>/dev/null </dev/null) && return 0
    case $TARGET_HEALTH in "it does not start"*) log "openfsd does not start on $2${TARGET_HEALTH#it does not start}"; return 1 ;; esac
    return 2
}
target_wait() { # TARGET NAME: until it is healthy, 20 s at most
    local i
    for i in $(seq 1 20); do
        target_runs "$1" "$2" && return 0
        [ $? = 2 ] || return 1
        sleep 1
    done
    log "$2 is not healthy: $TARGET_HEALTH"
    return 1
}
fs_start_edge() { # TARGET ROLE EDGE_ID REGION HOST NAME
    local links i port
    links=$(fleet_core_links)
    [ -n "$links" ] || { log "no core join link known"; return 1; }
    shared_from "$(member_to_ask || fleet_cores | head -n1)" "$1" || { log "the settings of the core cannot be read"; return 1; }
    # the empty ones: settings of what it may have been before
    target_set "$1" "$6" OPENFSD_ROLE="$2" OPENFSD_CORE="$links" OPENFSD_EDGE_ID="$3" OPENFSD_REGION="$4" \
        OPENFSD_V2_PUBLIC_HOST="$5" OPENFSD_CLUSTER_ID= OPENFSD_CLUSTER_NODE_ID= \
        OPENFSD_CLUSTER_PEERS= OPENFSD_CLUSTER_LISTEN= OPENFSD_EDGE_KEYS= "${SHARED[@]}" || return 1
    for ((i = 0; i < ${EDGE_WAIT:-25}; i++)); do
        target_runs "$1" "$6" && return 0
        [ $? = 2 ] || return 1
        [ $i != 3 ] || log "waiting until the core knows it"
        sleep 1
    done
    links=$(tr ',' '\n' <<<"$links" | sed 's|^openfsd://||;s|#.*||' | paste -sd, - | sed 's/,/, /g') port=${links##*:}
    log "$6 runs, but it is not part of the network after ${EDGE_WAIT:-25} s ($TARGET_HEALTH). It has to reach the core at $links with UDP."
    log "Open UDP port $port on $(fleet_cores | paste -sd, - | sed 's/,/, /g'): in its firewall, and in that of its hosting provider. If $6 cannot reach that address at all, give the core another one: openfsdctl fleet edit $(fleet_cores | head -n1) --host ADDRESS"
    return 1
}

# Restart the edges and relays one at a time with new core links.
edges_wait() { [ -z "$(fleet_edges)" ] || printf ' (they restart, one at a time)'; }
edges_text() { [ -z "$(fleet_edges)" ] || printf ' The edges and relays restart too, one at a time, to learn which core servers there are; clients resume.'; }
fs_edges_relink() {
    local n links
    links=$(fleet_core_links)
    for n in $(fleet_edges); do
        node_there "$n" || { fs_left_out "$n" "It gets the core's addresses from the next 'openfsdctl fleet sync', when it is back"; continue; }
        log "edge $n: core links"
        node_ctl "$n" set OPENFSD_CORE="$links" || return 1
    done
}

# fleet_add TARGET NAME ROLE HOST REGION [CLUSTER_ADDR]
# ROLE: edge, relay (a new edge), voter, witness or spare (a new member of the
# core group; the group must exist: see fleet_make_group). When a step fails,
# what was done is taken back, so that it can simply be tried again.
fleet_add() {
    local t=$1 n=$2 role=$3 host=$4 region=$5 caddr=${6:-} id='' num num2
    run_dir
    rm -f "$RUN"/{plan,done,failed,left,unsent,key-open,broken,alone,dropped}
    num=$(next_edge_id)
    steps_reset
    step_add "Connect to $t" fs_connect "$t"
    [ -z "${caddr:-${VET_GHOST:-}}" ] || step_add "See whether it is in the group already" fs_ghost_drop "${caddr:-$VET_GHOST}" "$n"
    step_add "Install openfsd $(fleet_version) on $n" fs_install "$t" "$n"
    step_add "Read its keys" fs_key "$t" "$n"
    case $role in
    edge | relay)
        step_add "Let the core accept $n (it restarts, its clients resume)" fs_add_edge_accept "$n"
        step_add "Start $n as $role $num" fs_start_edge "$t" "$role" "$num" "$region" "$host" "$n"
        step_add "Open its firewall" target_ctl "$t" firewall
        step_add "Add $n to the list" fs_record "$n" "$t" "$role" "$host" "$num" "$region" "" "" ""
        ;;
    voter | witness | spare)
        fleet_has_cluster || { log "the core is one server: make it redundant first (openfsdctl fleet make-group)"; return 1; }
        id=$(next_cluster_node) num2=$(member_to_ask) && num2=$(group_ids "$num2" | sort -n | tail -n 1 | cut -d' ' -f1)
        [ "${num2:-0}" -lt "$id" ] || id=$((num2 + 1))
        step_add "Read its cluster key" fs_cluster_key "$t" "$n"
        step_add "Open the ports between the members" fs_cluster_firewall "$t" "$caddr"
        step_add "Keep the number $id for it" fs_claim_member "$id"
        step_add "Start $n as member $id ($role)" fs_member_start "$t" "$n" "$id" "$role" "$caddr" "$host" "$num"
        step_add "Add member $id to the group" fs_member_add "$n" "$id" "$role" "$caddr" "$t"
        [ "$role" = witness ] || step_add "Open its firewall" target_ctl "$t" firewall
        step_add "Add $n to the list" fs_record "$n" "$t" "$( [ "$role" = witness ] && echo witness || fleet_field "$(fleet_members | head -n1)" 3)" "$host" "$num" "" "$id" "$role" "$caddr"
        [ "$role" = voter ] && step_add "Tell the edges about the new core server$(edges_wait)" fs_edges_relink
        ;;
    *) log "unknown role $role"; return 1 ;;
    esac
    step_add "Copy the list to every server" fleet_push
    S_AFTER="fs_add_undo $(printf '%q ' "$t" "$n" "$role" "$id" "$caddr")"
    steps_run "Add $n" "Adding $t to the network as $role." || return 1
    terrain_nodes "$n"
    ROLL_SAID="$n is part of the network and healthy."
    said_missing
}
fs_add_undo() { # TARGET NAME ROLE MEMBER-ID CLUSTER_ADDR
    local m
    if [ -n "$(fleet_field "$2" 1)" ]; then now_ "$2 is part of the network. What was left to do is done by: openfsdctl fleet sync"; return; fi
    case $3 in
    edge | relay)
        if [ -e "$RUN/$2.accepted" ]; then
            fs_cores_forget "$(cat "$RUN/$2.v2key")"
            [ ! -s "$RUN/left" ] || { fs_list_drop / "$(cat "$RUN/$2.v2key")" && fleet_push; }
        fi
        ;;
    *)
        if [ -e "$RUN/$2.member" ]; then # before it stops: its vote may be needed
            if ! m=$(member_to_ask) || ! group_drop "$m" "$4" "$2"; then
                now_ "$2 is member $4 of the group now, and could not be taken out again. It keeps running, because the group counts its vote. When the core is well, do the same again: it is taken out first, and then added anew."
                return
            fi
            fs_peers_drop "$4"
        fi
        ;;
    esac
    if [ ! -e "$RUN/$2.installed" ]; then now_ "$2 was not added, and nothing was changed."; return; fi
    fs_uninstall "$1" "$2" && now_ "$2 was not added, and nothing is left half done.$([ ! -e "$RUN/key-open" ] || echo " (Its key still opens the core until that restarts.)") When the reason above is out of the way, just try again."
}
fs_add_edge_accept() { : >"$RUN/$1.accepted"; fs_cores_accept "$(cat "$RUN/$1.v2key")"; }
fs_record() { # NAME SSH ROLE HOST EDGE REGION CNODE CROLE CADDR
    local ck=''
    [ -f "$RUN/$1.ckey" ] && ck=$(cat "$RUN/$1.ckey")
    fleet_upsert "$1" "$2" "$3" "$4" "$5" "$6" "$7" "$8" "$9" "$(cat "$RUN/$1.v2key" 2>/dev/null)" "$ck"
}

fs_member_start() { # TARGET NAME ID ROLE CADDR HOST EDGE-NUMBER
    local t=$1 n=$2 id=$3 role=$4 caddr=$5 host=$6 num=$7 peers suffix first cid erole ekeys
    first=$(member_to_ask) || { log "no healthy member of the core answers"; return 1; }
    cid=$(node_ctl "$first" get OPENFSD_CLUSTER_ID) && [ -n "$cid" ] && erole=$(node_ctl "$first" get OPENFSD_ROLE) &&
        ekeys=$(node_ctl "$first" get OPENFSD_EDGE_KEYS) || { log "the settings of $first cannot be read"; return 1; }
    suffix=''
    [ "$role" != voter ] && suffix="/$role"
    peers=$(list_add "$(fleet_peers)" "$id@$caddr#$(cat "$RUN/$n.ckey")$suffix")
    shared_from "$first" "$t" || { log "the settings of $first cannot be read"; return 1; }
    target_set "$t" "$n" OPENFSD_CLUSTER_ID="$cid" OPENFSD_CLUSTER_NODE_ID="$id" OPENFSD_CLUSTER_PEERS="$peers" \
        OPENFSD_CLUSTER_DIR="$DATA/cluster" OPENFSD_CLUSTER_LISTEN="0.0.0.0:${caddr##*:}" \
        ${erole:+OPENFSD_ROLE="$erole"} ${ekeys:+OPENFSD_EDGE_KEYS="$ekeys"} OPENFSD_V2_PUBLIC_HOST="$host" \
        OPENFSD_EDGE_ID="$num" OPENFSD_CORE= OPENFSD_REGION= "${SHARED[@]}"
}
member_to_ask() { # [EXCEPT]: a healthy full member of the group
    local m
    for m in $(fleet_nodes | awk -F'\t' -v n="${1:-}" '$7!="-" && $7!="" && ($8=="voter" || $8=="-") && $1!=n{print $1}'); do
        SSH_QUICK=1 node_ctl "$m" health >/dev/null 2>&1 </dev/null && { printf '%s\n' "$m"; return 0; }
    done
    return 1
}
fs_member_add() { # NAME ID ROLE CADDR TARGET
    local first spec m i why
    first=$(member_to_ask) || { log "no healthy member of the core answers"; return 1; }
    spec="$2@$4#$(cat "$RUN/$1.ckey")/$3"
    group_has "$first" "$2" # adding a number again would replace that member's address and key
    case $? in
    0) log "the group has a member $2 already: somebody else added one at the same time. Nothing was changed in the group: try again"; return 1 ;;
    2) log "$first does not say who is in the group: try again in a minute"; return 1 ;;
    esac
    : >"$RUN/$1.member"
    node_ctl "$first" cluster add "$spec" || return 1
    # every member keeps the full list for its next start
    for m in $(fleet_members); do
        node_there "$m" || { fs_left_out "$m" "It knows the new member after the next 'openfsdctl fleet sync', when it is back"; continue; }
        node_ctl "$m" list-add OPENFSD_CLUSTER_PEERS "${spec%/voter}" --no-restart || return 1
    done
    log "waiting for member $2 to catch up"
    for i in $(seq 1 90); do
        if group_connected "$first" "$2"; then
            if why=$(node_ctl "$first" cluster-caught-up 2>/dev/null); then why=''; fi
            # members that were off before are not what we wait for
            case $why in "" | "member "*) case $why in *"member $2 "*) ;; *) target_wait "$5" "$1"; return ;; esac ;; esac
        elif [ "$i" -gt 20 ]; then
            # one that never reaches the group is stopped and started again by systemd: that is not the reason
            target_runs "$5" "$1" >/dev/null 2>&1
            case $TARGET_HEALTH in *"stops right after it starts") group_blocked "$1" "$4" ;; "it does not start"*) log "openfsd does not start on $1${TARGET_HEALTH#it does not start}" ;; *) group_blocked "$1" "$4" ;; esac
            return 1
        fi
        sleep 2
    done
    log "member $2 did not catch up in 3 minutes"
    return 1
}
group_status() { # NAME: the group as the one that leads sees it, asked through NAME. Status 1: nobody leads, or it does not say
    local s l
    s=$(node_ctl "$1" cluster status 2>/dev/null) || return 1
    l=$(jq -r 'if .state == "leader" then "" else .leader // 0 end' <<<"$s")
    [ "$l" != 0 ] || return 1
    [ -z "$l" ] || s=$(node_ctl "$1" cluster status --node "$l" 2>/dev/null) || return 1
    printf '%s' "$s"
}
group_connected() { # NAME ID: is member ID connected? The leader knows; NAME says who leads
    local s
    s=$(group_status "$1") || return 1
    jq -e --arg id "$2" 'any(.members[]; (.id | tostring) == $id and .connected)' >/dev/null <<<"$s"
}
# group_short STATUS ID [restart [IDS]]: "ID IP:PORT" of the members that are away, when the others cannot do without ID:
# taken out for good they need a majority of those who are left; for a restart, a majority of all (unless everybody is
# well: a group of two has no other way). IDS: away now, but they come back before. Nothing when they can do without it.
group_short() {
    jq -r --arg id "$2" --arg how "${3:-}" --argjson back "[${4:-}]" '
        [.members[] | select(.raft == "voter" or .raft == "witness")] as $all
        | [$all[] | select((.id | tostring) != $id)] as $rest
        | [$rest[] | select(((.connected | not) or ((.last_ack_ms // 0) >= 3000)) and (.id as $i | $back | index($i) | not))] as $off
        | (if $how == "restart" then $all else $rest end | length / 2 | floor) as $half
        | if ($rest | length) - ($off | length) > $half or ($off | length) == 0 then empty else $off[] | "\(.id) \(.addr // "-")" end' <<<"$1"
}
group_names() { # < "ID IP:PORT" lines: by name, or as "member 4 at 10.0.0.4"
    local id addr n said=''
    while read -r id addr; do
        n=$(fleet_nodes | awk -F'\t' -v i="$id" '$7==i{print $1; exit}')
        said+=", ${n:-member $id at ${addr%:*}}"
    done
    printf '%s' "${said#, }"
}
group_no_text() { # NAME AWAY (a, b): why NAME stays, and what can be done
    printf '%s cannot leave the core now, because %s %s away. Without %s too few members would be left, and nobody could log in anywhere. Bring %s back first, or, if %s gone for good, take that out first: openfsdctl fleet %s' \
        "$1" "$2" "$(are_ "$2")" "$1" "$2" "$(case $2 in *,*) echo "they are" ;; *) echo "it is" ;; esac)" "$(case $2 in member\ *) echo "sync" ;; *) echo "remove ${2%%, *} --force" ;; esac)"
}
are_() { case $1 in *,*) echo are ;; *) echo is ;; esac; } # NAMES (a, b)
group_blocked() { # NAME IP:PORT
    log "$1 runs, but the other members of the core do not reach it at $2. They talk to each other over UDP port ${2##*:}, in both directions: open it on every one of them, in its firewall and in that of its hosting provider."
}
# The members of the core talk to each other on their cluster port, and only to each other: each opens its own to the rest.
fs_cluster_firewall() { # TARGET CADDR: a new member, not in the list yet
    local m a
    for m in $(fleet_members); do
        node_there "$m" || continue
        SSH_QUICK='' node_ctl "$m" firewall-allow "$(port_of "$(fleet_field "$m" 9)")/udp" "${2%:*}" || true
        a=$(fleet_field "$m" 9)
        [ -z "$a" ] || target_ctl "$1" firewall-allow "$(port_of "$2")/udp" "${a%:*}" || true
    done
}
port_of() { case $1 in *:*) printf '%s' "${1##*:}" ;; *) printf '%s' "$CLUSTER_PORT" ;; esac; }

# Making the core redundant was cut short (this machine was switched off, or its power went): what it needs to go on, or
# back, is still there. $ENVF.before-group: the settings of the single server. group-plan: the rest, one value in each
# line: what fs_group_record takes (13), the members' cluster keys (3), and for the second and the third server its
# public key and the folder with what was there before. group-started: the names of those that were told to start as a member.
group_cut() { ! fleet_has_cluster && as_root test -s "$ENVF.before-group"; }
group_plan_write() { # the 13 of fs_group_record
    local n
    {
        printf '%s\n' "$@"
        for n in "$1" "$4" "$8"; do printf '%s\n' "$(cat "$RUN/$n.ckey")"; done
        for n in "$4" "$8"; do printf '%s\n' "$(cat "$RUN/$n.v2key")" "$(cat "$RUN/$n.aside" 2>/dev/null)"; done
    } >"$RUN/group-plan" && : >"$RUN/group-started" && root_fn put_file "$RUN/group-started" "$ETC/group-started" &&
        root_fn put_file "$RUN/group-plan" "$ETC/group-plan"
}
group_plan_read() { # -> GP, and the files in $RUN that the steps have
    mapfile -t GP < <(as_root cat "$ETC/group-plan" 2>/dev/null)
    [ ${#GP[@]} = 20 ] || { GP=(); return 1; }
    printf '%s\n' "${GP[13]}" >"$RUN/${GP[0]}.ckey"
    printf '%s\n' "${GP[14]}" >"$RUN/${GP[3]}.ckey"
    printf '%s\n' "${GP[15]}" >"$RUN/${GP[7]}.ckey"
    printf '%s\n' "${GP[16]}" >"$RUN/${GP[3]}.v2key"
    printf '%s\n' "${GP[18]}" >"$RUN/${GP[7]}.v2key"
}
group_forget() { as_root rm -f "$ENVF.before-group" "$ETC/group-plan" "$ETC/group-started"; }
group_works() { # it was cut short, but all three are there and agree
    run_dir
    in_cluster && group_plan_read && cluster_caught_up && [ "$(readyz | jq -r '.cluster.writable' 2>/dev/null)" = true ]
}
group_back_text() { # what going back to one server means, for the people online too
    printf 'This server runs alone again, with the accounts as they are now.%s' "$(! group_plan_read || echo " openfsd on ${GP[3]} and ${GP[7]} is stopped, or runs again as it did before they were taken; clients there are disconnected.")"
}
# Can this server's core become a group? FLEET_NO: why not.
fleet_group_may() {
    local core
    FLEET_NO=''
    core=$(fleet_cores | head -n1)
    if group_cut; then return 0; fi # fleet_make_group begins with the way back
    if in_cluster && ! fleet_has_cluster; then
        FLEET_NO="This server is member $(env_or OPENFSD_CLUSTER_NODE_ID "?") of the group \"$(env_or OPENFSD_CLUSTER_ID "")\", which was not made with openfsdctl: the list of servers does not know it, so openfsdctl cannot look after it."
        return 1
    fi
    if in_cluster || fleet_has_cluster; then FLEET_NO="The core is redundant already. Another member is added with \"Add a server\" (openfsdctl fleet add)."
    elif ! installed; then FLEET_NO="This is done on ${core:-the core server} itself, because its data is the start of the group: run openfsdctl there."
    else
        case $(node_role) in
        all | core) ;;
        *) FLEET_NO="This server is an edge: the accounts of the network are on ${core:-the core server}. Do this there." ;;
        esac
    fi
    [ -z "$FLEET_NO" ]
}

# fleet_make_group CLUSTER_ID FIRST_ADDR TARGET2 NAME2 ADDR2 HOST2 TARGET3 NAME3 ADDR3 HOST3 ROLE3
# Turn the single server (this node) into the first member of a replicated
# group, with two more members (ROLE3: voter or witness). Data is kept:
# the group is seeded from the server's database (a backup is taken first).
# When a step fails before the group works, this server is a single one again:
# alone in a group of three it could not log in anybody.
fleet_make_group() {
    local cid=$1 a1=$2 t2=$3 n2=$4 a2=$5 h2=$6 t3=$7 n3=$8 a3=$9 h3=${10} r3=${11:-voter} me e2 e3
    run_dir
    rm -f "$RUN"/{plan,done,failed,left,unsent,key-open,broken,alone,dropped,stays}
    me=$(fleet_self)
    e2=$(next_edge_id) e3=$(next_edge_id 2)
    steps_reset
    ! group_cut || step_add "Go back to one server: the last try was cut short" fs_group_giveup
    step_add "Connect to $t2 and $t3" fs_connect2 "$t2" "$t3"
    step_add "Install openfsd on $n2" fs_install "$t2" "$n2"
    step_add "Install openfsd on $n3" fs_install "$t3" "$n3"
    step_add "Read the members' keys" fs_group_keys "$me" "$t2" "$n2" "$t3" "$n3"
    step_add "Open the ports between the members" fs_group_firewall "$a1" "$t2" "$a2" "$t3" "$a3"
    step_add "Back up this server's database" cmd_backup
    step_add "Start the group with this server's data" fs_group_seed "$cid" "$me" "$a1" "$t2" "$n2" "$a2" "$h2" "$t3" "$n3" "$a3" "$h3" "$r3" "$e2" "$e3"
    step_add "Restart this server as member 1" fs_group_start_first "$cid" "$a1"
    step_add "Start $n2 as member 2" fs_group_start_other "$t2" "$cid" 2 "$h2" "$a2" "$e2" "$n2"
    step_add "Start $n3 as member 3 ($r3)" fs_group_start_other "$t3" "$cid" 3 "$h3" "$a3" "$e3" "$n3"
    step_add "Wait until every member has all data" fs_group_wait "2=$n2=$a2" "3=$n3=$a3"
    step_add "Open the ports for clients" fs_group_ports "$t2" "$t3" "$r3"
    step_add "Add the group to the list" fs_group_record "$me" "$a1" "$t2" "$n2" "$a2" "$h2" "$t3" "$n3" "$a3" "$h3" "$r3" "$e2" "$e3"
    step_add "Tell the edges about every core server$(edges_wait)" fs_edges_relink
    step_add "Copy the list to every server" fleet_push
    S_AFTER="fs_group_undo $(printf '%q ' "$t2" "$n2" "$t3" "$n3")"
    steps_run "Make the core redundant" "This server becomes member 1 of group $cid; its clients resume within seconds. If anything goes wrong, it is a single server again with all its data, unless the other two could go on without it." || return 1
    terrain_nodes "$n2" "$n3"
    ROLL_SAID="The core is a group of three now: $me, $n2 and $n3. Any one of them can fail without taking the network down."
    said_missing
}
fs_connect2() { fs_connect "$1" && fs_connect "$2"; }
fs_group_keys() { # ME T2 N2 T3 N3
    # a log from an earlier try is not this group's
    if as_root sh -c "ls '$(cluster_dir)'/raft*" >/dev/null 2>&1; then as_root mv "$(cluster_dir)" "$(cluster_dir).old.$(now)"; fi
    cluster_pubkey >"$RUN/$1.ckey" && fs_cluster_key "$2" "$3" && fs_cluster_key "$4" "$5" &&
        target_ctl "$2" key >"$RUN/$3.v2key" && target_ctl "$4" key >"$RUN/$5.v2key"
}
fs_group_seed() { # CID, and the 13 of fs_group_record
    local cid=$1 peers s3=''
    shift
    [ "${11}" = voter ] || s3="/${11}"
    peers="1@$2#$(cat "$RUN/$1.ckey"),2@$5#$(cat "$RUN/$4.ckey"),3@$9#$(cat "$RUN/$8.ckey")$s3"
    printf '%s' "$peers" >"$RUN/peers"
    # here and not in /tmp: it is the way back after a power cut too
    group_plan_write "$@" && root_fn put_file "$ENVF" "$ENVF.before-group" || return 1
    : >"$RUN/seeded"
    svc stop
    as_svc "$BIN" cluster seed "$(env_or OPENFSD_DB "$DATA/openfsd.db")" --cluster-id "$cid" --node-id 1 \
        --peers "$peers" --cluster-dir "$(cluster_dir)"
}
fs_group_start_first() { # CID A1
    local peers
    peers=$(cat "$RUN/peers")
    cfg_begin || return 1
    { cfg_set OPENFSD_CLUSTER_ID "$1" && cfg_set OPENFSD_CLUSTER_NODE_ID 1 && cfg_set OPENFSD_CLUSTER_PEERS "$peers" &&
        cfg_set OPENFSD_CLUSTER_DIR "$(cluster_dir)" && cfg_set OPENFSD_CLUSTER_LISTEN "0.0.0.0:$(port_of "$2")" &&
        cfg_set OPENFSD_V2_KEY "$(v2_key_path)"; } || { cfg_unwritten; return 1; }
    cfg_commit
}
fs_group_start_other() { # TARGET CID ID HOST ADDR EDGE-NUMBER NAME
    local ekeys role
    ekeys=$(env_or OPENFSD_EDGE_KEYS "")
    role=$(node_role)
    shared_from "$(fleet_self)" "$1" || return 1
    echo "$7" | as_root tee -a "$ETC/group-started" >/dev/null || return 1 # from here on it may run, whatever we hear
    target_set "$1" "$7" OPENFSD_CLUSTER_ID="$2" OPENFSD_CLUSTER_NODE_ID="$3" \
        OPENFSD_CLUSTER_PEERS="$(cat "$RUN/peers")" OPENFSD_CLUSTER_DIR="$DATA/cluster" \
        OPENFSD_CLUSTER_LISTEN="0.0.0.0:${5##*:}" OPENFSD_ROLE="$role" ${ekeys:+OPENFSD_EDGE_KEYS="$ekeys"} \
        OPENFSD_V2_PUBLIC_HOST="$4" OPENFSD_EDGE_ID="$6" OPENFSD_CORE= OPENFSD_REGION= "${SHARED[@]}"
}
fs_group_wait() { # ID=NAME=ADDR...
    local i m id
    for i in $(seq 1 120); do
        cluster_caught_up && return 0
        # one that was never there after 40 s is not slow: the way to it is closed, or it does not run
        [ "$i" -lt 20 ] || for m in "$@"; do
            id=${m%%=*} m=${m#*=}
            group_connected "$(fleet_self)" "$id" || { group_blocked "${m%%=*}" "${m#*=}"; return 1; }
        done
        sleep 2
    done
    log "the group did not catch up in 4 minutes: $CLUSTER_WHY"
    return 1
}
fs_group_record() { # ME A1 T2 N2 A2 H2 T3 N3 A3 H3 R3 EDGE-NUMBER2 EDGE-NUMBER3
    local r1 r3
    r1=$(node_role)
    r3=$r1
    [ "${11}" = witness ] && r3=witness
    { # all three at once: a list with a part of them would be worse than none
        fleet_nodes | awk -F'\t' -v n="$1" -v a="$2" -v k="$(cat "$RUN/$1.ckey")" 'BEGIN{OFS="\t"} $1==n{$7=1; $8="voter"; $9=a; $11=k} {print}'
        printf '%s\t%s\t%s\t%s\t%s\t-\t2\tvoter\t%s\t%s\t%s\n' "$4" "$3" "$r1" "$6" "${12}" "$5" "$(cat "$RUN/$4.v2key")" "$(cat "$RUN/$4.ckey")"
        printf '%s\t%s\t%s\t%s\t%s\t-\t3\t%s\t%s\t%s\t%s\n' "$8" "$7" "$r3" "${10:--}" "${13}" "${11}" "$9" "$(cat "$RUN/$8.v2key")" "$(cat "$RUN/$8.ckey")"
    } | fleet_write || return 1
    : >"$RUN/recorded"
    group_forget
}
fs_group_firewall() { # A1 T2 A2 T3 A3: each opens its own port to the other two
    fw_open "$(port_of "$1")/udp" "${3%:*}"; fw_open "$(port_of "$1")/udp" "${5%:*}"
    target_ctl "$2" firewall-allow "$(port_of "$3")/udp" "${1%:*}"; target_ctl "$2" firewall-allow "$(port_of "$3")/udp" "${5%:*}"
    target_ctl "$4" firewall-allow "$(port_of "$5")/udp" "${1%:*}"; target_ctl "$4" firewall-allow "$(port_of "$5")/udp" "${3%:*}"
    return 0
}
fs_group_ports() { target_ctl "$1" firewall; [ "$3" = witness ] || target_ctl "$2" firewall; } # T2 T3 ROLE3
fs_group_undo() { # T2 N2 T3 N3
    if [ -e "$RUN/recorded" ]; then now_ "The group works and is in the list. What was left to do is done by: openfsdctl fleet sync"; return; fi
    if [ -e "$RUN/seeded" ]; then
        fs_group_back undo
        [ $? != 2 ] || return 1 # the group stays, and said why
    fi
    fs_uninstall "$1" "$2"
    fs_uninstall "$3" "$4"
    if as_root test -e "$ENVF.before-group" && [ ! -e "$RUN/alone" ]; then
        [ ! -e "$RUN/stays" ] || return 1
        now_ "This server is not back as it was. When the reason above is out of the way: openfsdctl fleet make-group --cancel"
        return 1
    fi
    group_forget
    now_ "The core is one server, as before. When the reason above is out of the way, just try again."
}
fleet_group_cancel() {
    run_dir
    rm -f "$RUN"/{plan,done,failed,left,unsent,key-open,alone,stays}
    steps_reset
    step_add "Go back to one server" fs_group_back
    if group_plan_read; then
        step_add "Give ${GP[3]} back" fs_group_release "${GP[2]}" "${GP[3]}" "${GP[17]}"
        step_add "Give ${GP[7]} back" fs_group_release "${GP[6]}" "${GP[7]}" "${GP[19]}"
    fi
    step_add "Forget the group" group_forget
    S_AFTER="group_back_stopped"
    steps_run "Go back to one server" "The accounts stay as they are now." || return 1
    ROLL_SAID="This server runs alone again, with the accounts as they are now.$([ ! -s "$RUN/left" ] || echo " $(roll_names left) did not answer. Where openfsd still runs, stop it for good: sudo openfsdctl stop-disable")"
}
group_back_stopped() { [ -e "$RUN/stays" ] || now_ 'It is not finished. When the reason above is out of the way, do the same again: openfsdctl fleet make-group --cancel'; }
fs_group_giveup() { # all of that as one step, before another try
    fs_group_back || return 1
    if group_plan_read; then
        fs_group_release "${GP[2]}" "${GP[3]}" "${GP[17]}"
        fs_group_release "${GP[6]}" "${GP[7]}" "${GP[19]}"
    fi
    group_forget
    rm -f "$RUN"/{left,alone}
}
fs_group_release() { # TARGET NAME FOLDER: openfsd there is what it was before the group
    local rc
    (SSH_QUICK=1; ssh_to "$1" true) </dev/null >/dev/null 2>&1 || { fs_left_out "$2" "openfsd was not stopped there$([ -z "$3" ] || echo ", and what it was before is in $3 there")"; return 3; }
    printf '%s\n' "$3" | grep . >"$RUN/$2.aside"
    if [ -z "$3" ] || ssh_to "$1" "test -d $3" </dev/null; then : >"$RUN/$2.installed"; fs_uninstall "$1" "$2"; rc=$?
    else now_ "$2 is what it was before already."; rc=0; fi # (in an earlier try: the folder goes last)
    rm -f "$RUN/$2.installed" "$RUN/$2.aside"
    return $rc
}
# fleet_group_finish: the group works; the rest of what fleet_make_group does after that.
fleet_group_finish() {
    run_dir
    rm -f "$RUN"/{plan,done,failed,left,unsent,key-open,recorded}
    group_plan_read || { log "this server does not know any more how the group was made: go back to one server, and make it again"; return 1; }
    steps_reset
    step_add "Start openfsd with the machine on ${GP[3]} and ${GP[7]}" fs_group_on # (going back may have been tried)
    step_add "Open the ports for clients" fs_group_ports "${GP[2]}" "${GP[6]}" "${GP[10]}"
    step_add "Add the group to the list" fs_group_record "$(fleet_self)" "${GP[@]:1:12}"
    step_add "Tell the edges about every core server$(edges_wait)" fs_edges_relink
    step_add "Copy the list to every server" fleet_push
    S_AFTER="fs_group_finish_stopped"
    cp "$RUN/${GP[0]}.ckey" "$RUN/$(fleet_self).ckey" 2>/dev/null # it may have another name by now
    steps_run "Make the core redundant" "The group works already. What was left to do is done now." || return 1
    terrain_nodes "${GP[3]}" "${GP[7]}"
    ROLL_SAID="The core is a group of three now: $(fleet_self), ${GP[3]} and ${GP[7]}. Any one of them can fail without taking the network down."
    said_missing
}
fs_group_finish_stopped() {
    if [ -e "$RUN/recorded" ]; then now_ "The group works and is in the list. What was left to do is done by: openfsdctl fleet sync"
    else now_ "The group works, but it is not in the list yet. Do the same again: openfsdctl fleet make-group"; fi
}
# This server is alone again, with the accounts as they are now. What the group took since it began, minutes or weeks ago,
# is only in its own store: that becomes the database, and the one from before is kept beside it. "undo": the group began
# in this run, so it is given up also when its store cannot be copied.
# Status 2: the group stays, and nothing of this server was changed. That is so whenever nobody knows what the other two do.
fs_group_back() { # [undo]
    local undo=${1:-} ts db='' b='' kept='' old said
    ts=$(date +%Y%m%d-%H%M%S)
    old=$(cluster_dir).failed.$ts
    if ! in_cluster; then # it was cut short before that: the settings in use are its own, and can be newer than their copy
        ! as_root test -d "$(cluster_dir)" || as_root mv "$(cluster_dir)" "$old"
        health || { svc start; wait_healthy 60; } || { now_ "This server does not run alone again yet: $HEALTH. See: sudo openfsdctl status"; return 1; }
        : >"$RUN/alone"
        now_ "This server runs alone again."
        return 0
    fi
    group_plan_read || true
    if as_root test -d "$(cluster_dir)"; then # (not there: a try that was cut short got past all of this)
        db=$(db_sqlite_path) || db=''
        if [ -z "$db$undo" ] && [ "$(readyz | jq -r '.cluster.writable' 2>/dev/null)" = true ]; then
            log "this server had its accounts in PostgreSQL before the group, and what the group took since then cannot be put back there. Nothing was changed. To keep the group, finish it: openfsdctl fleet make-group"
            return 2
        fi
        group_apart || { group_stays; return 2; }
        b=$DATA/backups/openfsd-cluster-$ts.db # named here: what cmd_backup says goes to the log
        cmd_backup "$b" || b=''
        [ -n "$b$undo" ] || { fs_group_on; log "the accounts of the group could not be copied (is the disk full?), so nothing was changed"; return 2; }
        svc stop
        # once more, now that nothing can be added to it
        [ -z "$b" ] || cmd_backup "$b" || log "the copy of the accounts is from a moment before the group was stopped"
        if [ -n "$b" ] && [ -n "$db" ]; then
            kept=$db.before-group.$ts
            if ! root_fn db_replace "$db" "$b" "$kept"; then
                svc start
                fs_group_on
                now_ "The accounts of the group could not be put in place, so the group goes on. They are also in $b. When the reason above is out of the way, go on with: openfsdctl fleet make-group. Or go back to one server: openfsdctl fleet make-group --cancel"
                return 2
            fi
        fi
    fi
    svc stop
    ! as_root test -d "$(cluster_dir)" || as_root mv "$(cluster_dir)" "$old"
    root_fn group_env_back || { now_ "The settings from before the group could not be put back (is the disk full?)"; return 1; }
    svc start
    wait_healthy 60 || { now_ "This server does not run alone again yet: $HEALTH. See: sudo openfsdctl status.${kept:+ It has the accounts of the group. The database from before that is $kept}"; return 1; }
    : >"$RUN/alone"
    if [ -n "$kept" ]; then said="This server runs alone again, with the accounts as they are now. The database from before the group is kept as $kept"
    elif [ -n "$b" ]; then said="This server runs alone again, with the accounts from before the group. Those that were changed since then are only in this backup: $b"
    elif as_root test -e "$old/store.db"; then said="This server runs alone again, with the accounts from before the group. Those that were changed since then could not be copied: they are only in $old"
    else said="This server runs alone again, with all its data."; fi
    now_ "$said"
}
group_env_back() { # (root) only what the group put into the settings goes back: what was changed since then stays
    local k v
    put_file "$ENVF" "$ENVF.back" || return 1
    for k in CLUSTER_ID CLUSTER_NODE_ID CLUSTER_PEERS CLUSTER_DIR CLUSTER_LISTEN V2_KEY; do
        if v=$(kv_get "$ENVF.before-group" "OPENFSD_$k"); then kv_set "$ENVF.back" "OPENFSD_$k" "$v"; else kv_unset "$ENVF.back" "OPENFSD_$k"; fi && continue
        rm -f "$ENVF.back"
        return 1
    done
    chgrp "$SVC_USER" "$ENVF.back" 2>/dev/null
    mv -f "$ENVF.back" "$ENVF"
}
group_lead_here() { # this server leads, so that its store has every change there is. Status 1: it does not
    local s me i
    me=$(env_or OPENFSD_CLUSTER_NODE_ID "")
    for i in 1 2 3 4 5 6 7 8 9 10; do
        s=$(ocluster status 2>/dev/null) && [ "$(jq -r '.leader // 0' <<<"$s")" != 0 ] || return 1
        if [ "$(jq -r '.leader' <<<"$s")" = "$me" ]; then jq -e '.applied >= .commit' >/dev/null <<<"$s" && return 0
        elif [ "$i" = 1 ] || [ "$i" = 5 ]; then ocluster transfer "$me" >/dev/null 2>&1; fi
        sleep 1
    done
    return 1
}
# Two of the three are a core, with or without this server. So it leaves only when at least one of the other two is off for
# certain, also after a reboot (or was never told to start), and when that one has no change that is not here: whatever the
# other two agreed on without this server, each of them has. "It does not answer" is not "it is off".
# Status 1: that is not so, or nobody knows. GROUP_WHY says it, and the other two go on as they did.
group_apart() {
    local i n r s max='' known=0 never=''
    GROUP_WHY=''
    [ ${#GP[@]} != 0 ] || { GROUP_WHY="this server does not know any more which servers those are"; return 1; }
    for i in 2 6; do
        ! as_root test -e "$ETC/group-started" || as_root grep -qxF -- "${GP[i + 1]}" "$ETC/group-started" || never+=" $i"
    done
    [ "$never" != " 2 6" ] || return 0
    group_here >/dev/null || { svc start 2>/dev/null; for i in 1 2 3 4 5 6 7 8 9 10; do group_here >/dev/null && break; sleep 1; done; }
    if ! group_lead_here; then
        s=$(group_here)
        if [ -z "$s" ]; then GROUP_WHY="openfsd does not answer on this server, so nobody can say which accounts it has"
        elif [ "$(jq -r '.leader // 0' <<<"$s")" != 0 ]; then GROUP_WHY="this server is behind the others, which have newer accounts"
        elif ! jq -e '.applied >= .last_index' >/dev/null <<<"$s"; then GROUP_WHY="this server has changes that it could not agree on with the others yet"; fi
        max=$(jq -r '.applied // 0' <<<"${s:-null}")
    fi
    [ -n "$GROUP_WHY" ] || for i in 2 6; do
        n=${GP[i + 1]} r=''
        case $never in *" $i"*) known=1; continue ;; esac
        if (SSH_QUICK=1; ssh_to "${GP[i]}" true) </dev/null >/dev/null 2>&1; then
            for r in 1 2; do
                r=$(target_ctl "${GP[i]}" group-off "${GP[13]}" $max </dev/null 2>/dev/null | tail -n 1)
                case $r in 'off '* | newer | silent | on | other) break ;; esac
                r=on
                FORCE_PUSH=1 push_ctl "${GP[i]}" </dev/null >/dev/null 2>&1 || break # an openfsdctl that does not know this: it gets ours
            done
        fi
        case $r in
        'off '[0-9]*)
            s=$(group_here | jq -r '.applied // 0' 2>/dev/null)
            if [ "${r#off }" -le "${s:-0}" ]; then known=1; else GROUP_WHY+="; $n has newer accounts than this server"; fi
            ;;
        newer) GROUP_WHY+="; $n has newer accounts than this server"; known=0; break ;; # the other two may work: leave them alone
        'off ?' | silent) GROUP_WHY+="; openfsd does not answer on $n, so nobody can say which accounts it has" ;;
        on) GROUP_WHY+="; openfsd on $n could not be stopped" ;;
        other) GROUP_WHY+="; $n is no member of this group any more, so nobody can say which accounts it had" ;;
        *) GROUP_WHY+="; $n does not answer over SSH" ;;
        esac
    done
    GROUP_WHY=${GROUP_WHY#; }
    [ $known = 0 ] || return 0
    fs_group_on again
    return 1
}
group_here() { # the group as this server itself sees it. Status 1: it does not answer
    local s
    s=$(ocluster status --node "$(env_or OPENFSD_CLUSTER_NODE_ID 1)" 2>/dev/null) && [ -n "$s" ] && printf '%s' "$s"
}
group_stays() { # after group_apart: what is so now, and what comes next
    local b=${GP[3]:-the second server} c=${GP[7]:-the third server}
    : >"$RUN/stays"
    now_ "This server stays a member of the group, because $b and $c may go on as the core without it, with newer accounts: $GROUP_WHY.$([ "$(readyz | jq -r '.cluster.writable' 2>/dev/null)" = true ] || echo " Until it reaches one of them, nobody can log in here.") Start $b and $c, and let all three reach each other (SSH from here, and UDP port $(port_of "${GP[1]:-}") in both directions). Then finish the group: openfsdctl fleet make-group. Or go back to one server: openfsdctl fleet make-group --cancel. If $b and $c are gone for good: docs/runbook.md"
    log "$GROUP_WHY" # the reason of the step
}
fs_group_on() { # [again]: openfsd runs on the other two, and starts with the machine. again: only where we stopped it
    local i rc=0
    [ ${#GP[@]} != 0 ] || return 0
    for i in 2 6; do
        (SSH_QUICK=1; ssh_to "${GP[i]}" true) </dev/null >/dev/null 2>&1 && target_ctl "${GP[i]}" group-on "${GP[13]}" "$@" </dev/null && continue
        [ -n "${1:-}" ] || log "${GP[i + 1]} does not answer. If openfsd does not run there: sudo systemctl enable --now openfsd"
        rc=3
    done
    return $rc
}
# On the other two, called by the first member. KEY is its cluster key: with another group, or none, there is nothing to do.
# stopped-at (beside the member's log): the last change it has, noted when it was stopped. It counts while nothing there is newer.
group_of() { in_cluster && case "$(env_or OPENFSD_CLUSTER_PEERS "")," in *"#$1,"* | *"#$1/"*) return 0 ;; esac; return 1; }
group_mark() { as_root sh -c "stat -c '%n %i %s %Y' '$1'/raft*" 2>/dev/null; } # DIR: another one after every change of the log
cmd_group_off() { # KEY [HIGHEST]: stop for good, but not when it has changes above HIGHEST. Says: off LAST, off ?, newer, silent, on, other
    local dir last='' i=0 max=${2:-} mark=''
    group_of "$1" || { echo other; return 0; }
    dir=$(cluster_dir)
    case $(systemctl is-active openfsd) in
    inactive | failed)
        if as_root test -s "$dir/stopped-at" && [ -z "$(as_root find "$dir" -type f -newer "$dir/stopped-at")" ]; then last=$(as_root cat "$dir/stopped-at")
        elif ! as_root sh -c "ls '$dir'/raft*" >/dev/null 2>&1; then last=0; fi
        as_root systemctl disable openfsd >/dev/null 2>&1
        ;;
    *)
        # While it stops it still votes, and could agree with the third one on changes that nobody here hears of. So it is
        # frozen, and goes on when its log is not the one from before the reading any more. (Cut short here: the watchdog
        # of systemd starts it again)
        while [ $i -lt 25 ]; do
            mark=$(group_mark "$dir")
            last=$(group_here | jq -r '.last_index // empty' 2>/dev/null)
            [ -n "$last" ] || { i=$((i + 5)); sleep 1; continue; }
            if [ -n "$max" ] && [ "$last" -gt "$max" ]; then echo newer; return 0; fi
            as_root systemctl kill -s STOP openfsd 2>/dev/null
            [ "$(group_mark "$dir")" != "$mark" ] || break
            as_root systemctl kill -s CONT openfsd 2>/dev/null
            last='' i=$((i + 1))
        done
        [ -n "$last" ] || [ -z "$max" ] || { echo silent; return 0; }
        as_root systemctl disable openfsd >/dev/null 2>&1
        [ -z "$last" ] || as_root systemctl kill -s KILL openfsd 2>/dev/null # (a stop alone would let it go on first)
        as_root systemctl stop openfsd >/dev/null 2>&1
        case $(systemctl is-active openfsd) in inactive | failed) ;; *) as_root systemctl kill -s CONT openfsd 2>/dev/null; echo on; return 1 ;; esac
        [ "$(group_mark "$dir")" = "$mark" ] || last=''
        echo "${last:-?}" | as_root tee "$dir/stopped-at" >/dev/null
        ;;
    esac
    ! systemctl is-enabled -q openfsd 2>/dev/null || { echo on; return 1; }
    echo "off ${last:-?}"
}
cmd_group_on() { # KEY [again]: again: only when group-off stopped it
    local note
    group_of "$1" || return 0
    note=$(cluster_dir)/stopped-at
    [ "${2:-}" != again ] || as_root test -e "$note" || return 0
    as_root systemctl enable openfsd >/dev/null 2>&1
    case $(systemctl is-active openfsd) in active | activating) ;; *) as_root systemctl reset-failed openfsd 2>/dev/null; as_root systemctl start --no-block openfsd ;; esac
    as_root rm -f "$note"
}

# What it means to take NAME out (after fleet_refresh). FLEET_NO: why it cannot be done. FLEET_ASK: what will happen, for
# the question before it; the same words in the console and on the command line.
fleet_remove_look() { # NAME
    local n=$1 role cnode clients others voters serving
    FLEET_NO='' FLEET_ASK=''
    role=$(fleet_field "$n" 3) cnode=$(fleet_field "$n" 7)
    if [ "$(fleet_count)" -lt 2 ]; then FLEET_NO="$n is the only server of this network: there is nothing to take it out of."; return 1; fi
    case $role in all | core | witness)
        others=$(fleet_nodes | awk -F'\t' -v n="$n" '$1!=n && ($3=="all" || $3=="core") && $8!="spare"' | grep -c .)
        if [ "$others" = 0 ] && [ "$role" != witness ]; then
            FLEET_NO="$n is the only server with the accounts and logins of the network: without it nobody can log in anywhere. Make the core redundant first, or take the other servers out first."
            return 1
        fi
        ;;
    esac
    clients=$(fleet_fact "$n" fsd_clients) serving=$(fleet_nodes | awk -F'\t' -v n="$n" '$1!=n && ($3=="all" || $3=="edge")' | grep -c .)
    if [ "$(fleet_fact "$n" unreachable)" = 1 ]; then
        FLEET_ASK="$n does not answer$(seen_text "$n"), so openfsd cannot be stopped there: it is only taken off the list$([ -z "$cnode" ] || echo " and out of the core"). If it comes back it still runs openfsd: then \"sudo openfsdctl stop-disable\" there stops it."
        case $role in edge | relay)
            if fleet_has_cluster; then FLEET_ASK+=" So that its key opens nothing any more, the core servers restart, one at a time; their clients resume."
            else FLEET_ASK+=" Its key works until $(fleet_cores | head -n 1) restarts the next time."; fi
            ;;
        esac
    else
        FLEET_ASK="openfsd stops on $n for good; its files stay there."
        case $role in all | edge)
            if [ "$serving" = 0 ]; then FLEET_ASK+=" It is the only server that clients connect to: nobody can connect after this."
            elif [ "${clients:-0}" -gt 0 ] 2>/dev/null; then FLEET_ASK+=" $(clients_text "$clients") told to move to another server."; fi
            ;;
        esac
        case $role in edge | relay) FLEET_ASK+=" The core takes its key back when it restarts the next time." ;; esac
    fi
    [ "$role" != relay ] || FLEET_ASK+=" The edges it served talk to each other directly."
    if [ -n "$cnode" ] && [ "$(fleet_field "$n" 8)" != spare ]; then
        # (the group itself is asked again before anything is done: group_drop)
        voters=$(fleet_nodes | awk -F'\t' '$8=="voter" || $8=="witness"' | grep -c .) others=$(member_off)
        if [ $((voters - $(grep -c . <<<"$others"))) -le $((voters / 2)) ]; then
            FLEET_NO="More than half of the servers of the core have to be there before one can be taken out, and $(paste -sd, - <<<"$others" | sed 's/,/, /g') $(are_ "$(paste -sd, - <<<"$others")") away. Bring one back first. If they are gone for good, the way out is in docs/runbook.md (a majority lost)."
            return 1
        fi
        others=$(member_off "$n")
        voters=$(fleet_nodes | awk -F'\t' -v n="$n" '$1!=n && ($8=="voter" || $8=="witness")' | grep -c .)
        if [ -n "$others" ] && [ $((voters - $(grep -c . <<<"$others"))) -le $((voters / 2)) ]; then
            FLEET_NO=$(group_no_text "$n" "$(paste -sd, - <<<"$others" | sed 's/,/, /g')")
            return 1
        fi
    fi
    voters=$(fleet_nodes | awk -F'\t' '$8=="voter" || $8=="witness"' | grep -c .)
    if [ -n "$cnode" ] && [ "$(fleet_field "$n" 8)" != spare ]; then
        case $voters in
        3) FLEET_ASK+=" The core is left with two members. When either of them is off or restarts, nobody can log in: add another member soon." ;;
        2) FLEET_ASK+=" The core is one server again: when it is off, nobody can log in." ;;
        esac
    fi
    [ -z "$cnode" ] || FLEET_ASK+=$(edges_text)
    [ "$n" != "$(fleet_self)" ] || FLEET_ASK+=" This is the server you are on: manage the network from another one after this."
}
# How NAME is, for people (after fleet_refresh). NS_KIND: ok, warn, err, or empty while nothing is known. NS_WORD: a few
# words. NS_WHY: what is wrong, a sentence, or empty. NS_CLIENTS: how many are connected to it.
fleet_state() { # NAME
    local n=$1 h
    NS_KIND='' NS_WORD="asking$G_ELL" NS_WHY='' NS_CLIENTS=''
    if [ "$(fleet_fact "$n" unreachable)" = 1 ]; then
        NS_KIND=err NS_WORD=$(fleet_fact "$n" short) NS_WHY=$(fleet_fact "$n" why)
        h=$(fleet_fact "$n" seen)
        [ -z "$h" ] || NS_WORD+=", last seen $(when "$h")"
        return 0
    fi
    [ -n "$(fleet_fact "$n" ctl_proto)" ] || return 0
    [ -z "$(fleet_fact "$n" old)" ] || return 0
    if [ "$(fleet_fact "$n" installed)" = 0 ]; then NS_KIND=err NS_WORD="openfsd is not installed"; return 0; fi
    case $(fleet_field "$n" 3) in relay | witness) ;; *) NS_CLIENTS=$(fleet_fact "$n" fsd_clients) ;; esac
    h=$(fleet_fact "$n" health)
    if [ "$(fleet_fact "$n" healthy)" = 1 ]; then
        NS_KIND=ok NS_WORD=healthy
        if [ "$(fleet_fact "$n" state_kind)" = warn ]; then NS_KIND=warn NS_WORD=$(fleet_fact "$n" state) NS_WHY=$(fleet_fact "$n" problem); fi
        return 0
    fi
    NS_CLIENTS=''
    NS_KIND=$(fleet_fact "$n" state_kind) # empty from an older openfsdctl
    [ -n "$NS_KIND" ] || { NS_KIND=warn; [ "$(fleet_fact "$n" active)" = active ] || NS_KIND=err; }
    NS_WORD=$(fleet_fact "$n" state) NS_WHY=$(fleet_fact "$n" problem)
    [ -n "$NS_WORD" ] || { NS_WORD=${h:-not healthy}; return 0; }
    [ -z "$NS_WHY" ] || NS_WORD="$NS_WORD: $NS_WHY"
    [ "$(fleet_fact "$n" state)" != stopped ] || NS_WORD=${h:-stopped}
}

# fleet_edit NAME SSH HOST REGION NEW-NAME: change what is not empty ("-": no region).
fleet_edit() {
    local n=$1 ssh=$2 host=$3 region=$4 new=$5
    run_dir
    rm -f "$RUN"/{plan,done,failed,left,unsent,key-open,broken,alone,dropped}
    [ "$new" != "$n" ] || new=''
    steps_reset
    S_AFTER="now_ $(printf '%q' "$n is changed only in part. Do the same again for the rest.")"
    [ -z "$ssh" ] || [ "$ssh" = "$(fleet_field "$n" 2)" ] || {
        [ "$n" = "$(fleet_self)" ] || step_add "Log in at $ssh" fs_same_server "$n" "$ssh"
        step_add "Note its SSH address" fs_note_ssh "$n" "$ssh"
    }
    [ -z "$region" ] || [ "${region#-}" = "$(fleet_field "$n" 6)" ] || {
        step_add "Set its region (it restarts)" node_ctl "$n" set OPENFSD_REGION="${region#-}"
        step_add "Note its region" fleet_set_field "$n" 6 "$region"
    }
    [ -z "$host" ] || [ "$host" = "$(fleet_field "$n" 4)" ] || {
        step_add "Set its address for clients (it restarts)" node_ctl "$n" set OPENFSD_V2_PUBLIC_HOST="$host"
        step_add "Note its address" fleet_set_field "$n" 4 "$host"
        case $(fleet_field "$n" 3) in all | core) step_add "Tell the edges the core's new address" fs_edges_relink_fresh "$n" ;; esac
    }
    [ -z "$new" ] || {
        step_add "Call it $new there" node_ssh "$n" "printf '%s\\n' $(printf '%q' "$new") >$ETC/node-name"
        step_add "Call it $new in the list" fleet_set_field "$n" 1 "$new"
    }
    ROLL_SAID="Nothing to change."
    [ ${#S_LABELS[@]} -gt 0 ] || return 0
    step_add "Copy the list to every server" fleet_push
    steps_run "Change $n" || return 1
    ROLL_SAID="${new:-$n} is changed."
}
fs_same_server() { # NAME TARGET
    fs_connect "$2" || return 1
    local k
    k=$(target_ctl "$2" key) || { echo "openfsd is not installed there"; return 1; }
    [ -z "$(fleet_field "$1" 10)" ] || [ "$k" = "$(fleet_field "$1" 10)" ] || { echo "The machine at ${2#*@} is not $1: it has another server key. Nothing was changed."; return 1; }
}
fs_edges_relink_fresh() { unset "FACTS[$1|join_link]"; fs_edges_relink; } # NAME: its link has just changed

clients_text() { if [ "$1" = 1 ]; then printf '1 client is'; else printf '%s clients are' "$1"; fi; }
member_off() { # [EXCEPT]: the names of the members that vote and are away, as far as was seen
    local m n l seen=''
    for m in $(fleet_members); do
        l=$(fleet_fact "$m" cluster_leader)
        [ "$(fleet_fact "$m" unreachable)" != 1 ] && [ -n "$l" ] && [ "$l" = "$(fleet_field "$m" 7)" ] && seen=$(fleet_fact "$m" cluster_members)
    done
    while IFS=$'\t' read -r n m; do
        [ "$n" != "${1:-}" ] || continue
        l=$(tr ',' '\n' <<<"$seen" | awk -F= -v i="$m" '$1==i{print $3}')
        case $l in true) ;; false) echo "$n" ;; *) [ "$(fleet_fact "$n" unreachable)" != 1 ] && [ "$(fleet_fact "$n" active)" != inactive ] || echo "$n" ;; esac
    done < <(fleet_nodes | awk -F'\t' '($8=="voter" || $8=="witness") && $7!="-"{print $1 "\t" $7}')
}
seen_text() { local t; t=$(fleet_fact "$1" seen); [ -z "$t" ] || printf ' (it last did on %s)' "$(when "$t")"; }

# fleet_remove_node NAME [force]: take a node out of the network (its files stay). force: also when it does not answer;
# then it is only taken off the list, out of the group and off the core.
fleet_remove_node() {
    local n=$1 role cnode key away=''
    run_dir
    rm -f "$RUN"/{plan,done,failed,left,unsent,key-open,broken,alone,dropped}
    role=$(fleet_field "$n" 3)
    cnode=$(fleet_field "$n" 7)
    key=$(fleet_field "$n" 10)
    if ! node_there "$n"; then
        [ "${2:-}" = force ] || { log "$n does not answer, so it cannot be stopped"; return 1; }
        away=1
    fi
    steps_reset
    S_AFTER="fs_remove_stopped $(printf '%q' "$n")"
    [ -z "$cnode" ] || step_add "Take $n out of the group" fs_member_remove "$n" "$cnode"
    [ -n "$away" ] || [ "$n" = "$(fleet_self)" ] || step_add "Stop openfsd on $n" fs_leave "$n"
    case $role in
    edge | relay)
        # one that is off comes back with its key: it stays out only when the core has restarted
        if [ -n "$away" ] && fleet_has_cluster; then step_add "Take its key off the core (its servers restart, one at a time)" fs_cores_forget "$key" now
        else step_add "Take its key off the core" fs_cores_forget "$key"; fi
        ;;
    esac
    step_add "Take $n off the list" fs_list_drop "$n" "$([ -n "$cnode" ] || echo "$key")"
    [ -z "$cnode" ] || step_add "Tell the edges which core servers are left$(edges_wait)" fs_edges_relink
    step_add "Copy the list to every server" fleet_push
    [ -n "$away" ] || [ "$n" != "$(fleet_self)" ] || step_add "Stop openfsd on $n" fs_leave "$n" # we: at the very end
    steps_run "Remove $n" || return 1
    ROLL_SAID="$n left the network."
    [ -z "$away" ] || ROLL_SAID+=" It did not answer, so openfsd was not stopped there. If it comes back, stop it there: sudo openfsdctl stop-disable"
    [ ! -e "$RUN/key-open" ] || ROLL_SAID+="${away:+.} Its key still opens the core until that restarts: openfsdctl fleet restart $(fleet_cores | paste -sd' ' -)"
}
fs_remove_stopped() { # NAME
    if [ -n "$(fleet_field "$1" 7)" ] && [ "${S_STATE[0]:-}" = fail ] && [ ! -e "$RUN/dropped" ]; then now_ "$1 is still part of the network, and runs as before."
    elif [ -n "$(fleet_field "$1" 1)" ]; then now_ "$1 is taken out only in part. Do the same again for the rest: openfsdctl fleet remove $1"
    else now_ "$1 is out of the network. The other servers are told by: openfsdctl fleet sync"; fi
}
fs_leave() { # NAME: it stops for good, and no longer knows the network
    node_ctl "$1" stop-disable && node_ssh "$1" "rm -f $ETC/fleet.conf"
}

# What the group looks like from member NAME itself. (`cluster status` alone may be answered by any member, also by one
# that has just been taken out.)
group_has() { # NAME ID: is member ID in it? 2: NAME cannot be asked
    local l
    l=$(group_ids "$1") || return 2
    grep -q "^$2 " <<<"$l"
}
group_leader() { # FACTS: the member that leads and can write, or nothing
    awk -F= '$1=="cluster_leader"{l=$2} $1=="cluster_writable"{w=$2} END{if(w=="true" && l+0>0)print l}' <<<"$1"
}
# Wait until the group works, seen from NAME, with a leader that is not member ID ("gone": and without ID in it). It
# has to stay like that for a moment: a group that is about to lose its leader looks well too.
group_wait() { # NAME ID [gone]
    local i l good=0
    for i in $(seq 1 "${GROUP_WAIT:-30}"); do
        l=$(group_leader "$(node_ctl "$1" facts 2>/dev/null)")
        if [ -n "$l" ] && [ "$l" != "$2" ] && { [ "${3:-}" != gone ] || { group_has "$1" "$2"; [ $? = 1 ]; }; }; then
            good=$((good + 1))
            [ $good -ge 3 ] && return 0
        else good=0; fi
        sleep 1
    done
    return 1
}

# Take member ID out of the group. Nothing is stopped here, and nothing after it either unless the rest works alone:
# a group of two whose leader simply goes is left without anybody who may lead, and nobody can log in any more.
fs_member_remove() { # NAME ID
    local n=$1 id=$2 stay
    stay=$(member_to_ask "$n") || { log "no other full member of the core is healthy, so $n has to stay for now. Nothing was changed"; return 1; }
    group_drop "$stay" "$id" "$n" || return 1
    fs_peers_drop "$id" "$n"
    return 0
}
group_can_drop() { # MEMBER-THAT-STAYS ID NAME: are there enough others, now? Says why not
    local s off
    s=$(group_heard group_status "$1") || { log "nobody leads the group now: more than half of its members have to be there, or it takes no change. Nothing was changed. If they are gone for good, the way out is in docs/runbook.md (a majority lost)"; return 1; }
    off=$(group_short "$s" "$2")
    [ -z "$off" ] || { log "nothing was changed. $(group_no_text "$3" "$(group_names <<<"$off")")"; return 1; }
}
group_drop() { # MEMBER-THAT-STAYS ID NAME: 0 only when the group works without ID
    local stay=$1 id=$2 n=$3
    group_has "$stay" "$id"
    case $? in
    0)
        group_can_drop "$stay" "$id" "$n" || return 1
        if [ "$(group_leader "$(node_ctl "$stay" facts 2>/dev/null)")" = "$id" ]; then
            log "$n leads the group: it hands over to $stay first"
            node_ctl "$stay" cluster transfer "$(fleet_field "$stay" 7)" || { log "$stay could not take over. Nothing was changed"; return 1; }
            group_wait "$stay" "$id" || { log "$stay did not take over. Nothing was stopped: try again in a minute"; return 1; }
            group_can_drop "$stay" "$id" "$n" || return 1
        fi
        node_ctl "$stay" cluster remove "$id" || return 1
        : >"$RUN/dropped"
        ;;
    1) log "$n is not a member of the group any more" ;;
    *) log "$stay does not say who is in the group. Nothing was changed: try again in a minute"; return 1 ;;
    esac
    log "checking that the group works without $n"
    group_wait "$stay" "$id" gone || { log "the group does not work without $n yet, so nothing was stopped: $n keeps running. See whether the others run (openfsdctl fleet status), then do the same again"; return 1; }
}
fs_peers_drop() { # ID [NAME]: no member (but NAME, which leaves) expects it at its next start
    local m cur new
    for m in $(fleet_members); do
        [ "$m" != "${2:-}" ] || continue
        node_there "$m" || { fs_left_out "$m" "It hears of this from the next 'openfsdctl fleet sync', when it is back"; continue; }
        cur=$(node_ctl "$m" get OPENFSD_CLUSTER_PEERS) || { log "the settings of $m cannot be read"; return 1; }
        new=$(tr ',' '\n' <<<"$cur" | grep -v "^$1@" | paste -sd, -)
        [ "$new" = "$cur" ] || node_ctl "$m" set --no-restart OPENFSD_CLUSTER_PEERS="$new" || return 1
    done
}
# A member of the group that no list knows: an addition that was cut short (the machine that did it was switched off).
# CADDR: the one at this address, before it is added anew.
fs_ghost_drop() { # CADDR NAME
    local first id addr rc=3
    first=$(member_to_ask) || { log "no healthy member of the core answers"; return 1; }
    while read -r id addr _; do
        [ "$addr" = "$1" ] && [ -z "$(fleet_nodes | awk -F'\t' -v i="$id" '$7==i')" ] || continue
        log "$2 is member $id of the group already, from a try that did not finish: it is taken out first"
        group_drop "$first" "$id" "$2" && fs_peers_drop "$id" || return 1
        rc=0
    done < <(group_ids "$first")
    return $rc
}

# The order a rolling operation visits nodes: relays, edges, then the core
# (members that do not lead first). FLEET_ONLY: only these (default all).
FLEET_ONLY=()
fleet_rolling_order() {
    local leader n m
    local -a order=() down=() up=() away=()
    mapfile -t -O 0 order < <(fleet_nodes | awk -F'\t' '$3=="relay"{print $1}')
    mapfile -t -O "${#order[@]}" order < <(fleet_nodes | awk -F'\t' '$3=="edge"{print $1}')
    leader=''
    if fleet_has_cluster; then
        for m in $(fleet_members); do
            [ "$(fleet_fact "$m" unreachable)" = 1 ] && continue
            leader=$(fleet_fact "$m" cluster_leader)
            [ -n "$leader" ] && [ "$leader" != 0 ] && break
        done
    fi
    mapfile -t -O "${#order[@]}" order < <(fleet_nodes | awk -F'\t' -v l="$leader" '($3=="all"||$3=="core"||$3=="witness") && $7!=l {print $1}')
    [ -n "$leader" ] && mapfile -t -O "${#order[@]}" order < <(fleet_nodes | awk -F'\t' -v l="$leader" '$7==l{print $1}')
    # nodes already down go first: they cost nothing to restart, the new
    # version may be their fix, and a cluster member back up restores the
    # majority the others' restarts need. Nodes that do not answer are tried last: nothing waits for them
    for n in "${order[@]}"; do
        [ ${#FLEET_ONLY[@]} = 0 ] || case " ${FLEET_ONLY[*]} " in *" $n "*) ;; *) continue ;; esac
        if [ "$(fleet_fact "$n" unreachable)" = 1 ]; then away+=("$n"); elif [ "$(fleet_fact "$n" healthy)" = 1 ]; then up+=("$n"); else down+=("$n"); fi
    done
    printf '%s\n' "${down[@]}" "${up[@]}" "${away[@]}" | sed '/^$/d'
}

# What a rolling operation has done is kept in $RUN: plan, done, failed and left (left out: it does not answer), a name
# in each line.
fs_roll() { # NAME COMMAND...: one server's turn
    local n=$1
    shift
    if ! node_there "$n"; then fs_left_out "$n"; return 3; fi
    "$@" || { echo "$n" >"$RUN/failed"; return 1; }
    echo "$n" >>"$RUN/done"
}
now_() { printf '%s\n' "$1"; [ -z "${RUN:-}" ] || printf '%s\n' "$1" >>"$RUN/now"; } # how things are now: after steps that stopped, for the log and the screen
fs_left_out() { # NAME [what it misses]
    echo "$1 does not answer: left out${2:+. $2}"
    grep -qxF -- "$1" "$RUN/left" 2>/dev/null || echo "$1" >>"$RUN/left"
}
roll_names() { # FILE: a, b, c
    cat "$RUN/$1" 2>/dev/null | paste -sd, - | sed 's/,/, /g'
}
# Before the first server is changed: can each member of the core restart when its turn comes? They have the same rule
# (cluster_spare_me), but the edges come first, and would be changed when the core refuses.
fs_core_ready() {
    local m id ask s off back=''
    local -a ids=()
    while IFS= read -r m; do
        id=$(fleet_field "$m" 7)
        [ -n "$id" ] && [ "$(fleet_field "$m" 8)" != spare ] && [ "$(fleet_fact "$m" unreachable)" != 1 ] || continue
        # one that is down goes first, and may well come back with this
        if [ "$(fleet_fact "$m" healthy)" = 1 ]; then ids+=("$id"); else back+=",$id"; fi
    done <"$RUN/plan"
    [ ${#ids[@]} != 0 ] && ask=$(member_to_ask) && s=$(group_heard group_status "$ask") || return 0 # nobody leads: nothing gets worse
    for id in "${ids[@]}"; do
        off=$(group_short "$s" "$id" restart "${back#,}")
        [ -n "$off" ] || continue
        s=$(group_names <<<"$off") m=$(group_names <<<"$id -")
        log "$s $(are_ "$s") away, so $m cannot restart now: too few servers of the core would be left, and nobody could log in. Nothing was changed. Bring $s back first, or, if $(case $s in *,*) echo "they are" ;; *) echo "it is" ;; esac) gone for good, take that out: openfsdctl fleet remove ${s%%, *} --force"
        return 1
    done
}
core_ready_step() { ! fleet_has_cluster || step_add "See whether the core can spare each of its servers for a moment" fs_core_ready; }
roll_rest() { # planned, not done
    { sed 's/^/-/' "$RUN"/{done,left} 2>/dev/null; sed 's/^/+/' "$RUN/plan" 2>/dev/null; } | awk '{n=substr($0,2)} /^-/{gone[n]} /^[+]/ && !(n in gone)' | cut -c2-
}
roll_plan() { rm -f "$RUN"/{plan,done,failed,left,unsent,key-open,broken,alone,dropped}; fleet_rolling_order >"$RUN/plan"; }
# After a failure in the middle (S_AFTER): which servers are done, which are not, and how to go on.
fs_roll_stopped() { # WORD COMMAND-TO-GO-ON
    local rest failed
    failed=$(roll_names failed)
    [ -s "$RUN/done" ] || [ -s "$RUN/left" ] || [ -n "$failed" ] || { now_ "No server was touched."; return; } # it did not even begin
    rest=$(roll_rest | grep -vxF -- "${failed:-/}" | paste -sd, - | sed 's/,/, /g')
    [ ! -s "$RUN/done" ] || now_ "$1: $(roll_names 'done')."
    [ -z "$failed" ] || now_ "Failed: $failed. The reason is above."
    [ -z "$rest" ] || now_ "Not touched: $rest."
    [ ! -s "$RUN/left" ] || now_ "Left out, no answer: $(roll_names left)."
    if [ -s "$RUN/broken" ]; then now_ "Do not go on with $(cat "$RUN/broken"), which does not work there. When a newer version is out: openfsdctl fleet update"
    else now_ "$([ -n "$failed" ] && echo "When the reason above is out of the way, go on with" || echo "To go on"): openfsdctl ${2% } $(roll_rest | paste -sd' ' -)"; fi
}
# At the end: ROLL_SAID says how many servers were done; status 1 when one was left out.
roll_done() { # WORD
    local n left
    n=$(grep -c . "$RUN/done" 2>/dev/null)
    left=$(roll_names left)
    ROLL_SAID="$1 ${n:-0} of $(grep -c . "$RUN/plan" 2>/dev/null) servers."
    if [ -z "$left" ]; then [ "${n:-0}" = 1 ] && ROLL_SAID="$1 $(roll_names 'done')." || ROLL_SAID="$1 all ${n:-0} servers."; return 0; fi
    ROLL_SAID+=" $left $(case $left in *,*) echo "do not answer and were" ;; *) echo "does not answer and was" ;; esac) left out: do this again when $(case $left in *,*) echo "they are" ;; *) echo "it is" ;; esac) back."
    return 1
}

said_missing() { # what an addition did not reach
    [ ! -s "$RUN/unsent" ] || ROLL_SAID+=" Not copied to it: $(sort -u "$RUN/unsent" | tr 'A-Z' 'a-z' | paste -sd, - | sed 's/,/, /g'). That is a secret, and the older openfsdctl there would show it to everybody on that machine. Set it there: sudo openfsdctl set --stdin"
    [ ! -s "$RUN/left" ] || ROLL_SAID+=" $(roll_names left) did not answer and learns about it later: openfsdctl fleet sync"
}
# fleet_update VERSION: rolling update, one node at a time, each checked
# before the next. Stops at the first node that does not come back (that
# node is rolled back by itself).
fleet_update() {
    local v=$1 n before='' before_n
    local -a news=()
    run_dir
    roll_plan
    steps_reset
    S_AFTER="fs_roll_stopped Updated 'fleet update $v'"
    step_add "Get openfsd $v, and see whether every server can take it" fs_can_take "$v"
    core_ready_step
    before_n=${#S_LABELS[@]}
    while IFS= read -r n; do
        [ "$(fleet_fact "$n" version)" = "$v" ] && { echo "$n" >>"$RUN/done"; continue; }
        [ -z "$before" ] || step_add "Watch $before before the next one" fs_settle "$before"
        step_add "Update $n to $v" fs_roll "$n" fs_update_node "$n" "$v"
        before=$n news+=("$n")
    done <"$RUN/plan"
    if [ ${#S_LABELS[@]} = "$before_n" ]; then ROLL_SAID="Every server runs $v already."; log "$ROLL_SAID"; return 0; fi
    steps_run "Update the network to $v" "One server at a time; each must be healthy before the next. Clients of a server that restarts resume on it or move to another." || return 1
    terrain_nodes "${news[@]}"
    roll_done "openfsd $v runs on"
}
fs_can_take() { # VERSION: every server that is to be updated is new enough for it (min_upgrade_from of the release)
    local a b n min cur old=''
    for a in $(for n in $(cat "$RUN/plan"); do fleet_fact "$n" arch; echo; done | sort -u); do
        b=$(bundle_for "$1" "$a") || return 1
        min=$(tar -xzOf "$b" openfsd/release.json 2>/dev/null)
        if [ -n "$min" ]; then min=$(jq -r '.min_upgrade_from // empty' <<<"$min" 2>/dev/null)
        elif ver_is_release "$1"; then # the bundle does not say it: the release notes do
            if rel_ask; then min=$(rel_list dev | awk -F'\t' -v v="$1" '$1==v{print $3; exit}')
            else log "whether openfsd $1 needs another version first is not known: ${REL_ERR:-GitHub does not answer}"; fi
        fi
        [ -n "$min" ] || continue
        while IFS= read -r n; do
            cur=$(fleet_fact "$n" version)
            [ "$(fleet_fact "$n" arch)" = "$a" ] && ver_is_release "$cur" && ver_lt "$cur" "$min" && old+=", $n ($cur)"
        done <"$RUN/plan"
    done
    [ -z "$old" ] || { log "openfsd $1 can be installed only over $min or newer, and there is an older one on ${old#, }. Nothing was changed. First: openfsdctl fleet update $min"; return 1; }
}
fs_update_node() { # NAME VERSION
    local t a b
    t=$(fleet_ssh "$1")
    if [ "$1" != "$(fleet_self)" ]; then push_ctl "$t" || return 1; fi
    a=$(fleet_fact "$1" arch)
    [ -z "$a" ] && a=$(node_ssh "$1" "uname -m" | sed 's/amd64/x86_64/;s/arm64/aarch64/')
    b=$(bundle_for "$2" "$a") || return 1
    # a node that is down already is updated anyway (a healthy one is
    # updated only while healthy, and rolled back if it does not come back)
    local force=''
    [ "$(fleet_fact "$1" healthy)" = 1 ] || { force=--force; log "$1 was not healthy before the update: updating it anyway"; }
    if [ "$1" = "$(fleet_self)" ]; then
        UPDATE_FORCE=$([ -n "$force" ] && echo 1 || echo 0) update_apply "$b"
    else
        push_file "$t" "$b" "$CACHE/from-manager.tar.gz" 0644 && node_ctl "$1" update --bundle "$CACHE/from-manager.tar.gz" $force
    fi && return 0
    # the last line is what the user reads: not only that the version from before runs again, but why
    a=$(node_ctl "$1" facts 2>/dev/null </dev/null)
    b=$(sed -n 's/^update_undone=//p' <<<"$a")
    case $b in "openfsd $2 "*) echo "openfsd $2" >"$RUN/broken"; log "$1: $b. openfsd $(sed -n 's/^version=//p' <<<"$a") $(grep -qx healthy=1 <<<"$a" && echo "runs there again" || echo "is back, but it is not healthy either")" ;; esac
    return 1
}
fs_settle() { # NAME: a version that crashes after some seconds must not reach the next server
    local i why
    grep -qxF -- "$1" "$RUN/left" 2>/dev/null && return 3
    echo "$1 is healthy. The next one follows when it still is after ${SETTLE_SECONDS:-20} s"
    for ((i = ${SETTLE_SECONDS:-20}; i > 0; i -= 5)); do sleep $((i < 5 ? i : 5)); done
    why=$(node_ctl "$1" health) || { echo "$1 is not healthy any more: $why"; echo "$1" >"$RUN/failed"; return 1; }
}

fleet_restart() {
    local n
    run_dir
    roll_plan
    steps_reset
    S_AFTER="fs_roll_stopped Restarted 'fleet restart'"
    core_ready_step
    while IFS= read -r n; do step_add "Restart $n" fs_roll "$n" node_ctl "$n" restart; done <"$RUN/plan"
    steps_run "Restart the servers" "One at a time, each healthy before the next. Clients resume within seconds." || return 1
    roll_done "Restarted"
}

# fleet_set_all KEY=VALUE...: settings on every node, rolling. "KEY=" puts KEY back to its default.
fleet_set_all() {
    local n kv
    local -a said=()
    run_dir
    roll_plan
    for kv in "$@"; do # before the first server is changed
        is_secret "${kv%%=*}" "${kv#*=}" || continue
        while IFS= read -r n; do
            [ "$(fleet_fact "$n" unreachable)" = 1 ] || [ "$n" = "$(fleet_self)" ] || [ -n "$(fleet_fact "$n" ctl_can)" ] || { log "${kv%%=*} is a secret, and the older openfsdctl on $n would show it to everybody on that machine: update $n first (openfsdctl fleet update). Nothing was changed"; return 1; }
        done <"$RUN/plan"
    done
    steps_reset
    for kv in "$@"; do if is_secret "${kv%%=*}" "${kv#*=}"; then said+=("${kv%%=*}=..."); else said+=("$kv"); fi; done
    S_AFTER="fs_roll_stopped Changed $(printf '%q' "fleet set $(printf '%q ' "${said[@]}")")"
    core_ready_step
    while IFS= read -r n; do step_add "$n: $(printf '%s ' "${@%%=*}" | sed 's/OPENFSD_//g;s/ $//' | tr 'A-Z' 'a-z')" fs_roll "$n" node_set "$n" "$@"; done <"$RUN/plan"
    steps_run "Change a setting everywhere" "One server at a time; each restarts with it and must be healthy before the next." || return 1
    roll_done "Changed on"
}

# ----------------------------------------------------------------------------
# Server settings catalog: every environment variable the server reads (make
# ctl-check compares this list with the server's source). Fields:
#   KEY|GROUP|TYPE|LABEL|HELP|DEFAULT
# TYPE: text, int, num, dur (these with :MIN-MAX, dur in seconds, MAX may be left out), addr, addrs, host, ip,
# latlon, metar, onoff, 01, list, secret, or enum:a,b,c. The ranges are those of src/main.c. DEFAULT is for people:
# what applies while the setting is not set. A setting whose GROUP is "-" is managed by openfsdctl (roles,
# clusters) and shown read-only.
# ----------------------------------------------------------------------------

catalog() {
    cat <<'CATALOG'
OPENFSD_V2_PUBLIC_HOST|Network|host|Public address|The name or IP address clients connect to; it is part of the join link.|this machine's address
OPENFSD_V2_LISTEN|Network|addr|Client port (encrypted)|Where the openfsd client connects (UDP). off: nobody can.|0.0.0.0:6810
OPENFSD_HTTP_ADDR|Network|addr|Website address and port|Website and API. 127.0.0.1:8000: only for a reverse proxy on this machine.|:8000
OPENFSD_FSD_LEGACY|Network|addrs|Classic FSD (officially unsupported)|Plaintext FSD for unmodified clients. Officially unsupported: unencrypted, no help with it, and it may go away in any release (docs/v2-server.md). 127.0.0.1:6809: this machine only, the default of a new server. 0.0.0.0:6809: everyone, the default after moving from an older openfsd, until your users have changed over. off: nobody. Several addresses with commas between them.|127.0.0.1:6809
OPENFSD_FSD_ADDR|Network|addr|Classic FSD, old name (officially unsupported)|The same as the classic FSD listen address, officially unsupported like it; kept for older setups.|
OPENFSD_TRUSTED_PROXY|Network|ip|Trusted reverse proxy|The address of a reverse proxy whose X-Forwarded-For is believed (127.0.0.1 with HTTPS through Caddy).|
OPENFSD_P2P|Network|onoff|Peer to peer|Server-vetted direct links between nearby pilots who both opt in (not yet reviewed by outside security experts).|off
OPENFSD_P2P_RANGE_NM|Network|num:0.5-50|Peer-to-peer range (nm)|Pilots closer than this may peer.|5
OPENFSD_P2P_PEERS|Network|int:1-16|Peers per pilot|Direct peers per pilot at most.|8
OPENFSD_VOICE|Voice|onoff|Voice|Pilots, controllers and observers talk over their radios through this server.|on
OPENFSD_TERRAIN|Voice|text|Terrain file|The heights of the earth, so that hills block radio. Leave it empty for the file openfsdctl fetches (76 MB, once), or enter the path of a file of your own; off: no terrain, and nothing is fetched.|the file openfsdctl fetches
OPENFSD_VOICE_SUNSPOTS|Voice|int:0-200|Sunspot number|How active the sun is, which decides how far shortwave (HF) radio reaches.|100
OPENFSD_FLIGHT_PLAN_RELINK|Network|dur:60-|Flight plan memory|A stored flight plan is attached again when its pilot reconnects with the same callsign within this time.|24h
OPENFSD_METAR_URL|Network|metar|Weather reports|Where weather reports (METARs) come from: a URL with {station} for the airport's code, or off.|US National Weather Service
OPENFSD_DEMO_PILOTS|Network|int:0-1000|Demo traffic|Simulated aircraft the server flies itself, so you can see it working. 0: none.|0
OPENFSD_DEMO_CENTER|Network|latlon|Demo traffic centre|Where demo aircraft fly: LAT,LON.|53.42,-6.27
OPENFSD_SWEATBOX|Network|enum:auto,on,off|Sweatbox|Aircraft the server flies for controllers in training, steered by instructors (docs/sweatbox.md). auto: as an administrator switched it with the command "sweatbox on", off at first.|auto
OPENFSD_SWEATBOX_MIN_RATING|Network|int:1-12|Sweatbox: rating of instructors|The account rating it takes to steer the aircraft. Set here, it wins over the command "sweatbox rating".|8 (I1), or as set by command
OPENFSD_SWEATBOX_SESSIONS|Limits|int:1-64|Sweatbox sessions|Training sessions at once.|16
OPENFSD_SWEATBOX_AIRCRAFT|Limits|int:1-500|Sweatbox aircraft per session|In one training session at most.|200
OPENFSD_SWEATBOX_TOTAL|Limits|int:1-2000|Sweatbox aircraft in all|All training sessions together.|500
OPENFSD_SWEATBOX_LIBRARY_MB|Limits|int:1-1024|Sweatbox library (MB)|Airports, scenarios and saved sessions kept in the database, in all. An account may use an eighth of it.|64
OPENFSD_V2_MAX_SESSIONS|Limits|int:0-10000000|Clients online at most|More logins are refused as full. 0: no limit.|20000
OPENFSD_V2_MAX_PER_IP|Limits|int:0-1000000|Clients per address|Raise it for events where many people share one address. 0: no limit.|16
OPENFSD_V2_LOGINS_PER_MIN|Limits|int:0-100000|Logins per address per minute|Also how many at once. 0 lifts every per-address limit: for load tests only.|10
OPENFSD_V2_HANDSHAKES_PER_S|Limits|int:0-1000000|New connections per second|For everyone together, so that a rush of reconnects cannot starve the people already online.|500 per thread
OPENFSD_FSD_MAX_CLIENTS|Limits|int:0-1000000|Classic FSD connections (officially unsupported)|Connecting this way is officially unsupported.|1024
OPENFSD_FSD_MAX_PER_IP|Limits|int:0-1000000|Classic FSD per address (officially unsupported)|Connections. IPv6: per /64. Connecting this way is officially unsupported.|16
OPENFSD_FSD_LOGINS_PER_MIN|Limits|int:0-100000|Classic FSD logins a minute (officially unsupported)|Per address. Connecting this way is officially unsupported.|10
OPENFSD_FSD_IDLE_TIMEOUT|Limits|dur:30-86400|Classic FSD idle time (officially unsupported)|A client that sends nothing for this long is disconnected. Connecting this way is officially unsupported.|5m
OPENFSD_AUTH_QUEUE|Limits|int:0-100000|Password checks waiting|More logins are refused as busy.|256
OPENFSD_FSD_FLUSH_MS|Performance|int:0-1000|Write batching (ms)|Relayed positions wait up to this long to share one write per client. 0: written at once.|25
OPENFSD_FSD_FLUSH_LEADING|Performance|01|Leading write|1: a client written nothing for that long gets its next line at once.|1
OPENFSD_FSD_TIERS|Performance|tiers|Fast position tiers|default, off, or NM:MS,...,*:MS (see openfsd --help).|default
OPENFSD_FSD_WRITE_THREADS|Performance|int:0-63|Write threads|Threads that share the writing to clients: one per CPU beyond the first, 7 at most, unless set. 0: none.|one per CPU
OPENFSD_OVERLOAD_LOOP_LAG_MS|Health|int:0-600000|Overload: event loop lag (ms)|Above this the server counts as overloaded. 0: not looked at.|500
OPENFSD_OVERLOAD_STORE_MS|Health|int:0-600000|Overload: database deadline (ms)|When the database takes longer to answer, the server counts as overloaded. 0: not looked at.|2000
OPENFSD_OVERLOAD_QUEUE|Health|int:0-1000000|Overload: jobs waiting|With more database and password jobs waiting, the server counts as overloaded. 0: not looked at.|256
OPENFSD_OVERLOAD_BACKLOG_MB|Health|int:0-1000000|Overload: output queued (MB)|With more output waiting for slow clients, the server counts as overloaded. 0: not looked at.|256
OPENFSD_OVERLOAD_SHED|Health|onoff|Refuse logins while overloaded|on: people cannot sign in while the server is overloaded; those online stay.|on
OPENFSD_SHUTDOWN_GRACE_MS|Health|int:0-600000|Shutdown grace (ms)|On stop, how long clients are given to be told and flushed.|5000
OPENFSD_METRICS_TOKEN|Health|secret|Metrics token|Bearer token for /metrics; without it, /metrics answers this machine only.|none
OPENFSD_BACKUP_DIR|Backups|text|Backup folder|Where the regular copies of the database go.|/var/lib/openfsd/backups
OPENFSD_BACKUP_INTERVAL|Backups|dur:60-|Backup interval|How often the database is copied: 30m, 6h, 1d; off: never.|6h
OPENFSD_BACKUP_KEEP|Backups|int:1-100000|Backups kept|The newest are kept, older ones deleted.|12
OPENFSD_DB|Storage|text|Database|A SQLite file, or postgres://... with a PostgreSQL build.|/var/lib/openfsd/openfsd.db
OPENFSD_STORE|Storage|text|Database (wins over the above)|The same as the database setting.|
OPENFSD_UPDATE_NOTICE|-|text|Update notice file|The file naming a newer release, for the notice administrators get at login. openfsdctl writes it.|beside the database
OPENFSD_V2_KEY|Storage|text|Server key file|The v2 static key; clients pin it, so keep it with the database.|beside the database
OPENFSD_LOG_FILE|Storage|text|Log file|Append the log to a file instead of the journal. It has to be in /var/lib/openfsd: systemd lets the server write nowhere else.|the journal
OPENFSD_ROLE|-|enum:all,core,edge,relay|Role|all-in-one, core, edge or relay (managed from Network).|all
OPENFSD_CORE|-|list|Core links|Edges and relays: the core's join links.|
OPENFSD_EDGE_KEYS|-|list|Edge keys|Core: keys of the edges and relays that may register.|
OPENFSD_EDGE_ID|-|int:1-65535|Edge number|Unique in the network.|1
OPENFSD_REGION|-|text|Region|A relay serves the edges of its region.|
OPENFSD_RELAY_POLICY|Network|enum:auto,always,never|Relay policy|Edges: use relays for other regions (auto), always, or never.|auto
OPENFSD_MARGIN_NM|Network|int:0-1000|Edge margin (nm)|Edges subscribe this far beyond what clients see.|30
OPENFSD_CANARY|-|text|Canary|Synthetic probe clients.|off
OPENFSD_CLUSTER_ID|-|text|Cluster|The replicated group this node belongs to.|
OPENFSD_CLUSTER_NODE_ID|-|int|Cluster member id|Never reused.|
OPENFSD_CLUSTER_PEERS|-|list|Cluster members|id@ip:port#key[/role],...|
OPENFSD_CLUSTER_LISTEN|-|addr|Cluster listen address|UDP, for cluster traffic.|the member list
OPENFSD_CLUSTER_DIR|-|text|Cluster directory|Raft log, snapshots and keys.|/var/lib/openfsd/cluster
OPENFSD_CLUSTER_KEY|-|text|Cluster key file|This member's private key.|in the cluster directory
OPENFSD_CLUSTER_SPARE_AFTER|Cluster|dur|Spare takes over after|A silent member's vote goes to a spare after this long. off: never.|5m
CATALOG
}

cat_field() { catalog | awk -F'|' -v k="$1" -v f="$2" '$1==k{print $f}'; }

is_metar() { # as metar_url_problem in src/app/metar.c
    local LC_ALL=C h rest=${1#*'{station}'}
    [[ $1 =~ ^https?://[^/@]+/ ]] && [ ${#1} -lt 512 ] || return 1
    h=${BASH_REMATCH[0]}
    case $1 in *[!!-~]* | *\"* | *\\*) return 1 ;; esac
    case $h$rest in *'{station}'*) return 1 ;; esac
    [ "$rest" != "$1" ]
}
is_tiers() { # as fsd_tiers_parse in src/fsd/tiers.c
    case $1 in off | 0 | default | on) return 0 ;; esac
    awk -F, '{ for (i = 1; i <= NF; i++) {
            if (NF > 8 || split($i, p, ":") != 2 || p[2] !~ /^[0-9]+$/ || p[2] + 0 > 60000 || p[2] + 0 < ms) exit 1
            ms = p[2] + 0
            if ((p[1] == "*") != (i == NF)) exit 1
            if (i < NF && (p[1] !~ /^[0-9]+(\.[0-9]+)?$/ || p[1] + 0 <= nm || p[1] + 0 > 1000)) exit 1
            nm = p[1] + 0
        } }' <<<"$1"
}

# validate KEY VALUE: prints what is expected and fails when VALUE does not fit. An empty value is the default.
validate() {
    local k=$1 v=$2 t min='' max='' n
    local -a list=()
    t=$(cat_field "$k" 3)
    case $v in *$'\n'*) echo "one line"; return 1 ;; esac
    [ -z "$v" ] && return 0
    case $t in int:* | num:* | dur:*) min=${t#*:} max=${min#*-} min=${min%-*} t=${t%%:*} ;; esac
    case $t in
    int)
        if [[ ! $v =~ ^[0-9]{1,9}$ ]] || { [ -n "$min" ] && [ $((10#$v)) -lt "$min" ]; } || { [ -n "$max" ] && [ $((10#$v)) -gt "$max" ]; }; then
            echo "a whole number${max:+ from $min to $max}"
            return 1
        fi
        ;;
    num) if ! in_range "$v" "$min" "$max"; then echo "a number from $min to $max"; return 1; fi ;;
    01) case $v in 0 | 1) ;; *) echo "0 or 1"; return 1 ;; esac ;;
    onoff) case $v in on | off) ;; *) echo "on or off"; return 1 ;; esac ;;
    dur)
        if [ "$v" = off ] || [ "$v" = 0 ]; then
            # for these the server has no "off"
            case $k in OPENFSD_FLIGHT_PLAN_RELINK | OPENFSD_FSD_IDLE_TIMEOUT) n=0 ;; *) return 0 ;; esac
        elif [[ $v =~ ^([0-9]{1,7})([smhd]?)$ ]]; then
            n=$((10#${BASH_REMATCH[1]}))
            case ${BASH_REMATCH[2]} in m) n=$((n * 60)) ;; h) n=$((n * 3600)) ;; d) n=$((n * 86400)) ;; esac
        else
            echo "a time such as 90s, 30m, 6h or 1d"
            return 1
        fi
        if [ -n "$min" ] && [ "$n" -lt "$min" ]; then echo "at least $(span "$min")"; return 1; fi
        if [ -n "$max" ] && [ "$n" -gt "$max" ]; then echo "at most $(span "$max")"; return 1; fi
        ;;
    addr | addrs)
        if [ "$k" = OPENFSD_HTTP_ADDR ] && [ "$v" = off ]; then
            echo "an address: openfsdctl needs the website to see whether the server is well. 127.0.0.1:8000 hides it from everyone else"
            return 1
        fi
        [ "$v" = off ] && return 0
        read -ra list <<<"${v//,/ }"
        if [ ${#list[@]} -gt 8 ]; then echo "8 addresses at most"; return 1; fi
        if [[ $v =~ [^,\ ]\ +[^,\ ] ]]; then echo "commas between the addresses"; return 1; fi
        for n in ${v//,/ }; do
            if [ "$t" = addr ] && [ "$n" != "$v" ] || ! is_listen "$n"; then
                if [ "$t" = addr ]; then echo "an address and port such as 0.0.0.0:6810 or :8000$([ "$k" = OPENFSD_HTTP_ADDR ] || echo ", or off")"
                else echo "an address and port such as 127.0.0.1:6809 (officially unsupported), several with commas between them, or off"; fi
                return 1
            fi
        done
        ;;
    host) if ! is_host "$v"; then echo "a name or an IP address, without a port, such as fsd.example.org"; return 1; fi ;;
    ip) if ! is_ip "$v"; then echo "an IP address such as 127.0.0.1"; return 1; fi ;;
    latlon)
        n=${v#*,}
        if [ "$n" = "$v" ] || ! in_range "${v%%,*}" -80 80 || ! in_range "$n" -180 180; then echo "LAT,LON in degrees, such as 53.42,-6.27"; return 1; fi
        ;;
    metar) [ "$v" = off ] || is_metar "$v" || { echo "off, or an address with {station} in it once, after the host name, such as https://example.org/metar/{station}"; return 1; } ;;
    tiers) is_tiers "$v" || { echo "default, off, or up to 8 pairs of nautical miles and milliseconds, both growing and with * for the last distance, such as 5:400,15:1200,*:2400"; return 1; } ;;
    enum:*) list_has "${t#enum:}" "$v" || { echo "one of ${t#enum:}"; return 1; } ;;
    esac
    return 0
}
in_range() { # NUMBER MIN MAX: a decimal number between them
    [[ $1 =~ ^-?[0-9]{1,6}(\.[0-9]{1,9})?$ ]] && awk -v v="$1" -v a="$2" -v b="$3" 'BEGIN{exit !(v+0>=a+0 && v+0<=b+0)}'
}
is_ip4() {
    local a
    [[ $1 =~ ^([0-9]{1,3})\.([0-9]{1,3})\.([0-9]{1,3})\.([0-9]{1,3})$ ]] || return 1
    for a in "${BASH_REMATCH[@]:1}"; do [ $((10#$a)) -le 255 ] || return 1; done
}
is_ip6() { [[ $1 =~ ^[0-9A-Fa-f:.]+$ ]] && [[ $1 == *:*:* ]] && [[ $1 != *:::* ]]; }
is_ip() { is_ip4 "$1" || is_ip6 "$1"; }
is_host() { # a DNS name, IPv4, or IPv6 with or without brackets
    local h=$1
    case $h in \[*\]) h=${h#[}; is_ip6 "${h%]}"; return ;; esac
    is_ip "$h" && return 0
    [ ${#h} -le 253 ] && [[ $h =~ ^([A-Za-z0-9]([A-Za-z0-9-]{0,61}[A-Za-z0-9])?\.)*[A-Za-z0-9]([A-Za-z0-9-]{0,61}[A-Za-z0-9])?$ ]] && [[ ! $h =~ ^[0-9.]+$ ]]
}
is_listen() { # [ADDRESS]:PORT
    local p=${1##*:} h=${1%:*}
    [ "$h" != "$1" ] && [[ $p =~ ^[0-9]{1,5}$ ]] && [ $((10#$p)) -ge 1 ] && [ $((10#$p)) -le 65535 ] || return 1
    [ -z "$h" ] || is_host "$h"
}
# A value as people may see it: secrets hidden, also the password inside a database's address.
show_value() { # KEY VALUE
    if [ -n "$2" ] && [ "$(cat_field "$1" 3)" = secret ]; then printf '(hidden)'; return; fi
    hide_ "$2"
    printf '%s' "$R"
}
hide_() { # VALUE -> R: without the passwords in a database's address, however it is written (docs/storage.md)
    local v=$1 h='' t='' re="^(.*[[:space:]:])?([A-Za-z_]*password[[:space:]]*=[[:space:]]*)('([^'\\]|\\\\.)*'?|([^[:space:]\\]|\\\\.)*)(.*)\$" n=6
    if [[ $v =~ ^(pg:)?[A-Za-z][A-Za-z0-9+.-]*:// ]]; then
        h=${BASH_REMATCH[0]} re='^(.*[?&])([A-Za-z_]*password=)([^&]*)(.*)$' n=4
        v=${v:${#h}}
        [[ ! $v =~ ^([^:@/]*:)[^@/]*(@.*)$ ]] || v="${BASH_REMATCH[1]}(hidden)${BASH_REMATCH[2]}"
    fi
    # from the last one to the first
    while [[ $v =~ $re ]]; do v=${BASH_REMATCH[1]} t="${BASH_REMATCH[2]}(hidden)${BASH_REMATCH[n]}$t"; done
    # a password with / or @ in it as it is: everything up to the last @ goes
    if [ -n "$h" ] && [[ $v =~ ^([^:@/?]*:).*(@[^@]*)$ ]]; then v="${BASH_REMATCH[1]}(hidden)${BASH_REMATCH[2]}"; fi
    R=$h$v$t
}

# ----------------------------------------------------------------------------
# Node commands (also what a manager runs on a node over SSH)
# ----------------------------------------------------------------------------

# set [--no-restart|--no-wait] KEY=VALUE...: change server settings as one
# transaction (restart, health check, rollback on failure).
# A member of a group restarts only when the others can do without it, and never as the one that leads. FORCE=1: it does.
cluster_let_go() { # FORCE
    [ "${1:-0}" = 1 ] || cluster_spare_me || { log "nothing was changed, because it needs a restart: $CLUSTER_WHY$([ -n "${OPENFSD_CTL_CALLER:-}" ] || [ "${UI_ACTIVE:-0}" = 1 ] || echo " (--force to do it anyway)")"; return 1; }
}
cmd_set() {
    local restart=1 wait=1 kv k v any=0 force=0
    local -a pairs=()
    CHANGED='' # for terrain_chosen
    for kv in "$@"; do
        case $kv in
        --no-restart) restart=0 ;;
        --no-wait) wait=0 ;;
        --force) force=1 ;;
        --stdin) while IFS= read -r k; do case $k in *=*) setting "${k%%=*}"; pairs+=("$REPLY=${k#*=}") ;; '') ;; *) bad_use "expected NAME=VALUE in each line" ;; esac; done ;;
        -*) bad_use "unknown option: $kv" ;;
        *=*) setting "${kv%%=*}"; pairs+=("$REPLY=${kv#*=}") ;;
        *) bad_use "expected NAME=VALUE, got: $kv" ;;
        esac
    done
    [ ${#pairs[@]} -gt 0 ] || bad_use "nothing to set"
    for kv in "${pairs[@]}"; do
        k=${kv%%=*} v=${kv#*=}
        case $k in OPENFSD_*) ;; *) wrong "not a server setting: $k" ;; esac
        local why
        # empty is the default for every setting but this one: the server takes it for "no website"
        [ "$k=$v" != OPENFSD_HTTP_ADDR= ] || v=off
        why=$(validate "$k" "$v") || wrong "$k: expected $why"
        [ -n "${OPENFSD_CTL_CALLER:-}" ] || [ "$(cat_field "$k" 2)" != - ] || log "warning: $k is set by openfsdctl itself when servers become a network (Network, or openfsdctl fleet). A wrong value keeps this server out of it"
    done
    if [ $restart = 1 ]; then
        for kv in "${pairs[@]}"; do
            [ "$(env_get "${kv%%=*}" 2>/dev/null)" = "${kv#*=}" ] || { cluster_let_go $force || return 1; break; }
        done
    fi
    cfg_begin || return 1
    for kv in "${pairs[@]}"; do
        k=${kv%%=*} v=${kv#*=}
        if [ "$(env_get "$k" 2>/dev/null)" != "$v" ] || ! env_get "$k" >/dev/null 2>&1; then
            if [ -z "$v" ]; then cfg_unset "$k"; else cfg_set "$k" "$v"; fi || { cfg_unwritten; return 1; }
            any+=" $k"
        fi
    done
    [ "$any" = 0 ] && { as_root rm -f "$CFG_SNAP"; log "no change"; return 0; }
    for k in ${any#0}; do log "set $k"; done
    [ $restart = 0 ] && { log "$APPLIES_LATER"; return 0; }
    cluster_step_down
    if [ $wait = 0 ]; then svc restart; return; fi
    CHANGED=${any#0}
    cfg_commit
}
cmd_unset() {
    local k restart=1 force=0
    local -a keys=()
    CHANGED='' # for terrain_chosen
    for k in "$@"; do
        case $k in --no-restart) restart=0 ;; --force) force=1; continue ;; -*) bad_use "unknown option: $k" ;; *) setting "$k"; env_get "$REPLY" >/dev/null && keys+=("$REPLY") ;; esac
        [ "$k" = --no-restart ] || any=1
    done
    [ "${any:-0}" = 1 ] || bad_use "which setting?"
    [ ${#keys[@]} -gt 0 ] || { log "no change: not set, the default applies already"; return 0; }
    [ $restart = 0 ] || cluster_let_go $force || return 1
    cfg_begin || return 1
    for k in "${keys[@]}"; do cfg_unset "$k" || { cfg_unwritten; return 1; }; done
    for k in "${keys[@]}"; do log "$k is back to its default"; done
    if [ $restart = 0 ]; then log "$APPLIES_LATER"; else CHANGED=${keys[*]}; cluster_step_down; cfg_commit; fi
}
cmd_list_edit() { # add|del KEY ITEM [--no-restart|--force]
    local op=$1 k=$2 item=$3 cur new
    cur=$(env_or "$k" "")
    if [ "$op" = add ]; then new=$(list_add "$cur" "$item"); else new=$(list_del "$cur" "$item"); fi
    [ "$new" = "$cur" ] && return 0
    cmd_set ${4:+"$4"} "$k=$new"
}

cmd_start() {
    no_args "$@"
    if health; then log "openfsd runs already"; return 0; fi
    svc start 2>/dev/null # wait_healthy says what is wrong, in the server's words
    wait_healthy 120 && log "openfsd runs"
}
srv_halt() { # somebody wants it stopped
    svc stop || return 1
    # one that failed would stay "failed", and count as one that is to run
    [ "$HAS_SYSTEMD" != 1 ] || as_root systemctl reset-failed openfsd 2>/dev/null
    # what finishes an update that was cut short stops it too: it has to know who did
    ! update_unfinished || upd_running || upd_step STOPPED 1 || :
}
cmd_stop() {
    no_args "$@"
    srv_halt || die "openfsd could not be stopped. What systemd says: sudo systemctl status openfsd"
    if systemctl is-enabled --quiet openfsd 2>/dev/null; then log "openfsd is stopped. It starts again with this machine, or with: sudo openfsdctl start"
    else log "openfsd is stopped. To start it again: sudo openfsdctl start"; fi
}
cmd_restart() { # [--force]
    local a force=0
    for a in "$@"; do case $a in --force) force=1 ;; *) bad_use "unknown argument: $a" ;; esac; done
    if [ $force = 0 ] && ! cluster_spare_me; then die "not restarting: $CLUSTER_WHY (--force to restart anyway)"; fi
    cluster_step_down
    svc restart 2>/dev/null
    wait_healthy 120 && log "openfsd runs again"
}
cmd_get() { # NAME
    [ $# = 1 ] || bad_use "get takes one NAME"
    case $1 in -*) bad_use "unknown option: $1" ;; esac
    setting "$1"
    env_get "$REPLY"
    echo
}
cmd_logs() { # [-f] [-n N]
    local follow=0 n=200 f
    while [ $# -gt 0 ]; do
        case $1 in -f | --follow) follow=1 ;; -n | --lines) need_val "$@"; n=$2; shift ;; -n[0-9]*) n=${1#-n} ;; *) bad_use "unknown argument: $1" ;; esac
        shift
    done
    case $n in *[!0-9]*) bad_use "-n takes a number of lines" ;; esac
    f=$(env_or OPENFSD_LOG_FILE "")
    if [ -n "$f" ] && as_root test -f "$f"; then
        [ ! -t 2 ] || log "from $f. What systemd says about the service: sudo journalctl -u openfsd"
        if [ $follow = 1 ]; then as_root tail -n "$n" -F "$f"; else as_root tail -n "$n" "$f"; fi
        return
    fi
    [ -z "$f" ] || log "the server has not written its log file $f yet. What systemd knows:"
    if [ $follow = 1 ]; then as_root journalctl -u openfsd -o cat -f -n "$n"; else as_root journalctl -u openfsd --no-pager -o short-iso -n "$n"; fi
}

cmd_backup() { # [FILE]
    local f=${1:-} out='' db name rc
    [ $# -le 1 ] || bad_use "one FILE, please"
    case $f in -*) bad_use "unknown option: $f" ;; esac
    if in_cluster; then db=$(cluster_dir)/store.db; else db=$(db_sqlite_path) || die "this server's database is PostgreSQL: back it up with its own tools (pg_dump)"; fi
    as_root install -d -m 0700 -o "$SVC_USER" -g "$SVC_USER" "$DATA/backups"
    name=openfsd-$(in_cluster && echo cluster-)$(date +%Y%m%d-%H%M%S).db
    f=${f:-$DATA/backups/$name}
    case $f in */) as_root test -d "$f" || wrong "there is no folder ${f%/}" ;; esac
    if as_root test -d "$f"; then f=${f%/}/$name; fi
    as_root test -d "$(dirname -- "$f")" || wrong "there is no folder $(dirname -- "$f")"
    if as_root test -L "$f"; then f=$(as_root readlink -f -- "$f"); fi
    ! as_root test -e "$f" || as_root test -f "$f" || wrong "$f is not a file"
    backup_place "$f" "$db" || wrong "$BK_NOT"
    case $f in "$DATA"/*) ;; *) out=1 ;; esac
    # beside the one that has this name already, which stays until the new one is whole. The service user cannot write to
    # a folder that is not ours, and that folder keeps its owner and rights: then it is made in ours, and copied
    BK_TMP=("$f.new.$$" "$DATA/backups/.out.$$")
    if [ -z "$out" ]; then as_svc "$BIN" backup --db "$db" "${BK_TMP[0]}" >/dev/null
    else as_svc "$BIN" backup --db "$db" "${BK_TMP[1]}" >/dev/null &&
        as_root sh -c 'umask 077; cp -- "$1" "$2" && cmp -s -- "$1" "$2"' sh "${BK_TMP[1]}" "${BK_TMP[0]}"; fi &&
        as_root mv -f -- "${BK_TMP[0]}" "$f"
    rc=$?
    backup_clean
    if [ $rc != 0 ]; then
        log "no backup was made$(as_root test -e "$f" && echo "; $f is the one from before")"
        return 1
    fi
    log "backup: $f"
}
real_place() { printf '%s/%s' "$(as_root readlink -f -- "$(dirname -- "$1")")" "${1##*/}"; } # FILE, there or not: without links on the way
# backup_place FILE [DATABASE]: may a copy of the database be put there? Not in the place of the database itself or of what
# belongs to it, by whatever name, and of no other file that is not a backup: a key, the settings, somebody's letters.
# BK_NOT: why not
backup_place() {
    local f=$1 real d s
    BK_NOT=''
    real=$(real_place "$f")
    for d in "${2:-}" "$(db_sqlite_path)" "$(cluster_dir)/store.db"; do
        [ -n "$d" ] || continue
        for s in '' -wal -shm -journal; do
            [ "$real" != "$(real_place "$d")$s" ] && ! as_root test "$f" -ef "$d$s" && continue
            BK_NOT="$f is the server's database itself, not a place for a copy of it. Nothing was changed: choose another name"
            return 1
        done
        case ${real#"$(real_place "$d")"} in
        .before-restore.* | .before-import.* | .from-* | .new-server.* | .old-server.* | .unused.* | .restore | .whole)
            BK_NOT="$f is a name that openfsdctl uses for a database it keeps aside. Nothing was changed: choose another name"
            return 1
            ;;
        esac
    done
    as_root test -s "$f" || return 0
    [ "$(as_root head -c 15 -- "$f" 2>/dev/null | tr -d '\0')" != "SQLite format 3" ] || return 0
    BK_NOT="there is a file $f already, and it is not a backup. Nothing was changed: choose another name"
    return 1
}
BK_TMP=()
backup_clean() { # half a copy is none; also after Ctrl-C (main)
    local f
    for f in "${BK_TMP[@]}"; do as_root rm -f -- "$f" "$f.tmp" "$f.tmp-journal"; done
    BK_TMP=()
}
backup_dirs() { # our own folder, and the one the server writes its regular copies to
    local d
    d=$(env_or OPENFSD_BACKUP_DIR "$DATA/backups")
    printf '%s\n' "$DATA/backups"
    [ "${d%/}" = "$DATA/backups" ] || printf '%s\n' "${d%/}"
}
# backup_list: the copies of the database there are, newest first, one a line: SECONDS SINCE 1970, BYTES, PATH, WORDS
# (tab-separated). When it was made comes from its name: a copy that was brought back from elsewhere has a new date.
backup_list() {
    local d t s f
    { while IFS='' read -r d; do as_root sh -c 'stat -c "%Y %s %n" "$1"/*.db 2>/dev/null' sh "$d"; done < <(backup_dirs)
      # what is left of a restore or an update that went wrong (not a second name of the database itself: db_twins)
      d=$(db_sqlite_path) && as_root sh -c 'for f in "$1".before-restore.* "$1".from-*; do [ "$f" -ef "$1" ] || stat -c "%Y %s %n" "$f" 2>/dev/null; done' sh "$d" | grep -vE -- '-(wal|shm)$'
    } | while read -r t s f; do
        backup_words "$f" "$t"
        printf '%s\t%s\t%s\t%s\n' "$T" "$s" "$f" "$R"
    done | sort -rn
}
backup_words() { # FILE SECONDS -> R: what kind of copy it is; T: when it was made
    local n=${1##*/}
    T=$2 R=$n
    if [[ $n =~ ([0-9]{4})([0-9]{2})([0-9]{2})[T-]([0-9]{2})([0-9]{2})([0-9]{2})(Z?)(\.db)?$ ]]; then
        T=$(epoch "${BASH_REMATCH[1]}-${BASH_REMATCH[2]}-${BASH_REMATCH[3]} ${BASH_REMATCH[4]}:${BASH_REMATCH[5]}:${BASH_REMATCH[6]}${BASH_REMATCH[7]}") || T=$2
        case $n in
        openfsd.db.*) R="kept aside by a restore or an update" ;;
        openfsd-*Z.db) R="scheduled" ;;
        openfsd-cluster-*) R="by hand (the group's data)" ;;
        openfsd-*) R="by hand" ;;
        before-restore-*) R="before a restore" ;;
        whole-*) R="a copy to fetch from another computer" ;;
        pre-update-*) R=${n#pre-update-} R="before the update from ${R%-*-*.db}" ;;
        esac
    fi
}
size_() { # BYTES -> R
    if [ "$1" -lt 1024000 ]; then R="$((($1 + 1023) / 1024)) KB"; elif [ "$1" -lt 1048576000 ]; then R="$(($1 / 1048576)).$(($1 % 1048576 * 10 / 1048576)) MB"
    else R="$(($1 / 1073741824)).$(($1 % 1073741824 / 1024 * 10 / 1048576)) GB"; fi
}
cmd_backups() { # one a line, newest first: DATE, SIZE, FILE; on a terminal also what it is. Programs read the file as the rest of the line
    local t s f w n=0
    while IFS=$'\t' read -r t s f w; do
        size_ "$s"
        [ -t 1 ] || w=''
        printf '%s\t%s\t%s\n' "$(date -d "@$t" '+%Y-%m-%d %H:%M' 2>/dev/null)" "$R" "$f${w:+$'\t'$w}"
        n=1
    done < <(backup_list)
    [ $n = 1 ] || [ ! -t 1 ] || echo "There is no backup yet. To make one: sudo openfsdctl backup"
}

# restore FILE: replace the database with a backup (single server only).
# Status 0 means that the server runs with it. Otherwise it runs with the data it had before, as far as that is possible.
cmd_restore() {
    local f=$1 db kept copy bad why stamp
    in_cluster && die "a cluster member is restored by seeding a new group (docs/runbook.md)"
    db=$(db_sqlite_path) || die "this server's database is PostgreSQL: restore it with its own tools (pg_restore)"
    case $f in */*) ;; *) as_root test -f "$f" || f=$DATA/backups/$f ;; esac
    as_root test -f "$f" || wrong "there is no backup $1. 'openfsdctl backups' lists them"
    as_root "$BIN" backup --check "$f" >&2 || die "$(basename "$f") is damaged, or not a database. Nothing was changed"
    as_root grep -aq password_hash "$f" || die "$(basename "$f") is not a database of openfsd. Nothing was changed"
    ask_first "Replace the database with $(basename "$f")? Everyone is disconnected, and what changed since then is lost: new accounts, passwords, ratings, flight plans, the server's name and welcome message."
    update_lock 60 || die "$UPDATE_BUSY"
    stamp=$(date +%Y%m%d-%H%M%S)
    copy=$DATA/backups/before-restore-$stamp.db
    cmd_backup "$copy" || copy='' # a damaged database cannot be copied; then its file is kept as it is
    held restore_swap
}
restore_swap() { # (with cmd_restore's f, db, stamp and copy)
    svc stop
    kept=$db.before-restore.$stamp
    if ! root_fn db_replace "$db" "$f" "$kept"; then
        svc start 2>/dev/null
        wait_healthy 90 || true
        log "nothing was restored: the backup could not be put in place (is the disk full?). The server has the data it had before"
        return 1
    fi
    svc start 2>/dev/null
    if ! wait_healthy 90; then
        why=${HEALTH#it does not start: } bad=$db.unused.$stamp
        log "the server is not well with this backup ($why): putting the data from before back"
        svc stop
        root_fn db_swap "$db" "$kept" "$bad" && as_root rm -f "$bad" "$bad-wal" "$bad-shm"
        svc start 2>/dev/null
        if wait_healthy 90; then log "nothing was restored: the server does not run with this backup ($why). It runs again with the data it had before"
        else log "nothing was restored: the server did not run with this backup ($why), and it does not run with the data it had before either: ${HEALTH#it does not start: }"; fi
        return 1
    fi
    if [ -n "$copy" ]; then
        as_root rm -f "$kept" "$kept-wal" "$kept-shm" # the copy in the backups has the same data
        as_root sh -c "ls -1t '$DATA/backups'/before-restore-*.db 2>/dev/null | tail -n +4 | xargs -r rm -f"
        kept=$copy
    fi
    log "restored: the server runs with the data of $(basename "$f"). The data from before is kept as $kept"
}

cmd_uninstall() { # [--purge] [--yes]
    local left='' data=0 purge=0 a
    for a in "$@"; do case $a in --purge) purge=1 ;; --yes | -y) ASSUME_YES=1 ;; *) bad_use "unknown argument: $a" ;; esac; done
    [ -e "$CTL" ] || [ -e "$BIN" ] || [ -d "$ETC" ] || [ -d "$DATA" ] || die "there is no openfsd on this machine"
    ask_first "$(uninstall_text $purge)"
    update_lock 60 || die "$UPDATE_BUSY"
    held uninstall_go
}
uninstall_go() { # (with cmd_uninstall's left, data and purge)
    local mine=0
    ! unit_is_ours "$UNIT" || mine=1 # then its program is ours too, however damaged
    root_fn legacy_settle || die "a move from an older server is not finished; see above"
    if as_root test -f "$OLDD/parts"; then
        log "the older server this one replaced stays stopped, with its files where they are. To have it back, install openfsd again and run: openfsdctl legacy-rollback"
    fi
    root_fn data_is_theirs && data=1 # looked at first: what it goes by is removed below
    # after legacy-rollback the unit and the program of these names can be the older server's
    if unit_is_ours "$UNIT"; then
        svc stop 2>/dev/null
        as_root systemctl disable openfsd >/dev/null 2>&1
        as_root rm -f "$UNIT" "$DROPIN" "$DROPIN_DIR/20-low-ports.conf"
        as_root rmdir "$DROPIN_DIR" 2>/dev/null
    elif unit_taken; then
        left+="  the service openfsd.service: it is an older server's"$'\n'
    fi
    # what lets people in, while $CONF still says which of it is ours
    while IFS= read -r a; do [ -z "$a" ] || fw_close "$a"; done < <(fw_ours)
    [ "$(conf_or CADDY "")" = ours ] && have caddy && left+="  the web server Caddy, which was installed for HTTPS (your package manager removes it)"$'\n'
    caddy_remove && log "took the website out of Caddy"
    as_root systemctl disable --now openfsd-update.timer >/dev/null 2>&1
    as_root systemctl stop openfsd-update.service >/dev/null 2>&1 # no update is going on, but terrain may be fetched
    if [ $mine = 1 ] || bin_is_ours "$BIN"; then as_root rm -f "$BIN"; elif [ -e "$BIN" ]; then left+="  $BIN: an older server's program"$'\n'; fi
    as_root rm -f "$UPD_SERVICE" "$UPD_TIMER" "$CTL" "$COMPLETION"
    [ "$HAS_SYSTEMD" = 1 ] && as_root systemctl daemon-reload
    root_fn terrain_remove
    if [ $purge = 0 ]; then
        purge_dir "$SHARE" "programs and tools"
        as_root rm -rf "$CACHE"
        log "openfsd is removed. Kept: the accounts and backups in $DATA, the settings in $ETC, and the log $LOGF. Installing openfsd again finds them"
        [ -n "$left" ] && log "left as it is:"$'\n'"${left%$'\n'}"
        return 0
    fi
    if [ $data = 1 ]; then
        left+="  $DATA: an older server's data is or was in it (this server's own files there: openfsd-v2.key, backups, *.new-server.*)"$'\n'
    else
        purge_dir "$DATA" "an older server's database"
    fi
    if ! id "$SVC_USER" >/dev/null 2>&1; then
        :
    elif [ $data = 0 ] && as_root test -f "$NOT_OURS" && ! not_ours "user $SVC_USER"; then
        as_root userdel "$SVC_USER" 2>/dev/null
    else
        left+="  the user $SVC_USER: it was here before, or nothing says that it was not"$'\n'
    fi
    purge_dir "$SHARE" "programs and tools"
    purge_dir "$ETC" "the settings, and what is kept of an older server"
    as_root rm -rf "$CACHE"
    if [ -f "$LOGF" ]; then as_root rm -f "$LOGF"; LOGF=/dev/null; fi
    log "openfsd is removed, with its accounts, backups and settings"
    [ -n "$left" ] && log "left as it is:"$'\n'"${left%$'\n'}"
    return 0
}
uninstall_text() { # PURGE: what goes and what stays, before the question
    local n fw some="the accounts"
    say() { wrap_ 78 "$1" "${2:-}"; printf '%s\n' "${WRAP[@]}"; }
    site_read >/dev/null 2>&1
    case ${IS_COUNT:-} in '') ;; 1) some="1 account" ;; *) some="$IS_COUNT accounts" ;; esac
    n=$(curl -s -m 3 "$(http_base)/api/v1/online" 2>/dev/null | jq '.clients | length' 2>/dev/null)
    fw=$(fw_ours | paste -sd' ' -)
    echo "This removes openfsd from this machine:"
    say "  - the server stops$([ "${n:-0}" = 0 ] || echo " (clients connected now: $n)")" "    "
    say "  - its program, its service and openfsdctl are deleted" "    "
    [ -z "$fw" ] || say "  - the ports it opened in the firewall are closed again: $fw" "    "
    if as_root test -f "$CADDY_DIR/openfsd.caddy"; then say "  - its website is taken out of Caddy (HTTPS)" "    "; fi
    [ "$1" = 0 ] || say "  - ALL ITS DATA IS DELETED: $some, every backup in $DATA/backups, the settings, and the server's key, so that its join link never works again" "    "
    [ "$1" = 1 ] || say "It keeps $some and the backups in $DATA, and the settings in $ETC. Installing openfsd again brings it back as it was."
    if in_cluster || [ "$(fleet_count)" -gt 1 ]; then say "It belongs to the network $(fleet_network). Take it out there first (in the console: Network), or the others go on looking for it."; fi
    if [ "$1" = 1 ]; then
        printf 'There is no way back. To keep a copy, answer n and run:\n  sudo openfsdctl backup FILE\nDelete everything?'
    else
        printf 'Remove openfsd?'
    fi
}
not_ours() { as_root grep -qxF "$1" "$NOT_OURS" 2>/dev/null; }
# (root) Is $DATA, or was it, an older server's? Any sign of that is enough.
data_is_theirs() {
    [ -d "$DATA" ] || return 1
    not_ours "folder $DATA" && return 0
    unit_taken && return 0
    [ "$(stat -c %U "$DATA")" = "$SVC_USER" ] || return 0
    db_is_old "$DATA/openfsd.db" && return 0
    # put back there by legacy-rollback, or after a move that failed
    [ ! -f "$OLDD/parts" ] && grep -qsE $'^(olddb|owner|place)\t' "$OLDD/parts.done"
}
purge_dir() { # DIR WHAT: everything in it but an older server's database and the record of it (cmd_uninstall's left)
    as_root test -d "$1" || return 0
    if not_ours "folder $1"; then
        left+="  $1: it was here before openfsd was installed"$'\n'
        return 0
    fi
    as_root find "$1" -mindepth 1 -maxdepth 1 ! -name '*.old-server.*' ! -name 'old-server*' ! -name not-ours -exec rm -rf {} +
    # the list of what is not ours goes last, with the folder
    if [ "$(as_root ls -A "$1")" = not-ours ]; then as_root rm -f "$1/not-ours"; fi
    as_root rmdir "$1" 2>/dev/null || left+="  $1: $2"$'\n'
}

# ---- the command line: help, checks, questions ---------------------------------

cli_help_text() {
    cat <<'CLIHELP'
@status
status [--json]
Whether the server runs, who is online, the join link, version and updates.
Exit status: 0 healthy, 3 not. --json: the same for scripts.
Without root it leaves out what only root can read.
@logs
logs [-f] [-n LINES]
What the server wrote: the last 200 lines, oldest first. With the setting
log_file they come from that file.
  -f, --follow      keep printing new lines (ctrl-c ends it, not the server)
  -n, --lines N     how many lines
@link
link
The join link: your users open it, or paste it into the openfsd client.
@health
health
For monitoring: "healthy" and exit status 0, or what is wrong and 1.
It needs no root, unless the website has another address than port 8000.
@version
version
The version of the server. 'openfsdctl --version' also says openfsdctl's own.
@start
start
Start the server and wait until it is healthy. It also starts by itself
with the machine.
@stop
stop
Stop the server. Everyone online is disconnected. It stays stopped until
'openfsdctl start' or the next start of the machine.
@restart
restart [--force]
Restart the server and wait until it is healthy. Clients come back by
themselves within seconds.
  --force           also when the servers it shares its data with cannot
                    spare it
@settings
settings [WORD] [--changed] [--json]
Every setting with its value. With a WORD: the settings about it, explained.
  --changed         only those that are not at their default
Examples:  openfsdctl settings demo
           openfsdctl settings --changed
@get
get NAME
The value of one setting, for scripts. An empty line: it is not set, and the
default applies.
Example:   openfsdctl get demo_pilots
@set
set NAME=VALUE... [--no-restart] [--stdin] [--force]
Change settings. All values are checked first. Then the server restarts, and
if it does not come up healthy, the old settings are put back.
  --no-restart      only write them: they apply from the next restart
  --stdin           read lines of NAME=VALUE from standard input: a password
                    or token does not show in the list of programs then
  --force           also when the servers it shares its data with cannot
                    do without it now
Examples:  openfsdctl set demo_pilots=0
           openfsdctl set v2_max_per_ip=50 backup_interval=1h
@unset
unset NAME... [--no-restart] [--force]
Put settings back to their defaults. Restarts the server, like set.
@setup
setup
Go through the answers of the installation again: name, address, website,
HTTPS, backups, updates. It starts from how the server is set up now, and
changes only what you change. HTTPS, firewall and service are put right too.
@backup
backup [FILE]
Copy the database while the server runs, without FILE into
/var/lib/openfsd/backups. FILE can also be a folder, such as a USB drive's.
It holds your users and their password hashes: keep copies on another machine,
in a safe place.
@backups
backups
The backups on this machine, newest first.
@restore
restore FILE [--yes]
Replace the database with a backup: a name from 'openfsdctl backups', or a
path. Users and changes since that backup are lost; the present database is
kept beside it. The server restarts. Asks first; --yes does not.
@update
update [--check] [--version V|--bundle FILE] [--force] [--yes]
Install the newest release. The database is copied first, and the old version
comes back by itself if the new one does not come up healthy.
  --check           only say whether there is one
  --version V       this release, such as v2.1.0
  --bundle FILE     from a file, without downloading
  --force           also when the server is not healthy now
@rollback
rollback [--force] [--yes]
Go back to the version from before the last update. Asks first; --yes does
not. --force: also while another core server is off (nobody can log in then).
@auto-update
auto-update [on|off] [OPTIONS]
Automatic updates: show how they are set, or change it.
  --channel C       stable: releases. beta: release candidates too.
                    dev: every development build
  --window 02-05    only between these hours, this machine's time
  --window any      at any time
  --soak 24         hours to wait after a release is published
  --stagger 30      minutes between the servers of a network
The timer looks every hour. To have it look, and update, now:
  sudo systemctl start openfsd-update
@firewall
firewall
Open the ports this server needs in ufw or firewalld, and list them for a
firewall elsewhere (your hosting company's, for example).
@terrain
terrain
Fetch the terrain file now, if this server lacks it: the heights of the earth,
so that hills block radio. The setup and updates do that by themselves.
@fleet
fleet COMMAND
Several servers as one network, managed from here over SSH (key, no password).
  list [--json]         the servers
  status [--json]       how they are. Status 1 when one is not healthy
  add USER@HOST [--name N] [--role R] [--host ADDRESS] [--region G]
      [--cluster-addr IP:PORT] [--replace] [--force]
                        R: edge (takes clients; the default), relay (passes
                        traffic on between regions), or a member of a core on
                        several servers: voter, witness (only votes), spare
  edit NAME [--ssh USER@HOST] [--host ADDRESS] [--region G] [--name NEW]
  remove NAME [--force] take it out and stop it; --force: it does not answer
  restart [NAME...]     one at a time
  update [VERSION] [NAME...]
                        to the newest release or VERSION, one at a time
  set NAME=VALUE... [SERVER...] [--stdin]
                        settings of all of them, or of these servers
  make-group USER@HOST USER@HOST [voter|witness] [--id ID] [--addr IP:PORT]
                        the accounts on three servers: this and two new ones.
                        --cancel: back to one, after a try that was cut short
  sync [--from NAME]    the newest list for all, and what each missed while it
                        was off. --from: which is right when two are different
  push                  this server's list for all
  connect USER@HOST     manage a network from a machine that is no server
  --yes                 does not ask first (--replace is a question of its own:
                        take a machine where openfsd runs already; and so is
                        add --force: while a server of the core is off)
A server that does not answer is left out and named at the end (status 1).
@cluster
cluster ARGUMENTS
'openfsd cluster' with this server's settings: status, add, remove, ...
(docs/runbook.md).
@key
key
This server's public key, which clients pin.
@bundle
bundle [FILE]
Pack what is installed here, to install the same on a machine without
internet access.
@install
install [OPTIONS]
Install openfsd on this machine. On a terminal it asks what it needs to know.
Where it is installed and runs, it is updated: a version that does not run
well is taken back.
  --yes                 no questions: the defaults, and the options below
  --host ADDRESS        the name or address your users connect to
  --server-name NAME, --location PLACE
                        the name and the place they see
  --domain DOMAIN       the website with HTTPS on this domain
  --web-port N, --client-port N
                        other ports than 8000 (TCP) and 6810 (UDP)
  --demo N              N simulated aircraft
  --name NAME           what this server is called in its network
  --version V, --channel stable|beta|dev, --bundle FILE, --source DIR|REF
                        what to install
  --migrate DATABASE    bring over an older server's accounts
  --fresh               leave an older server alone
  --no-start, --no-firewall, --no-https, --no-backups, --no-auto-update
                        leave that out
  --legacy-fsd, --no-legacy-fsd
                        port 6809, classic clients: OFFICIALLY UNSUPPORTED
@migrate-legacy
migrate-legacy [DATABASE]
Bring over the accounts of an older openfsd: from its openfsd.db, an export
or a postgres:// address. Without one: the older server on this machine.
@legacy-rollback
legacy-rollback [--yes]
Stop this server and start the older one it replaced again.
@uninstall
uninstall [--purge] [--yes]
Remove openfsd from this machine. The database, backups and settings stay.
With --purge they go too: users, backups and the server's key are gone for
good. The ports it opened in the firewall are closed, and its website is taken
out of Caddy. Asks first and says what goes; --yes does not ask.
@completion
completion bash
Complete commands and settings with the tab key. Installed with openfsd;
elsewhere:  source <(openfsdctl completion bash)
@console
console
The menus: the same as openfsdctl without a command.
CLIHELP
}
# The options of COMMAND, and the words after it (of fleet), as its help has them. Tab completion lives on this.
cli_options() { cli_section "$1" | awk 'NR==1 || /^ +/ && !/openfsdctl/' | grep -oE -- '(^|[^[:alnum:]-])--?[a-z][a-z-]*' | sed 's/^[^-]//' | sort -u; }
cli_words() { cli_section "$1" | sed -n 's/^  \([a-z][a-z-]*\).*/\1/p'; }
cli_section() { cli_help_text | awk -v c="@$1" '/^@/{on=$0==c; next} on'; }
cli_help() { # COMMAND: its section of cli_help_text, the first line as usage
    cli_help_text | awk -v c="@$1" '$0==c{on=1; n=0; next} /^@/{on=0} on{n++; if(n==1) print "Usage: openfsdctl " $0 "\n"; else print; f=1} END{exit !f}'
}
cli_commands() { cli_help_text | sed -n 's/^@//p'; }

# The nearest of the words on stdin to WORD, when one is near enough.
nearest() {
    awk -v w="$1" 'function min(a,b){return a<b?a:b}
    function dist(a,b,  i,j,c,d,la,lb){la=length(a);lb=length(b);for(i=0;i<=la;i++)d[i,0]=i;for(j=0;j<=lb;j++)d[0,j]=j
        for(i=1;i<=la;i++)for(j=1;j<=lb;j++){c=substr(a,i,1)!=substr(b,j,1);d[i,j]=min(min(d[i-1,j]+1,d[i,j-1]+1),d[i-1,j-1]+c)
            if(i>1&&j>1&&substr(a,i,1)==substr(b,j-1,1)&&substr(a,i-1,1)==substr(b,j,1))d[i,j]=min(d[i,j],d[i-2,j-2]+1)}
        return d[la,lb]}
    {x=dist(w,$0); if(index($0,w)==1)x=min(x,1); if(best==""||x<bx){best=$0;bx=x}} END{if(best!=""&&bx<=(length(w)+1)/3)print best; else exit 1}'
}
bad_use() { # MESSAGE: wrong arguments; says how it is meant. Status 2
    printf '%serror:%s %s\n' "${C_ERR:-}" "${C_0:-}" "$1" >&2
    if [ -n "${CLI_CMD:-}" ]; then
        printf 'Usage: openfsdctl %s\n' "$(cli_help_text | awk -v c="@$CLI_CMD" 'p{print;exit} $0==c{p=1}')" >&2
        printf "More: openfsdctl help %s\n" "$CLI_CMD" >&2
    else
        echo "All commands: openfsdctl help" >&2
    fi
    exit 2
}
# need_val "$@": the option $1 has a value after it
need_val() { [ $# -ge 2 ] && [ -n "$2" ] && case $2 in --*) false ;; esac || bad_use "$1 needs a value"; }
no_args() { [ $# = 0 ] || [ -n "${OPENFSD_CTL_CALLER:-}" ] || bad_use "unknown argument: $1"; }

# ask_first QUESTION: before something that cannot be undone. --yes, a manager and the console have asked already.
ask_first() { # QUESTION [if-asked]: with if-asked, no terminal to ask on is a yes (updates by a script)
    local a
    [ "${ASSUME_YES:-0}" = 1 ] || [ -n "${OPENFSD_CTL_CALLER:-}" ] || [ "${UI_ACTIVE:-0}" = 1 ] && return 0
    [ -t 0 ] && [ -t 2 ] || { [ "${2:-}" = if-asked ] && return 0; die "nothing was changed: without a terminal to ask on, this needs --yes"; }
    printf '%s [y/N] ' "$1" >&2
    read -r a
    case $a in y* | Y*) return 0 ;; esac
    echo "Nothing was changed." >&2
    exit 1
}
# Everything that reads /etc/openfsd or changes something runs as root as a whole: one password, no half answers.
cli_elevate() { # ARG...
    [ "$(id -u)" = 0 ] && return 0
    [ "$OS" = Linux ] && installed || return 0 # another machine that only manages servers needs no root
    local me look=0
    me=$(self_script) || return 0
    case $1 in health | status | facts | link | key) look=1 ;; esac
    if have sudo; then
        if sudo -n true 2>/dev/null || { [ -t 2 ] && [ $look = 0 ]; }; then exec sudo -- "$me" "$@"; fi
        if [ -t 2 ] && [ "$1" != health ] && sudo -v; then exec sudo -- "$me" "$@"; fi
    fi
    # monitoring and people without the right to be root: these answer all the same, with what everyone can see
    [ $look = 1 ] || { have sudo || die "run this as root (sudo is not installed)"; die "this needs root: sudo openfsdctl $*"; }
    NO_ROOT=1
}

# setting NAME -> its full name in REPLY; also short and in small letters (demo_pilots)
setting() {
    local k=${1^^}
    k=OPENFSD_${k#OPENFSD_}
    REPLY=$k
    [ -n "$(cat_field "$k" 1)" ] && return 0
    [ -n "${OPENFSD_CTL_CALLER:-}" ] && { case $k in *[!A-Z0-9_]*) ;; *) return 0 ;; esac; } # a newer manager may know more
    local n
    n=${k#OPENFSD_}
    n=$(catalog | cut -d'|' -f1 | sed 's/^OPENFSD_//' | tr A-Z a-z | nearest "${n,,}") && n=" Did you mean $n?" || n=''
    wrong "there is no setting $1.$n All of them: openfsdctl settings"
}
cmd_settings() {
    local w='' changed=0 json=0 g k grp t label help def cur n=0 last=''
    while [ $# -gt 0 ]; do
        case $1 in --changed) changed=1 ;; --json) json=1 ;; -*) bad_use "unknown option: $1" ;; *) [ -z "$w" ] || bad_use "one word, please"; w=${1,,} w=${w#openfsd_} ;; esac
        shift
    done
    if [ $json = 1 ]; then
        while IFS='|' read -r k grp t label help def; do
            if cur=$(env_get "$k"); then g=1; else g=0; fi
            printf '%s\x1f%s\x1f%s\x1f%s\x1f%s\x1f%s\x1f%s\n' "$k" "$g" "$(show_value "$k" "$cur")" "$def" "$t" "$label" "$help"
        done < <(catalog) | jq -Rn '[inputs | split("\u001f") | {name:.[0], set:(.[1]=="1"), value:(if .[1]=="1" then .[2] else null end), default:.[3], type:.[4], label:.[5], help:.[6]}]'
        return
    fi
    for g in Network Voice Limits Performance Health Backups Storage Cluster -; do
        while IFS='|' read -r k grp t label help def; do
            [ "$grp" = "$g" ] || continue
            [ -z "$w" ] || case ${k,,}${label,,} in *"$w"*) ;; *) continue ;; esac
            if cur=$(env_get "$k"); then cur=$(show_value "$k" "$cur"); else [ $changed = 1 ] && continue; cur=; fi
            [ "$g" = "$last" ] || { [ $n = 0 ] || echo; printf '%s%s%s\n' "$C_B" "$([ "$g" = - ] && echo "Set by openfsdctl itself (roles, clusters)" || echo "$g")" "$C_0"; last=$g; }
            k=${k#OPENFSD_} n=$((n + 1))
            printf '  %-24s %s%-22s%s %s\n' "${k,,}" "$([ -n "$cur" ] || printf %s "$C_D")" "${cur:-${def:-not set}}" "$C_0" "$label"
            if [ -n "$w" ]; then local -a L; wrap_into L 72 "$help"; printf '      %s\n' "${L[@]}"; fi
        done < <(catalog)
    done
    if [ $n = 0 ]; then
        [ -n "$w" ] && wrong "no setting about \"$w\". All of them: openfsdctl settings"
        echo "Every setting is at its default."
        return 0
    fi
    [ -n "$w" ] || [ ! -t 1 ] || printf '\nExplained: openfsdctl settings WORD    Change: openfsdctl set NAME=VALUE\n'
}

out_width() { # OUT_W: the columns of the terminal the output goes to; 0: a file or a pipe. Not for $(...), which is one
    OUT_W=0
    [ -t 1 ] || return 0
    local s
    s=$(stty size 2>/dev/null </dev/tty)
    s=${s#* }
    [[ $s =~ ^[0-9]+$ ]] && [ "$s" -ge 40 ] && OUT_W=$s
    return 0
}
st_row() { # LABEL TEXT [COLOUR]: on a terminal, long text goes on below itself
    local l=$1 t
    [ -n "${OUT_W:-}" ] || out_width
    if [ "$OUT_W" = 0 ]; then printf '  %-10s %s\n' "$1" "$2"; return; fi
    wrap_ $((OUT_W - 14)) "$2"
    for t in "${WRAP[@]}"; do printf '  %-10s %s\n' "$l" "${3:-}$t$C_0"; l=''; done
}
cmd_status() { # [--json]
    local -A F=()
    local k v b word a json=0
    for a in "$@"; do case $a in --json) json=1 ;; *) bad_use "unknown argument: $a" ;; esac; done
    if [ $json = 1 ]; then
        v=$(cmd_facts)
        jq -Rn '[inputs | capture("^(?<key>[^=]+)=(?<value>.*)$")] | from_entries
            | with_entries(if .key == "healthy" or .key == "installed" or .key == "systemd" or .key == "witness" then .value = (.value == "1")
                elif .value == "" then .value = null
                elif (.key | test("_(mb|ms|serial|proto|level)$|^(sessions|fsd_clients|compat)$")) then .value = ((.value | tonumber?) // .value) else . end)' <<<"$v"
        case $'\n'$v$'\n' in *$'\n'healthy=1$'\n'*) return 0 ;; *) return 3 ;; esac
    fi
    while IFS='=' read -r k v; do F[$k]=$v; done < <(cmd_facts 2>/dev/null)
    if [ "${F[installed]}" != 1 ]; then
        echo "openfsd is not installed on this machine. To install it: sudo openfsdctl install"
        return 3
    fi
    case ${F[state_kind]} in ok) k=$C_OK ;; warn) k=$C_WARN ;; *) k=$C_ERR ;; esac
    word="$k$G_DOT ${F[state]}$C_0"
    [ -n "${F[since_epoch]}" ] && word+=" since $(when "${F[since_epoch]}")"
    printf '%sopenfsd%s on %s: %s\n\n' "$C_B" "$C_0" "${F[node_name]:-${F[hostname]}}" "$word"
    [ -z "${F[problem]}" ] || st_row Problem "${F[problem]}"
    if [ "${F[healthy]}" = 1 ]; then
        st_row Online "${F[fsd_clients]:-0} clients"
    else
        [ "${F[active]}" = active ] || st_row "Start it" "sudo openfsdctl start"
        st_row "Find out" "sudo openfsdctl logs -n 30"
    fi
    [ "${F[role]:-all}" = all ] || st_row Role "${F[role]}${F[edge_id]:+ (edge ${F[edge_id]})}"
    [ -z "${F[cluster_id]}" ] || st_row Cluster "${F[cluster_id]}, member ${F[cluster_node]}, $([ "${F[cluster_writable]:-}" = true ] && echo "in order" || echo "cannot write: too few members answer")"
    for k in $(fsd_public_ports); do st_row "Port $k" "open to classic clients: officially unsupported, unencrypted"; done
    v="${F[version]}"
    if [ -n "${F[update_available]}" ]; then v+=", ${C_WARN}${F[update_available]} is out${C_0}: sudo openfsdctl update"
    elif [ "${F[update_kind]}" = newest ]; then
        v+=", the newest release"
        k=$(epoch "${F[last_check]}") && [ $(($(now) - k)) -gt 172800 ] && v+=" when it last looked, $(when "$k")"
    fi
    st_row Version "$v"
    if [ -n "${NO_ROOT:-}" ]; then
        st_row "" "Settings, updates and backups are left out: only root can read them (sudo openfsdctl status)"
    else
        st_row Updates "$([ "${F[auto_update]}" = on ] && echo "automatic (${F[channel]})" || echo "by hand; automatic: sudo openfsdctl auto-update on")"
        case ${F[update_kind]}:${F[update_status]} in new:* | newest:* | updated:* | undone:* | :*) ;; *) st_row "" "${F[update_status]}" ;; esac
        [ -z "${F[update_undone]}" ] || st_row Undone "${F[update_undone]}" "$C_WARN"
        b=$(cmd_backups | head -n1)
        if [ -n "$b" ]; then st_row Backup "newest from ${b%%$'\t'*}"; else st_row Backup "${C_WARN}none yet${C_0}: sudo openfsdctl backup"; fi
    fi
    [ "${F[disk_free_mb]:-9999}" -ge 1024 ] || st_row Disk "${C_WARN}${F[disk_free_mb]} MB left${C_0}"
    [ "${F[clock_synced]}" != no ] || st_row Clock "${C_WARN}not synchronized${C_0}: sudo timedatectl set-ntp true"
    [ "${F[healthy]}" = 1 ] || return 3
    # last and on a line of its own: it is long, and people copy it
    [ -z "${F[join_link]}" ] || printf '\n  Join link, for your users:\n%s\n' "${F[join_link]}"
}

cmd_completion() {
    local c
    [ "$#:${1:-}" = 1:bash ] || bad_use "which shell? bash"
    printf '# tab completion for openfsdctl, written by: openfsdctl completion bash\n_openfsdctl() {\n'
    printf '    local cur=${COMP_WORDS[COMP_CWORD]} prev=${COMP_WORDS[COMP_CWORD-1]} keys="%s" words=""\n' "$(catalog | cut -d'|' -f1 | sed 's/^OPENFSD_//' | tr 'A-Z\n' 'a-z ')"
    echo '    COMPREPLY=()'
    printf '    if [ "$COMP_CWORD" = 1 ]; then COMPREPLY=($(compgen -W "%s" -- "$cur")); return; fi\n' "$(cli_commands | tr '\n' ' ')help"
    echo '    case ${COMP_WORDS[1]} in'
    while read -r c; do printf '    %s) words="%s" ;;\n' "$c" "$(cli_options "$c" | tr '\n' ' ')"; done < <(cli_commands)
    printf '    help) words="%s" ;;\n    esac\n' "$(cli_commands | tr '\n' ' ')"
    printf '    if [ "${COMP_WORDS[1]}:$COMP_CWORD" = fleet:2 ]; then words="%s"; fi\n' "$(cli_words fleet | tr '\n' ' ')"
    cat <<'COMP'
    case ${COMP_WORDS[1]}:$prev in
    *:--channel) words="stable beta dev" ;;
    fleet:--role) words="edge relay voter witness spare" ;;
    *:--bundle | *:--source | *:--migrate) COMPREPLY=($(compgen -f -- "$cur")); return ;;
    auto-update:auto-update) words="on off $words" ;;
    completion:*) words="bash" ;;
    esac
    case ${COMP_WORDS[1]}:$cur in
    *:-*) ;;
    get:* | unset:* | settings:*) words=$keys ;;
    set:*) COMPREPLY=($(compgen -W "$keys" -S = -- "$cur")); compopt -o nospace; return ;;
    restore:* | backup:* | bundle:* | migrate-legacy:*) COMPREPLY=($(compgen -f -- "$cur")); return ;;
    esac
    COMPREPLY=($(compgen -W "$words" -- "$cur"))
}
complete -F _openfsdctl openfsdctl
COMP
}
completion_install() { # where bash looks for it when somebody presses tab, if this machine has bash-completion
    local t
    [ -d "$(dirname "$COMPLETION")" ] || return 0
    t=$(mktemp) || return 0
    # by the file just installed: this one may be older
    OPENFSDCTL_SOURCE_ONLY='' "$CTL" completion bash >"$t" 2>/dev/null && [ -s "$t" ] && as_root install -m 0644 "$t" "$COMPLETION" 2>/dev/null
    rm -f "$t"
}

usage() {
    cat <<'USAGE'
Usage: sudo openfsdctl [COMMAND]       without a command: the console (menus)

  status                 is it running, who is online, the join link
  logs [-f]              what the server wrote; -f keeps following
  link                   the join link for your users

  start  stop  restart
  settings [WORD]        all settings and what they do, or those about WORD
  set NAME=VALUE ...     change settings            (get NAME, unset NAME)
  setup                  the questions of the installation again

  backup [FILE]          copy the database          (backups: list them)
  restore FILE           go back to a backup
  update                 install the newest release (update --check: only look)
  rollback               go back to the version before
  auto-update [on|off]   automatic updates

  fleet                  several servers as one network
  firewall  key  bundle  cluster  health  version  terrain  completion
  install  uninstall  migrate-legacy  legacy-rollback

openfsdctl help COMMAND explains one.  Guide: github.com/renorris/openfsd
USAGE
}

# ----------------------------------------------------------------------------
# First-run setup (the wizard), and its non-interactive twin (--yes and flags)
# ----------------------------------------------------------------------------

logo_lines() {
    LOGO=(
        "┌─┐┌─┐┌─┐┌┐┌┌─┐┌─┐┌┬┐"
        "│ │├─┘├┤ │││├┤ └─┐ ││"
        "└─┘┴  └─┘┘└┘└  └─┘─┴┘"
    )
    [ "$G_H" = '-' ] && LOGO=("  ___  _ __   ___ _ __  / _|___  __| |" " / _ \\| '_ \\ / _ \\ '_ \\| |_/ __|/ _\` |" " \\___/| .__/ \\___|_| |_|_| |___/\\__,_|")
}

wiz_welcome() {
    local i text
    logo_lines
    text="${C_B}Welcome.${C_0} openfsd is a shared world for flight simulators and air traffic control clients. This machine becomes a server for it."
    text+=$'\n\n'"A few questions, about two minutes. The server is installed, but does not run yet: it starts when you say so after the last question. Every answer can be changed later with ${C_ACC}sudo openfsdctl${C_0}."
    while :; do
        ui_size
        UI_TITLE='' UI_STEP='' UI_BODY=("")
        if [ "$ROWS" -ge 22 ]; then for i in "${LOGO[@]}"; do UI_BODY+=("  $C_ACC$C_B$i$C_0"); done; UI_BODY+=(""); fi
        wrap_ $((W - 4)) "$text"
        for i in "${WRAP[@]}"; do UI_BODY+=("  $i"); done
        UI_BODY+=("" "  ${C_D}openfsd $(bin_version) on $OS_NAME$C_0")
        UI_HINT="$K_EN start  esc quit"
        ui_draw
        ui_key
        case $KEY in enter | space | right) return 0 ;; esc | q) return 1 ;; esac
    done
}

v_name() {
    [ -n "$(trim "$1")" ] || { echo "Give it a name."; return 1; }
    case $1 in *:* | *[[:cntrl:]]*) echo "A name without a colon."; return 1 ;; esac
    [ ${#1} -le 63 ] || { echo "At most 63 characters."; return 1; }
}
# A name or address as people paste it: without spaces, http:// and what comes after the name
norm_host() {
    local h
    h=$(trim "$1")
    case $h in *://*) h=${h#*://} ;; esac
    h=${h%%/*}
    printf '%s' "${h,,}"
}
v_host() { is_host "$(norm_host "$1")" || { echo "A name or an IP address, without a port, such as fsd.example.org or 203.0.113.10."; return 1; }; }
v_pw() { # bcrypt takes 72 bytes, not characters
    local LC_ALL=C
    [ ${#1} -ge 8 ] && [ ${#1} -le 72 ] || { echo "8 to 72 characters, please."; return 1; }
}
v_pw_opt() { [ -z "$1" ] || v_pw "$1"; }
v_domain() {
    local d
    d=$(norm_host "$1")
    if is_ip "$d"; then echo "That is an IP address, not a name."; return 1; fi
    case $d in *.*) is_host "$d" && return 0 ;; esac
    echo "A full domain name, such as fsd.example.org."
    return 1
}
v_port() { [[ $1 =~ ^[0-9]{1,5}$ ]] && [ $((10#$1)) -ge 1 ] && [ $((10#$1)) -le 65535 ] || { echo "A number from 1 to 65535."; return 1; }; }

# ---- what is here already ----

is_set_up() { [ -n "$(env_or OPENFSD_V2_PUBLIC_HOST "")" ] || [ -n "$(conf_or SERVER_NAME "")" ]; }
went_back() { as_root test -f "$OLDD/parts.done" && ! as_root test -f "$OLDD/parts"; } # legacy-rollback was the last thing done
own_db_exists() { as_root test -f "$(env_or OPENFSD_DB "$DATA/openfsd.db")" && ! places_taken; }
has_accounts() {
    in_cluster && return 0
    case $(env_or OPENFSD_STORE "$(env_or OPENFSD_DB "")") in postgres://* | postgresql://*) return 0 ;; esac
    own_db_exists
}
# What the server says about itself, from its database: IS_NAME, IS_HOST, IS_LOC, IS_URL ("": taken from each
# request), IS_COUNT accounts. From the file, so that it works while the server is stopped; from what the website
# tells everybody when there is no file.
site_read() {
    local j=''
    IS_NAME='' IS_HOST='' IS_LOC='' IS_URL='' IS_COUNT=''
    if ! in_cluster && [ -z "$(env_or OPENFSD_STORE "")" ] && own_db_exists; then
        j=$(as_svc "$BIN" migrate --dry-run --json "$(env_or OPENFSD_DB "$DATA/openfsd.db")" 2>/dev/null)
        [ "$(jq -r '.older' <<<"$j" 2>/dev/null)" = false ] || j=''
    fi
    if [ -n "$j" ]; then
        IS_COUNT=$(jq -r '.accounts' <<<"$j")
        IS_NAME=$(jq -r '.settings.FSD_SERVER_IDENT // ""' <<<"$j")
        IS_HOST=$(jq -r '.settings.FSD_SERVER_HOSTNAME // ""' <<<"$j")
        IS_LOC=$(jq -r '.settings.FSD_SERVER_LOCATION // ""' <<<"$j")
        IS_URL=$(jq -r '.settings.API_SERVER_BASE_URL // ""' <<<"$j")
        return 0
    fi
    j=$(curl -s -m 3 "$(http_base)/api/v1/data/openfsd-servers.json") || return 1
    IS_NAME=$(jq -r '.[0].ident // ""' <<<"$j" 2>/dev/null)
    IS_HOST=$(jq -r '.[0].hostname_or_ip // ""' <<<"$j" 2>/dev/null)
    IS_LOC=$(jq -r '.[0].location // ""' <<<"$j" 2>/dev/null)
    # without an address of its own it answers with the one it was asked by
    IS_URL=$(curl -s -m 3 -H 'Host: none.invalid' "$(http_base)/api/v1/data/status.json" | jq -r '.data.servers[0] // "" | split("/api/")[0] // ""' 2>/dev/null)
    case $IS_URL in *://none.invalid*) IS_URL='' ;; esac
    [ -n "$IS_NAME" ]
}
# Before the first question: is this server set up already (IS_SET), and how. Then the setup starts from that, and
# changes only what is answered differently.
setup_read() {
    IS_SET=0 IS_ACCOUNTS=0 WAS_HOST='' WAS_HTTPS=none WAS_DOMAIN='' W_ASK_PW=1
    IS_NAME='' IS_HOST='' IS_LOC='' IS_URL='' IS_COUNT=''
    installed || return 0
    if has_accounts; then IS_ACCOUNTS=1; site_read; fi
    is_set_up || return 0
    IS_SET=1 WAS_HOST=$(env_or OPENFSD_V2_PUBLIC_HOST "") WAS_HTTPS=$(conf_or HTTPS none) WAS_DOMAIN=$(conf_or DOMAIN "")
    # nobody is asked for a password that is long set; the random one of the first start can still be replaced
    [ $IS_ACCOUNTS = 1 ] && ! first_login && W_ASK_PW=0
    return 0
}
first_login() { # the password of the first start still opens account 1 (the token is lost with the subshell)
    local pw
    pw=$(first_admin_password)
    [ -n "$pw" ] && (API_NODE='' && api_login 1 "$pw") >/dev/null 2>&1
}
addr_same() { [ "${IS_SET:-0}" = 1 ] && [ "$W_HOST" = "$WAS_HOST" ] && [ "$W_HTTPS" = "$WAS_HTTPS" ] && { [ "$W_HTTPS" != caddy ] || [ "$W_DOMAIN" = "$WAS_DOMAIN" ]; }; }
# Is this machine behind another one's address: a router at home, or a cloud provider's network?
behind_nat() { is_private_ip "${W_LAN:-}" && [ -n "${W_PUB:-}" ] && [ "$W_PUB" != "$W_LAN" ]; }

# The answers given as options (--host ...), noted before the questions: each new start of them begins with these.
wiz_given() { # keep|back
    local v
    [ "$1" = back ] || declare -gA GIVEN=()
    for v in W_NAME W_HOST W_LOCATION W_LEGACY W_HTTPS W_DOMAIN W_WEB W_V2 W_FSD W_IDLE W_BACKUPS W_AUTOUPD W_FIREWALL W_DEMO W_ADMIN_PW; do
        if [ "$1" = back ]; then printf -v "$v" %s "${GIVEN[$v]:-}"; else GIVEN[$v]=${!v:-}; fi
    done
    W_ADDR='' W_SIGN_CID='' W_SIGN_PW='' W_SIGNED=''
}

# ---- an older server ----

fsd_port_list() { printf '%s' "$W_FSD" | sed 's/[^,]*://g; s/,/, /g'; }
wiz_where() { # N: where that server's data is, for people
    case ${LG["$1|src"]} in
    postgres) printf 'its PostgreSQL database' ;;
    mysql) printf 'its MySQL database' ;;
    *) printf '%s' "${LG["$1|db"]:-its container}" ;;
    esac
}
wiz_move_text() { # what was found, and what the new server will do with it: short, the choices are below it
    local n=$W_MIGRATE new fwk
    printf 'Found: %s, with %s account%s. ' "${LG["$n|title"]}" "${LG["$n|accounts"]}" "$([ "${LG["$n|accounts"]}" = 1 ] || echo s)"
    if [ "${LG["$n|src"]}" = mysql ]; then
        echo "All come over; the FSD password then opens the website too."
    else
        echo "All come over, with their passwords."
    fi
    printf 'Name: %s. Address: %s%s, website %s\n' "$W_NAME" "$W_HOST" "$([ -n "${LG["$n|host"]:-}" ] || echo " (this machine's)")" "$(web_url)"
    if [ "$W_LEGACY" = 1 ]; then
        echo "Port $(fsd_port_list) stays open, so nobody is cut off. Connecting there is officially unsupported."
    else
        echo "Encrypted only: the clients people have now CANNOT connect any more."
    fi
    new=", encryption (UDP ${W_V2##*:})"
    [ "$W_BACKUPS" = 1 ] && new+=", a backup every $(backup_every)"
    [ "$W_AUTOUPD" = 1 ] && new+=", automatic updates"
    fwk=$(fw_kind)
    [ "$W_FIREWALL" = 1 ] && [ "$fwk" != none ] && new+=", its ports opened in $fwk"
    [ "$W_HTTPS" = caddy ] && new+=", HTTPS for $W_DOMAIN with a free certificate"
    echo "New: ${new#, }."
}
backup_every() { local v; v=$(env_or OPENFSD_BACKUP_INTERVAL 6h); case $v in off | 0) v=6h ;; esac; case $v in 1h) printf hour ;; *h) printf '%s hours' "${v%h}" ;; *m) printf '%s minutes' "${v%m}" ;; *) printf '%s' "$v" ;; esac; }

# Answers not given yet get their defaults: the older server's own, when one is replaced (W_MIGRATE: its index in LG),
# else what this server is set to, else what fits this machine.
wiz_defaults() { # PUBLIC-IP
    local n=${W_MIGRATE:-} pub=$1
    if [ -n "$n" ]; then
        W_NAME=${W_NAME:-${LG["$n|ident"]:-}}
        W_LOCATION=${W_LOCATION:-${LG["$n|location"]:-}}
        if [ -z "${W_HOST:-}" ] && [ -n "${LG["$n|host"]:-}" ]; then
            W_HOST=${LG["$n|host"]}
            W_HTTPS=${W_HTTPS:-keep}
        fi
        # version 0.1 with a certificate of its own: this server leaves HTTPS to Caddy
        if [ -n "${LG["$n|tls"]:-}" ] && [ "${W_HTTPS:-keep}" = keep ]; then
            W_HTTPS=caddy W_DOMAIN=${W_DOMAIN:-${LG["$n|tls"]}}
            case ${LG["$n|web"]:-} in *:443 | *:80) W_WEB=${W_WEB:-:8000} ;; esac
        fi
        # its users' clients connect to 6809 (officially unsupported) and to the website's address: both stay
        W_LEGACY=${W_LEGACY:-1}
        W_WEB=${W_WEB:-${LG["$n|web"]:-:8000}}
        W_FSD=${W_FSD:-${LG["$n|fsd"]:-0.0.0.0:6809}}
        W_IDLE=${W_IDLE:-${LG["$n|idle"]:-}}
    fi
    W_NAME=${W_NAME:-${IS_NAME:-$(conf_or SERVER_NAME "$(hostname -s | tr '[:lower:]' '[:upper:]')")}}
    W_LOCATION=${W_LOCATION:-}
    W_HOST=${W_HOST:-$(env_or OPENFSD_V2_PUBLIC_HOST "$pub")}
    if [ -n "$(fsd_public_ports)" ]; then
        W_LEGACY=${W_LEGACY:-1} W_FSD=${W_FSD:-$(env_get OPENFSD_FSD_LEGACY)}
    fi
    if [ "$(conf_or HTTPS none)" = caddy ] && [ -z "${W_HTTPS:-}" ]; then W_HTTPS=caddy; fi
    [ "${W_HTTPS:-}" = caddy ] && W_DOMAIN=${W_DOMAIN:-$(conf_or DOMAIN "")}
    if [ -z "${W_WEB:-}" ]; then
        W_WEB=$(http_addr)
        # behind Caddy only this machine reaches it: that is not somebody's own choice, and goes with HTTPS
        case $W_WEB in 127.0.0.1:*) if [ "${W_HTTPS:-}" = caddy ] || [ "$(conf_or HTTPS none)" = caddy ]; then W_WEB=:${W_WEB##*:}; fi ;; '') W_WEB=:8000 ;; esac
    fi
    W_V2=${W_V2:-$(env_or OPENFSD_V2_LISTEN 0.0.0.0:6810)}
    [ -n "${W_BACKUPS:-}" ] || case $(env_or OPENFSD_BACKUP_INTERVAL 6h) in off | 0) W_BACKUPS=0 ;; *) W_BACKUPS=1 ;; esac
    W_FIREWALL=${W_FIREWALL:-$([ "$(conf_or FIREWALL on)" = off ] && echo 0 || echo 1)}
    W_AUTOUPD=${W_AUTOUPD:-$([ "$(conf_or AUTO_UPDATE on)" = off ] && echo 0 || echo 1)}
    W_DEMO=${W_DEMO:-$(env_or OPENFSD_DEMO_PILOTS 0)}
    W_LEGACY=${W_LEGACY:-0} W_HTTPS=${W_HTTPS:-none} W_DOMAIN=${W_DOMAIN:-} W_ADMIN_PW=${W_ADMIN_PW:-}
    W_FSD=${W_FSD:-0.0.0.0:6809} W_IDLE=${W_IDLE:-}
}
# The website's address as people type it
dns_value() { if is_private_ip "$W_PUB"; then echo "of its public address"; else echo "$W_PUB"; fi; } # no lookup: not known
web_local() { [ "$W_HTTPS" = none ] && case $W_WEB in 127.* | localhost:* | "[::1]:"*) ;; *) false ;; esac; } # behind the operator's own web server
web_url() {
    local p=${W_WEB##*:}
    case $W_HTTPS in
    caddy) printf 'https://%s' "$W_DOMAIN" ;;
    keep) printf '%s' "${LG["$W_MIGRATE|url"]:-http://$W_HOST:$p}" ;;
    *) if [ -n "${IS_URL:-}" ] && addr_same; then printf '%s' "$IS_URL"; elif web_local; then printf 'http://%s' "$W_WEB"; else printf 'http://%s%s' "$W_HOST" "$([ "$p" = 80 ] || echo ":$p")"; fi ;;
    esac
}

# ---- the questions ----
#
# Each asks one thing, puts the answer into W_* and returns 0; status 1, with nothing changed, when the user goes
# back. So the list of the answers (wiz_ready) can call any of them again.

wiz_name() {
    ui_input "Name your server" "Pilots and controllers see it in their client and on the website. For example DUBLIN or VIRTUAL-OPS." "$W_NAME" "" v_name || return 1
    W_NAME=$(trim "$REPLY")
}

wiz_addr() {
    local k host dom https web def keep=''
    if [ -n "$W_MIGRATE" ]; then keep=${LG["$W_MIGRATE|host"]:-}; elif [ "$IS_SET" = 1 ]; then keep=$WAS_HOST; fi
    def=ip
    [ "$W_HOST" = "$W_PUB" ] || def=other
    [ -z "$W_DOMAIN" ] || def=domain
    [ -z "$keep" ] || [ "$W_HOST" != "$keep" ] || def=keep
    def=${W_ADDR:-$def}
    while :; do
        menu_reset
        [ -z "$keep" ] || menu_add keep "Keep the address it has: $keep" "Nobody has to change anything. $([ -n "$W_MIGRATE" ] && echo "The website stays at $(W_HTTPS=keep W_HOST=$keep web_url).")"
        menu_add domain "A domain name, such as fsd.example.org" "Best when you have one: easy to remember, it stays the same when the server moves, and the website gets HTTPS with a free certificate."
        if is_private_ip "$W_PUB"; then
            menu_add ip "This machine's address: $W_PUB" "Only people in the same home or club network can use it. For people on the internet, take the first answer, or type your router's public address."
        elif behind_nat; then
            menu_add ip "The internet address: $W_PUB" "This machine is behind it, as $W_LAN. At home, forward the server's ports in your router; at a cloud provider, open them in its firewall. The list comes at the end."
            menu_add lan "Only the local network: $W_LAN" "For people in the same home or club network. Nobody else can connect."
        else
            menu_add ip "The internet address: $W_PUB" "Works at once. The website is plain http: a password typed there can be read on the way."
        fi
        menu_add other "Another address" "You type a name or an IP address."
        ui_menu "How will people reach this server?" "The address becomes part of the join link you send them." "$def" || return 1
        k=$REPLY_KEY def=$REPLY_KEY dom='' https=none
        case $k in
        keep)
            host=$keep
            if [ -n "$W_MIGRATE" ]; then https=keep; else https=$WAS_HTTPS dom=$WAS_DOMAIN; fi
            ;;
        domain)
            wiz_domain || continue
            dom=$REPLY
            wiz_https "$dom" || continue
            https=$REPLY host=$dom
            ;;
        ip) host=$W_PUB ;;
        lan) host=$W_LAN ;;
        other)
            ui_input "The address people use" "A name or an IP address, without a port." "$([ "$W_HOST" = "$W_PUB" ] || echo "$W_HOST")" "" v_host || continue
            host=$(norm_host "$REPLY")
            ;;
        esac
        wiz_port tcp "${W_WEB##*:}" "the website" || continue
        web=$REPLY
        [ "$W_V2" = off ] || wiz_port udp "${W_V2##*:}" "the openfsd client" || continue
        [ "$W_V2" = off ] || [ "$REPLY" = "${W_V2##*:}" ] || W_V2=0.0.0.0:$REPLY
        [ "$web" = "${W_WEB##*:}" ] || W_WEB=:$web
        W_ADDR=$k W_HOST=$host W_DOMAIN=$dom W_HTTPS=$https
        return 0
    done
}
# A domain name in REPLY, and whether it leads here
wiz_domain() {
    local dns dom=$W_DOMAIN
    [ -n "$dom" ] || is_ip "$W_HOST" || dom=$W_HOST
    while :; do
        ui_input "Your domain name" "The name people will use, for example fsd.example.org. It has to lead to this machine: where you manage the domain, add a DNS record of type A with this name and the value $(dns_value). That can also be done after the setup." "$dom" "" v_domain || return 1
        dom=$(norm_host "$REPLY")
        busy "Looking up $dom$G_ELL"
        dns=$(resolve_host "$dom")
        case $dns in
        "$W_PUB" | "$W_LAN" | 127.*) ;; # 127: only this machine's own list of names says so
        '')
            ui_confirm "That name leads nowhere yet" "$dom has no address in DNS. That is fine when you add the record now (type A, value $(dns_value)): it takes minutes, sometimes hours, until everybody sees it. From then on people can connect, and HTTPS works." yes "Go on" "Type another name" || continue ;;
        *)
            ui_confirm "That name leads to another machine" "$dom leads to $dns, and this server is at $W_PUB. Nobody finds the server by that name until its DNS record says $W_PUB. With a proxy such as Cloudflare's in between, switch that off for this name: the openfsd client uses UDP, and that does not pass it." no "Use it anyway" "Type another name" || continue ;;
        esac
        REPLY=$dom
        return 0
    done
}
wiz_https() { # DOMAIN: caddy or none, in REPLY
    local def=caddy p
    [ "$W_HTTPS" = none ] && [ "$1" = "$W_DOMAIN" ] && def=none
    while :; do
        menu_reset
        menu_add caddy "Yes (recommended)" "https://$1, with a free certificate. A small web server, Caddy, is installed for it. Ports 80 and 443 must be open to the internet."
        menu_add none "No, plain http" "The website is then http://$1:${W_WEB##*:}. Passwords typed there can be read on the way. To add HTTPS later, run the setup again."
        ui_menu "HTTPS for the website?" "People type their passwords on the website. HTTPS keeps them private." "$def" || return 1
        def=$REPLY_KEY
        while [ "$def" = caddy ]; do
            p=80
            port_taken tcp 80 "$W_MIGRATE" || { p=443; port_taken tcp 443 "$W_MIGRATE"; } || break
            menu_reset
            menu_add again "Look again" "After you have stopped $PORT_NAME, or given it another port."
            menu_add none "Go on without HTTPS" "The website is then http://$1:${W_WEB##*:}. $PORT_NAME can also pass the website on, with its own HTTPS: see \"Behind your own web server\" in docs/install.md."
            ui_menu "Port $p is in use" "$(port_who) has port $p. HTTPS needs 80 and 443 for Caddy." again || continue 2
            def=caddy
            [ "$REPLY_KEY" = none ] && def=none
        done
        REPLY=$def
        return 0
    done
}
port_who() { printf 'The program %s%s' "$PORT_NAME" "$([ "$PORT_PID" = 0 ] || echo " (process $PORT_PID)")"; }
free_port() { # PROTO PORT: the first free one of the usual others
    local p=$2 c
    [ "$1" = udp ] || set -- "$1" $((p + 79)) # 8080 before 8001
    for c in $(($2 + 1)) $((p + 1)) $((p + 2)) $((p + 3)) 8080 8081 18000; do
        [ "$c" -gt 1024 ] && [ "$c" -le 65535 ] && ! port_taken "$1" "$c" && { printf '%s' "$c"; return; }
    done
    printf '%s' $((p + 10))
}
# wiz_port tcp|udp PORT WHO: a free port in REPLY; asks only when another program has PORT. Status 1: back
wiz_port() {
    local p=$2 alt who
    while port_taken "$1" "$p" "$W_MIGRATE"; do
        who=$(port_who)
        alt=$(free_port "$1" "$p")
        menu_reset
        menu_add alt "Use port $alt instead" "$([ "$1" = tcp ] && echo "The website's address then ends in :$alt." || echo "It becomes part of the join link: nobody has to type it.")"
        menu_add type "Type another port"
        menu_add again "Look again" "After you have stopped that program."
        ui_menu "Port $p is in use" "$who has port $p, and $3 needs one of its own." alt || return 1
        case $REPLY_KEY in
        alt) p=$alt ;;
        type) ui_input "The port for $3" "A number from 1 to 65535. The usual ones for web servers besides 80 are 8000 and 8080." "$alt" "" v_port && p=$((10#$REPLY)) ;;
        esac
    done
    REPLY=$p
}
# The website alone, from the list of the answers: HTTPS when there is a name to have a certificate for, else its port
wiz_web() {
    local dom=$W_DOMAIN p
    [ -n "$dom" ] || is_ip "$W_HOST" || dom=$W_HOST
    if [ -n "$dom" ] && v_domain "$dom" >/dev/null; then
        wiz_https "$dom" || return 1
        if [ "$REPLY" = caddy ]; then W_HTTPS=caddy W_DOMAIN=$dom; return 0; fi
        [ "$W_HTTPS" != caddy ] || W_HTTPS=none
    fi
    ui_input "The website's port" "People open the website at http://$W_HOST:PORT. Without a reason to change it, leave it at ${W_WEB##*:}." "${W_WEB##*:}" "" v_port || return 1
    p=$((10#$REPLY))
    wiz_port tcp "$p" "the website" || return 1
    [ "$REPLY" = "${W_WEB##*:}" ] || W_WEB=:$REPLY
}

wiz_cport() { # the row "Client port"
    ui_input "The port for the openfsd client" "It is UDP, and part of the join link: after a change everybody needs the new link. The usual one is 6810." "${W_V2##*:}" "" v_port || return 1
    wiz_port udp "$((10#$REPLY))" "the openfsd client" || return 1
    W_V2=${W_V2%:*}:$REPLY
}
wiz_clients() {
    menu_reset
    if [ -n "$W_MIGRATE" ]; then
        # closing it cuts off everyone the old server has
        menu_add 1 "Keep the old port open for now" "Port $(fsd_port_list) stays open so that nobody is cut off today. Connecting that way is officially unsupported: it is unencrypted and may go away in any release. Move people to the openfsd client, then close it."
        menu_add 0 "Encrypted only" "The clients your users have now cannot connect any more until each of them has changed over."
        ui_menu "How should clients connect?" "Your old server's users connect directly." "$W_LEGACY" || return 1
    else
        menu_add 0 "Close it: encrypted only" "Pilots and controllers use the openfsd client."
        menu_add 1 "Leave it open (officially unsupported)" "It is unencrypted: anyone on the way can read passwords. There is no help with it, and it may go away in any release."
        ui_menu "The old port $(fsd_port_list) (officially unsupported)" "Clients can connect there without the openfsd client." "$W_LEGACY" || return 1
    fi
    W_LEGACY=$REPLY_KEY
}

wiz_admin() {
    local first err=''
    while :; do
        ui_input "Administrator password" "${err}You sign in on the website with it, as CID 1 (a CID is an account's number). 8 to 72 characters. Leave it empty to $([ "$IS_SET" = 1 ] && echo "keep the first one" || echo "get a random one"), shown at the end." "$W_ADMIN_PW" secret v_pw_opt || return 1
        if [ -z "$REPLY" ] || [ "$REPLY" = "$W_ADMIN_PW" ]; then W_ADMIN_PW=$REPLY; return 0; fi
        first=$REPLY err=''
        ui_input "Administrator password, again" "Once more, to be sure it was typed right." "" secret || continue
        if [ "$REPLY" = "$first" ]; then W_ADMIN_PW=$first; return 0; fi
        W_ADMIN_PW='' err="The two were not the same: please type both again."$'\n\n'
    done
}

wiz_extras() { # [ITEM]
    local fwk i
    fwk=$(fw_kind)
    menu_reset
    M_CHECKMODE=1
    menu_tick backups "Automatic backups" "A copy of the database every $(backup_every); the newest $(env_or OPENFSD_BACKUP_KEEP 12) are kept, in $DATA/backups." "$W_BACKUPS"
    menu_tick autoupd "Automatic updates" "A new release is installed about a day after it came out. If the server does not run well with it, the version before comes back by itself." "$W_AUTOUPD"
    if [ "$fwk" != none ]; then
        menu_tick firewall "Open its ports in the firewall ($fwk)" "That is this machine's own firewall. Without that nobody can connect. A router or a cloud provider's firewall in front of it is yours to open." "$W_FIREWALL"
    fi
    menu_tick demo "Demo traffic" "$([ "${W_DEMO:-0}" -gt 0 ] && echo "$W_DEMO" || echo 20) simulated aircraft fly around Dublin Airport, so that you can see it all working. Every user sees them." "$([ "$W_DEMO" != 0 ] && echo 1 || echo 0)"
    ui_menu "Extras" "Space switches one on or off." "${1:-}" || return 1
    for i in "${!M_KEYS[@]}"; do
        case ${M_KEYS[i]}:${M_CHECK[i]} in
        backups:*) W_BACKUPS=${M_CHECK[i]} ;;
        autoupd:*) W_AUTOUPD=${M_CHECK[i]} ;;
        firewall:*) W_FIREWALL=${M_CHECK[i]} ;;
        demo:0) W_DEMO=0 ;;
        demo:1) [ "$W_DEMO" != 0 ] || W_DEMO=20 ;;
        esac
    done
}

wiz_row() { row_ 15 "$2" 0 "$3"; menu_add "$1" "$R" "${4:-}"; } # KEY LABEL VALUE [DESCRIPTION]
# The answers, one in a row. Choosing one asks its question again and comes back here.
wiz_ready() {
    local v fwk go="Install and start" text="Choose an answer to change it."
    menu_reset
    if [ -n "$W_MIGRATE" ]; then
        v="The new server takes the old one's place."
        [ "${LG["$W_MIGRATE|active"]}" = 1 ] && v="The old server is stopped for less than a minute, not deleted, and started again if anything fails."
        go="Move over now"
    elif [ "$IS_SET" = 1 ]; then
        go="Apply" text="How it is set up now. $text"
        v="Only what differs is changed. If a setting needs it, the server restarts, and clients are back within seconds. HTTPS, firewall and service are checked again."
    else
        v="The server starts with these answers. If something fails, everything is put back."
    fi
    menu_add go "$go" "$v"
    wiz_row name Name "$W_NAME"
    wiz_row addr Address "$W_HOST" "$([ "$W_HOST" = "$W_PUB" ] && behind_nat && echo "Its ports must be forwarded to this machine ($W_LAN), or opened at the cloud provider.")"
    v=$(web_url)
    if [ "$W_HTTPS" = caddy ] && addr_same && ! caddy_works "$W_DOMAIN"; then v+=" (no certificate yet)"; fi
    wiz_row web Website "$v" "$(if web_local; then echo "Only this machine reaches it: a web server of your own passes it on."; elif [ "$W_HTTPS" = none ] && [ "${v#https}" = "$v" ]; then echo "Plain http. With a domain name it can have HTTPS."; fi)"
    [ "${W_V2##*:}" = 6810 ] || wiz_row cport "Client port" "UDP ${W_V2##*:}" "Part of the join link."
    if [ -n "$W_MIGRATE" ] || [ "$W_LEGACY" = 1 ]; then
        wiz_row clients "Old port" "$([ "$W_LEGACY" = 1 ] && echo "$(fsd_port_list) stays open (officially unsupported)" || echo "closed: encrypted only")"
    fi
    if [ -n "$W_MIGRATE" ]; then
        wiz_row "$([ -n "${W_MIGRATE_ARG:-}" ] && echo go || echo old)" Accounts "all ${LG["$W_MIGRATE|accounts"]} of the old server" "From ${LG["$W_MIGRATE|title"]}."
    elif [ "$W_ASK_PW" = 1 ]; then
        wiz_row admin Administrator "CID 1, $([ -n "$W_ADMIN_PW" ] && echo "the password you chose" || { [ "$IS_SET" = 1 ] && echo "still with its first password" || echo "a random password, shown at the end"; })"
    fi
    wiz_row extras:backups Backups "$([ "$W_BACKUPS" = 1 ] && echo "every $(backup_every)" || echo off)"
    wiz_row extras:autoupd Updates "$([ "$W_AUTOUPD" = 1 ] && echo automatic || echo manual)"
    fwk=$(fw_kind)
    [ "$fwk" = none ] || wiz_row extras:firewall Firewall "$([ "$W_FIREWALL" = 1 ] && echo "opens its ports in $fwk" || echo "not changed ($fwk): nobody can connect until you open the ports")"
    wiz_row extras:demo "Demo traffic" "$([ "$W_DEMO" != 0 ] && echo "$W_DEMO aircraft" || echo off)"
    if [ "$IS_SET" = 1 ] && [ -z "$W_MIGRATE" ] && [ "$LG_N" -gt 0 ]; then menu_add old "Bring over the accounts of an older server" "${LG["0|title"]}. They replace this server's accounts, which are kept in a file."; fi
    menu_add quit "Quit" "$([ "$IS_SET" = 1 ] && echo "Nothing is changed." || echo "The server stays installed, but does not run.")"
    ui_menu "Ready" "$text" go
}

# Name and web address are in the server's database, with the accounts: they take an administrator's sign-in. Asked
# for only when one of them is to change and the password of the first start is not good any more.
wiz_sign_in() {
    local v what='' API_NODE=''
    [ -z "$W_MIGRATE" ] && [ "$IS_ACCOUNTS" = 1 ] && [ "$W_ASK_PW" = 0 ] && [ -z "$W_SIGN_PW" ] || return 0
    site_changes
    [ ${#CH[@]} -gt 0 ] || return 0
    [ -z "${API_TOKEN:-}" ] || [ "${API_RATING:-0}" -lt 12 ] || { W_SIGNED=1; return 0; } # signed in already, in the console
    for v in "${CH[@]}"; do case $v in *IDENT=*) what+=", name ${v#*=}" ;; *HOSTNAME=*) what+=", address ${v#*=}" ;; *LOCATION=*) what+=", location ${v#*=}" ;; esac; done
    menu_reset
    menu_add yes "Sign in"
    menu_add no "Go on without" "The rest is applied. These can be changed later on the website, under Settings."
    ui_menu "Sign in to change the name or address" "The server keeps these in its database, so changing them takes an administrator's password.${what:+ To change: ${what#, }.}" yes || return 1
    [ "$REPLY_KEY" = yes ] || return 0
    if health; then
        need_admin "Setup" || return 1
        W_SIGNED=1
        return 0
    fi
    # it cannot be asked now: this is tried when it runs
    ui_input "Administrator" "Your CID, the number of your account." "1" "" v_cid || return 1
    W_SIGN_CID=$REPLY
    ui_input "Password of CID $W_SIGN_CID" "The one you use on the website." "" secret || return 1
    W_SIGN_PW=$REPLY
}

# Which accounts the server gets, when there is an older server: W_MIGRATE has its index in LG, or is empty. With one
# older server and no accounts of its own there is nothing to choose the first time. Status 1: back
wiz_pick() { # [again]
    local n k movable=()
    for ((n = 0; n < LG_N; n++)); do [ "${LG["$n|src"]}" = none ] || movable+=("$n"); done
    if [ "${1:-}" != again ] && [ ${#movable[@]} = 1 ] && { ! own_db_exists || went_back; }; then
        k=${movable[0]}
    else
        menu_reset
        own_db_exists && ! went_back && menu_add own "Keep the accounts this server has" "The older server is left alone."
        for ((n = 0; n < LG_N; n++)); do
            if [ "${LG["$n|src"]}" = none ]; then
                menu_add "none$n" "${LG["$n|title"]}: nothing to bring over" "It kept its accounts in memory only."
            else
                menu_add "$n" "Move over from ${LG["$n|title"]}" "With its data from $(wiz_where "$n")."
            fi
        done
        own_db_exists && went_back && menu_add own "Go on with the accounts the new server had" "As they were when you went back to the older one. Stop that one yourself first: they use the same ports."
        own_db_exists || menu_add none "Start fresh" "Leave the old server alone. Stop it yourself before starting this one: they use the same ports."
        ui_menu "An older openfsd server is on this machine" "Its users can go on with the new server as they are." "$([ ${#movable[@]} -gt 0 ] || echo none)" || return 1
        k=$REPLY_KEY
    fi
    case $k in
    none?*)
        ui_msg "Nothing to bring over" "That server kept its accounts in memory only: they are gone when it stops. Start fresh, and stop it yourself first, because both use the same ports."
        wiz_pick again
        return
        ;;
    own | none) W_MIGRATE='' ;;
    *)
        busy "Reading the old server's accounts$G_ELL"
        if ! legacy_look "$k"; then
            ui_msg "Cannot read the old data" "Nothing was changed. $(tail -n 3 "$RUN_LOG")" err
            wiz_pick again
            return
        fi
        W_MIGRATE=$k
        ;;
    esac
    wiz_given back
    wiz_defaults "$W_PUB"
}
wiz_move() { # the one screen of a move; the key is in REPLY_KEY
    local v=''
    menu_reset
    [ "${LG["$W_MIGRATE|active"]}" = 1 ] && v="The old server is stopped, not deleted, and started again if anything fails. "
    menu_add go "Move over now" "${v}You can go back later."
    menu_add change "Change something first" "Name, address, HTTPS, ports, backups and updates."
    [ -n "${W_MIGRATE_ARG:-}" ] || menu_add old "Something else" "Start fresh, or use another server's accounts."
    menu_add quit "Quit" "The old server goes on as it is."
    ui_menu "Move your server to the new openfsd" "$(wiz_move_text)" go
}
wiz_look() { # this machine's addresses, how this server is set up, older servers
    local n
    busy "Looking at this machine$G_ELL"
    W_PUB=$(public_ip) W_LAN=$(primary_ip) W_MIGRATE=''
    setup_read
    legacy_scan
    if [ -n "${W_MIGRATE_ARG:-}" ]; then
        legacy_pick "$W_MIGRATE_ARG" || { ui_msg "No old database there" "$W_MIGRATE_ARG is not a file. Give --migrate the path of the older server's openfsd.db, or nothing: an older server on this machine is found by itself." err; return 1; }
        n=$REPLY
        legacy_look "$n" || { ui_msg "Cannot read the old data" "$(tail -n 3 "$RUN_LOG")" err; return 1; }
        W_MIGRATE=$n
    fi
    wiz_given back
    wiz_defaults "$W_PUB"
}

# wizard [welcome|ready]: all of it. The answers are in W_* variables; status 1 when the user quits. An older server on
# this machine, or an earlier setup, has answered the questions already: then there is one screen, and the questions
# only for who wants to change something. "ready": the answers are there, from a setup that failed.
wizard() {
    local at=${1:-} from=quit i=0
    local -a ask=()
    [ "$at" = ready ] || {
        wiz_look || return 1
        if [ -n "$W_MIGRATE" ]; then at=move
        elif [ "$LG_N" -gt 0 ] && [ "${W_FRESH:-0}" != 1 ] && { [ "$IS_SET" = 0 ] || went_back; }; then at=pick
        elif [ "$IS_SET" = 1 ]; then at=ready
        elif [ "$at" = welcome ]; then from=welcome
        else at=ask; fi
    }
    while :; do
        UI_STEP=''
        case $at in
        quit) return 1 ;;
        welcome) wiz_welcome || return 1; at=ask i=0 ;;
        pick | pick-again)
            wiz_pick "${at#pick-}" || { at=quit; [ -z "$W_MIGRATE" ] || at=move; continue; }
            from=pick-again i=0 at=ask
            [ "$IS_SET" = 0 ] || at=ready
            [ -z "$W_MIGRATE" ] || at=move
            ;;
        move)
            wiz_move || return 1
            case $REPLY_KEY in go) return 0 ;; change) at=ready ;; old) at=pick-again ;; quit) return 1 ;; esac
            ;;
        ask)
            ask=(name addr extras)
            [ "$W_ASK_PW" = 0 ] || ask=(name addr admin extras)
            [ $i -ge 0 ] || { at=$from; continue; }
            [ $i -lt ${#ask[@]} ] || { at=ready; continue; }
            UI_STEP="step $((i + 1)) of ${#ask[@]}"
            if "wiz_${ask[i]}"; then i=$((i + 1)); else i=$((i - 1)); fi
            ;;
        ready)
            if ! wiz_ready; then
                at=ask i=$((3 + W_ASK_PW - 1))
                [ "$IS_SET" = 0 ] || at=quit
                [ -z "$W_MIGRATE" ] || at=move
                continue
            fi
            case $REPLY_KEY in
            go) if wiz_sign_in; then return 0; fi ;;
            quit) return 1 ;;
            old) at=pick-again ;;
            extras:*) wiz_extras "${REPLY_KEY#*:}" ;;
            *) "wiz_$REPLY_KEY" ;;
            esac
            ;;
        esac
    done
}

# ---- carrying it out ----

# setup_apply: carry out W_* (steps). Status 1: something failed or was stopped, and everything is as it was before:
# SETUP_WHY says what went wrong. When an older server is replaced, everything that can go wrong is tried while it
# still runs, and whatever goes wrong after that brings it back.
setup_apply() {
    local rc had=${UPD_LOCKED:-}
    run_dir
    rm -f "$RUN/old-stopped" "$RUN/https-why" "$RUN/https-none" "$RUN/site-why" "$RUN/admin_pw" "$RUN/now" "$RUN/ports-before" "$RUN/fw-new" # of an earlier try
    [ "${UI_ACTIVE:-0}" != 1 ] || busy "Starting$G_ELL"
    update_lock 60 || { SETUP_WHY="$UPDATE_BUSY."; return 1; }
    setup_steps
    rc=$?
    [ -n "$had" ] || update_unlock
    [ $rc != 0 ] || terrain_soon
    return $rc
}
setup_steps() {
    trap 'exit 130' PIPE # so that the EXIT trap puts things back when nobody reads our output any more
    STOP_NOTE="Stopped."
    steps_reset
    if [ -n "$W_MIGRATE" ]; then
        step_add "Try the move with a copy of the old server's data" sa_old_try "$W_MIGRATE"
        step_add "Check that the ports are free" ports_free "$W_MIGRATE"
        step_add "Stop the old server (it is not deleted)" root_fn legacy_stop "$W_MIGRATE"
        step_add "Bring over its accounts and settings" sa_old_import "$W_MIGRATE"
    else
        root_fn setup_keep || { SETUP_WHY="cannot write to $RUN (is the disk full?)"; return 1; }
        step_add "Check that the ports are free" ports_free
        [ -d "$SHARE/staged" ] && step_add "Put the new server in place" root_fn legacy_take_places
        # first, so that the settings can say what is true: without a certificate the website stays on plain http
        [ "$W_HTTPS" = caddy ] && step_add "Set up HTTPS for $W_DOMAIN" sa_https
    fi
    step_add "Write the settings" sa_settings
    [ "$W_FIREWALL" = 1 ] && [ "$(fw_kind)" != none ] && step_add "Open the firewall" sa_firewall
    step_add "Start openfsd" sa_start
    if [ -n "$W_MIGRATE" ]; then
        step_add "Check that it answers" sa_answers
        step_add "Keep the old server from starting again" sa_old_retire
        # last: the old server may have had the ports for it
        [ "$W_HTTPS" = caddy ] && step_add "Set up HTTPS for $W_DOMAIN" sa_https
    else
        step_add "$([ "$W_ASK_PW" = 0 ] && echo "Save the name and address" || echo "Name the server and secure the administrator")" sa_server_settings
        [ -d "$SHARE/staged" ] && step_add "Finish" root_fn legacy_retire
    fi
    if S_QUIET=1 steps_run "Setting up" "openfsd $(bin_version) on $(hostname)"; then
        rm -f "$RUN/setup-open"
        STOP_NOTE=''
        W_SIGN_PW=''
        [ "$W_FIREWALL" != 1 ] || QUIET=1 sa_fw_close
        return 0
    fi
    setup_why
    move_failed
    [ "${UI_ACTIVE:-0}" = 1 ] && busy "Putting everything back as it was$G_ELL"
    QUIET=1 setup_undo # said below, with the rest
    STOP_NOTE=''
    return 1
}
# SETUP_WHY: the step that failed, with the last thing it said
setup_why() {
    local i
    SETUP_WHY="It was stopped."
    for ((i = 0; i < ${#S_LABELS[@]}; i++)); do
        [ "${S_STATE[i]}" != fail ] || SETUP_WHY="${S_LABELS[i]} failed${S_SAID:+: ${S_SAID%.}}."
    done
}

# (root) What a setup changes, as it is now: put back by setup_undo when it does not come to its end.
SETUP_FILES() { printf '%s\n' "$ENVF" "$CONF" "$DROPIN_DIR/20-low-ports.conf" "$ETC/node-name" "$CADDY_DIR/openfsd.caddy" "$CADDY_DIR/Caddyfile" "$CADDY_DIR/Caddyfile.openfsdctl-orig"; }
setup_keep() {
    local f n=0 d=$RUN/before
    rm -rf "$d" "$RUN/fw-new" "$RUN/setup-restarted"
    install -d -m 0700 "$d" || return 1
    while IFS= read -r f; do
        n=$((n + 1))
        [ ! -f "$f" ] || cp -p "$f" "$d/$n" || return 1
    done < <(SETUP_FILES)
    {
        printf 'active=%s\nenabled=%s\n' "$(systemctl is-active openfsd)" "$(systemctl is-enabled openfsd)"
        printf 'caddy=%s\ncaddy_active=%s\ncaddy_enabled=%s\n' "$(have caddy && echo 1)" "$(systemctl is-active caddy)" "$(systemctl is-enabled caddy)"
    } >"$d/state" 2>/dev/null || return 1
    : >"$RUN/setup-open"
}
setup_undo() {
    [ -n "${RUN:-}" ] && [ -e "$RUN/setup-open" ] || return 0
    rm -f "$RUN/setup-open"
    (root_fn setup_back) # its traps are its own
}
setup_back() {
    local f n=0 d=$RUN/before low=0 caddy=0 env=0 p was late=''
    trap '' INT TERM HUP PIPE # not to be cut short in turn
    # first, while the settings still say which rules are ours
    [ ! -f "$RUN/fw-new" ] || while IFS= read -r p; do fw_close "$p"; done <"$RUN/fw-new"
    while IFS= read -r f; do
        n=$((n + 1))
        if [ -f "$d/$n" ]; then cmp -s "$d/$n" "$f" && continue; put_file "$d/$n" "$f"
        elif [ ! -f "$f" ]; then continue
        elif [ "$f" = "$CADDY_DIR/Caddyfile" ] && [ -f "$f.openfsdctl-orig" ]; then mv -f "$f.openfsdctl-orig" "$f" # Caddy came with this setup: its own example
        else rm -f "$f"; fi
        case $f in "$ENVF") env=1 ;; "$DROPIN_DIR"/*) low=1 ;; "$CADDY_DIR"/*) caddy=1 ;; esac
    done < <(SETUP_FILES)
    if [ $caddy = 1 ]; then
        if [ "$(kv_get "$d/state" caddy_enabled)" = enabled ]; then systemctl enable caddy; else systemctl disable caddy; fi
        if [ "$(kv_get "$d/state" caddy_active)" = active ]; then systemctl reload-or-restart caddy; else systemctl stop caddy; fi
    fi >/dev/null 2>&1
    # its package stays, and uninstall has to know whose it is
    if [ -z "$(kv_get "$d/state" caddy)" ] && have caddy; then KV_MODE=0640 kv_set "$CONF" CADDY ours; fi
    [ "$HAS_SYSTEMD" = 1 ] || return 0
    [ $low = 0 ] || systemctl daemon-reload
    if [ "$(kv_get "$d/state" active)" = active ]; then
        # what never got the new settings needs no restart, and a member of a core has one only when the others can do without it
        if { [ $((env + low)) != 0 ] && [ -e "$RUN/setup-restarted" ]; } || ! health; then
            if cluster_spare_me; then cluster_step_down; svc restart 2>/dev/null; else log "openfsd was not restarted: $CLUSTER_WHY"; late=" It takes them at its next restart, when every server of the core runs: sudo openfsdctl restart"; fi
        fi
        if [ -n "$late" ]; then was="The settings are as they were.$late"
        elif wait_healthy 60; then was="The server runs as before, with the settings it had"; else was="The settings are as they were, but the server does not run: $HEALTH"; fi
    else
        svc stop 2>/dev/null
        [ "$(kv_get "$d/state" enabled)" = enabled ] || systemctl disable openfsd >/dev/null 2>&1
        was="Everything is as it was before the setup; the server does not run yet"
    fi
    log "$was"
    printf '%s.\n' "$was" >"$RUN/now"
}
# After Ctrl-C or a lost terminal: what became of the machine (the traps in main)
ins_clean() { [ "${INS_OPEN:-0}" = 0 ] || as_root rm -f "$BIN.new" "$CTL.new"; } # half a program
stop_note() {
    local v
    if [ -n "${STOP_WAS:-}" ]; then # an update was one of the steps: did it get that far?
        v=$(bin_version)
        [ "$v" = "$STOP_WAS" ] || STOP_NOTE="Stopped after the update from openfsd $STOP_WAS to $v. How the server is: sudo openfsdctl status"
    fi
    [ -z "${STOP_NOTE:-}" ] || printf '%s\n' "$STOP_NOTE" >&2
}

# (as this user) A full import into a throw-away database, while the old server runs.
sa_old_try() { root_fn sa_old_try_root "$1"; }
sa_old_try_root() {
    local src t rc on=$SHARE
    src=$(legacy_source "$1") || return 1
    # on the disk it will be on, unless that place is still the old server's
    [ -d "$DATA" ] && ! places_taken && on=$DATA
    t=$(mktemp -d "$on/trial.XXXXXX") || return 1
    "$(new_bin)" migrate --db "$t/openfsd.db" "$src"
    rc=$?
    rm -rf "$t"
    [ $rc = 0 ] || log "the old server's data cannot be brought over; nothing was changed"
    return $rc
}
# The settings that differ from the old server's
old_changes() {
    local n=$1 url='' v
    [ "$W_NAME" = "${LG["$n|ident"]:-}" ] || printf 'FSD_SERVER_IDENT=%s\0' "$W_NAME"
    printf 'FSD_SERVER_HOSTNAME=%s\0' "$W_HOST"
    [ "$W_LOCATION" = "${LG["$n|location"]:-}" ] || printf 'FSD_SERVER_LOCATION=%s\0' "$W_LOCATION"
    [ "$W_HTTPS" != keep ] || url=${LG["$n|url"]:-}
    printf 'API_SERVER_BASE_URL=%s\0' "$url" # empty: taken from each request, which is right with and without HTTPS
    v=${LG["$n|motd"]:-} # version 0.1 had it in its environment
    [ -z "$v" ] || printf 'WELCOME_MESSAGE=%s\0' "$v"
}
sa_old_import() {
    local v
    local -a changes=()
    while IFS= read -r -d '' v; do changes+=("$v"); done < <(old_changes "$1")
    root_fn legacy_import "$1" "${changes[@]}"
}
sa_old_retire() { root_fn legacy_retire; }
# The new server greets classic clients (officially unsupported), and has the old accounts: what the old one's users need.
sa_answers() {
    local a i
    [ "$W_LEGACY" = 1 ] || return 0
    for a in ${W_FSD//,/ }; do
        for ((i = 0; i < 20; i++)); do fsd_answers "$a" && break; sleep 0.5; done
        fsd_answers "$a" || { log "no FSD server answers on $a"; return 1; }
    done
}
# A certificate can wait (DNS, port 80); the server cannot: without one the website stays reachable over plain http, and
# $RUN/https-why says what is missing. Caddy goes on asking for the certificate by itself.
sa_https() {
    local dns
    HTTPS_WHY=''
    [ "$W_FIREWALL" != 1 ] || { fw_open 80/tcp; fw_open 443/tcp; }
    if ! caddy_setup "$W_DOMAIN" "${W_WEB##*:}"; then
        : >"$RUN/https-none"
        [ -z "$W_MIGRATE" ] || as_root_kv set "$CONF" HTTPS none
    else
        dns=$(resolve_host "$W_DOMAIN")
        [ -z "$dns" ] || log "waiting for the certificate"
        caddy_works "$W_DOMAIN" "$([ -n "$dns" ] && echo 40 || echo 5)" && return 0
        case $dns in
        '') HTTPS_WHY="$W_DOMAIN leads nowhere yet: it needs a DNS record of type A with the value $(dns_value)" ;;
        "$W_PUB" | "$W_LAN" | 127.*) HTTPS_WHY="the certificate did not come. Ports 80 and 443 of this machine must be open to the internet$(behind_nat && echo ", through the router or cloud firewall too")" ;;
        *)
            if is_private_ip "$W_PUB"; then HTTPS_WHY="the certificate did not come. $W_DOMAIN leads to $dns: that must be this server, with ports 80 and 443 open to the internet"
            else HTTPS_WHY="$W_DOMAIN leads to $dns, and this server is at $W_PUB: its DNS record must say $W_PUB"; fi
            ;;
        esac
        # what Caddy was told, for the log
        as_root journalctl -u caddy -n 40 --no-pager -o cat 2>/dev/null | jq -rR 'fromjson? | select(.level == "error") | .error // .msg' | tail -n 2
    fi
    printf '%s\n' "$HTTPS_WHY" >"$RUN/https-why"
    log "no HTTPS yet: $HTTPS_WHY"
    return 3
}
sa_put() { # KEY VALUE DEFAULT: change a server setting that is not that already
    [ "$(env_or "$1" "$3")" = "$2" ] && return 0
    if [ "$2" = "$3" ]; then cfg_unset "$1"; else cfg_set "$1" "$2"; fi
}
sa_settings() {
    local web=$W_WEB low='' p was
    root_fn keep_files "$ENVF" "$CONF" "$DROPIN_DIR/20-low-ports.conf" || return 1
    at settings || return 1
    cfg_begin || return 1
    fw_ports >"$RUN/ports-before"
    was=$(conf_or HTTPS none)
    sa_put OPENFSD_V2_PUBLIC_HOST "$W_HOST" "" || return 1
    sa_put OPENFSD_V2_LISTEN "$W_V2" 0.0.0.0:6810 || return 1
    # behind Caddy only this machine needs it, except for clients that are set to the old address
    [ -z "$W_MIGRATE" ] || as_root_kv set "$CONF" MOVED 1
    [ "$W_HTTPS" = caddy ] && [ ! -e "$RUN/https-why" ] && [ "$(conf_or MOVED 0)" = 0 ] && web=127.0.0.1:${W_WEB##*:}
    sa_put OPENFSD_HTTP_ADDR "$web" :8000 || return 1
    # a reverse proxy on this machine: Caddy, or the operator's own in front of the old server
    case $W_HTTPS:$web:$([ "$W_HTTPS" = keep ] && web_url) in
    caddy:* | keep:127.0.0.1:* | keep:*:https://*) sa_put OPENFSD_TRUSTED_PROXY 127.0.0.1 "" || return 1 ;;
    *) if [ -n "$W_MIGRATE" ] || [ "$was" = caddy ]; then cfg_unset OPENFSD_TRUSTED_PROXY; fi ;; # else it is the operator's
    esac
    if [ "$W_LEGACY" = 1 ]; then
        cfg_set OPENFSD_FSD_LEGACY "$W_FSD" || return 1
    elif [ -n "$W_MIGRATE" ] || [ -n "$(fsd_public_ports)" ]; then
        cfg_set OPENFSD_FSD_LEGACY 127.0.0.1:6809 || return 1 # said outright: with old accounts the server's own default is open
    elif [ "$(env_or OPENFSD_FSD_LEGACY 127.0.0.1:6809)" = 127.0.0.1:6809 ] && port_taken tcp 6809; then
        # an older server that stays, for example: ours would not start, for a port that nobody asked for
        log "port 6809 (officially unsupported) is used by $PORT_NAME: openfsd does without it"
        cfg_set OPENFSD_FSD_LEGACY off || return 1
    fi
    case $W_IDLE in '' | *[!0-9]*) ;; *) cfg_set OPENFSD_FSD_IDLE_TIMEOUT "$([ "$W_IDLE" -lt 30 ] && echo 30 || echo "$W_IDLE")s" ;; esac
    for p in $web $([ "$W_LEGACY" = 1 ] && echo "${W_FSD//,/ }") "$W_V2"; do [ "${p##*:}" -lt 1024 ] 2>/dev/null && low=1; done
    low_ports "$low"
    case $W_BACKUPS:$(env_or OPENFSD_BACKUP_INTERVAL 6h) in
    1:off | 1:0) cfg_unset OPENFSD_BACKUP_INTERVAL ;;
    0:*) sa_put OPENFSD_BACKUP_INTERVAL off 6h ;;
    esac
    sa_put OPENFSD_DEMO_PILOTS "$W_DEMO" 0
    [ "$was" = caddy ] && [ "$W_HTTPS" != caddy ] && caddy_remove
    [ -z "$W_MIGRATE" ] || as_root_kv set "$CONF" SERVER_NAME "$W_NAME" # else sa_server_settings, when it is true
    # Caddy without a certificate yet is still set up; without Caddy there is nothing
    as_root_kv set "$CONF" HTTPS "$([ "$W_HTTPS" = caddy ] && [ ! -e "$RUN/https-none" ] && echo caddy || echo none)"
    as_root_kv set "$CONF" DOMAIN "$W_DOMAIN"
    as_root_kv set "$CONF" AUTO_UPDATE "$([ "$W_AUTOUPD" = 1 ] && echo on || echo off)"
    as_root_kv set "$CONF" FIREWALL "$([ "$W_FIREWALL" = 1 ] && echo on || echo off)"
    [ -z "${I_CHANNEL:-}" ] || as_root_kv set "$CONF" CHANNEL "$I_CHANNEL"
    [ -f "$ETC/node-name" ] || hostname -s | as_root tee "$ETC/node-name" >/dev/null
    return 0
}
sa_firewall() { cmd_firewall; } # what is needed now
sa_fw_close() { # what this setup made needless, or opened for nothing (HTTPS that Caddy refused): when nothing can go back any more
    local p needed
    needed=$(fw_ports) # (read to its end: grep -q leaves early, and where SIGPIPE is ignored fw_ports then complains)
    while IFS= read -r p; do grep -qxF "$p" <<<"$needed" || fw_close "$p"; done < <(cat "$RUN/ports-before" "$RUN/fw-new" 2>/dev/null | sort -u)
    return 0
}
# The service user may only listen below 1024 when the unit allows it (an old server on port 80 did, as root).
low_ports() {
    local f=$DROPIN_DIR/20-low-ports.conf
    [ "$HAS_SYSTEMD" = 1 ] || return 0
    if [ -n "$1" ]; then
        [ -f "$f" ] && return 0
        as_root install -d -m 0755 "$DROPIN_DIR"
        printf '%s\n' "# Written by openfsdctl: a listen address below port 1024" "[Service]" \
            "CapabilityBoundingSet=CAP_NET_BIND_SERVICE" "AmbientCapabilities=CAP_NET_BIND_SERVICE" | as_root tee "$f" >/dev/null
    else
        [ -f "$f" ] || return 0
        as_root rm -f "$f"
    fi
    as_root systemctl daemon-reload
}
sa_start() {
    as_root systemctl enable openfsd >/dev/null 2>&1
    as_root systemctl enable --now openfsd-update.timer >/dev/null 2>&1
    if [ -z "$W_MIGRATE" ] && root_fn sa_same && health; then log "no setting changed that needs a restart"; return 3; fi
    cluster_spare_me || { log "nothing was changed, because it needs a restart: $CLUSTER_WHY"; return 1; }
    cluster_step_down
    [ -z "${RUN:-}" ] || : >"$RUN/setup-restarted"
    svc restart 2>/dev/null # wait_healthy says what is wrong, in the server's words
    wait_healthy 120
}
# (root) The server that runs has these settings and this program already.
sa_same() {
    local pid d=$RUN/before
    [ -f "$d/1" ] && cmp -s "$d/1" "$ENVF" || return 1
    [ -f "$d/3" ] && [ ! -f "$DROPIN_DIR/20-low-ports.conf" ] && return 1
    [ ! -f "$d/3" ] && [ -f "$DROPIN_DIR/20-low-ports.conf" ] && return 1
    pid=$(systemctl show openfsd -p MainPID --value 2>/dev/null)
    [ "$(readlink "/proc/${pid:-0}/exe" 2>/dev/null)" = "$BIN" ]
}
# CH: the settings in the server's database that are answered differently, as KEY=VALUE. After IS_* (site_read).
site_changes() {
    local url
    CH=()
    [ "$W_NAME" = "$IS_NAME" ] || CH+=("FSD_SERVER_IDENT=$W_NAME")
    [ -z "$W_LOCATION" ] || [ "$W_LOCATION" = "$IS_LOC" ] || CH+=("FSD_SERVER_LOCATION=$W_LOCATION")
    # an address nobody touched here stays, whatever an administrator made of it on the website
    addr_same && return 0
    [ "$W_HOST" = "$IS_HOST" ] || CH+=("FSD_SERVER_HOSTNAME=$W_HOST")
    url='' # taken from each request
    [ "$W_HTTPS" = caddy ] && [ ! -e "${RUN:-/none}/https-why" ] && url=https://$W_DOMAIN
    [ "$url" = "$IS_URL" ] || CH+=("API_SERVER_BASE_URL=$url")
}
# Name, address and the administrator's password are changed through the server's API, signed in with the password of
# the first start or with the one given in the setup. Without either they stay as they are, and the summary says so.
sa_server_settings() {
    local pw first='' same='' body kv API_NODE='' API_TOKEN=${W_SIGNED:+${API_TOKEN:-}} API_REFRESH=${W_SIGNED:+${API_REFRESH:-}}
    site_read
    site_changes
    pw=$(first_admin_password)
    if [ -n "$pw" ] && api_login 1 "$pw"; then
        first=$pw
    elif [ -n "$API_TOKEN" ]; then
        : # signed in, with the questions
    elif [ -n "${W_SIGN_PW:-}" ] && api_login "$W_SIGN_CID" "$W_SIGN_PW"; then
        :
    elif [ -n "$W_ADMIN_PW" ] && api_login 1 "$W_ADMIN_PW"; then
        same=1
    else
        [ -z "$IS_NAME" ] || as_root_kv set "$CONF" SERVER_NAME "$IS_NAME"
        [ ${#CH[@]} = 0 ] && [ -z "$W_ADMIN_PW" ] && { log "nothing to change there"; return 3; }
        for kv in "${CH[@]}"; do
            case $kv in
            FSD_SERVER_IDENT=*) echo "the name ($W_NAME)" ;;
            FSD_SERVER_HOSTNAME=*) echo "the address in the server list ($W_HOST)" ;;
            API_SERVER_BASE_URL=*) echo "the web address" ;;
            FSD_SERVER_LOCATION=*) echo "the location ($W_LOCATION)" ;;
            esac
        done >"$RUN/site-why"
        [ -z "$W_ADMIN_PW" ] || echo "the administrator's password" >>"$RUN/site-why"
        log "not changed, because that takes an administrator's sign-in: $(paste -sd, "$RUN/site-why")"
        return 3
    fi
    if [ ${#CH[@]} -gt 0 ]; then
        body=$(for kv in "${CH[@]}"; do jq -cn --arg k "${kv%%=*}" --arg v "${kv#*=}" '{key: $k, value: $v}'; done | jq -cs '{key_value_pairs: .}')
        api POST /api/v1/config/update "$body" || { log "the server does not take the name or address: $(api_err)"; return 1; }
    fi
    as_root_kv set "$CONF" SERVER_NAME "$W_NAME"
    if [ -n "$W_ADMIN_PW" ] && [ -z "$same" ]; then
        api PATCH /api/v1/user/update "$(P=$W_ADMIN_PW jq -cn '{cid:1,password:env.P}')" || { log "the server does not take the password: $(api_err)"; return 1; }
        first=chosen
    fi
    [ -z "$first" ] || { printf '%s' "$first" >"$RUN/admin_pw" && chmod 600 "$RUN/admin_pw"; }
}

# ---- the end ----

moved_passwords() {
    if [ "${LG["$W_MIGRATE|src"]}" = mysql ]; then # version 0.1; the new server has one password an account
        printf '%s\n' "all ${LG["$W_MIGRATE|accounts"]} accounts came over." "Of the two passwords version 0.1 had, the FSD one (in people's clients)" "now works everywhere, on the website too"
    else
        echo "as before: all ${LG["$W_MIGRATE|accounts"]} accounts came over with their passwords"
    fi
}
# The ports that must be open in front of this machine, for people
ports_words() {
    local p out='' w v2 web
    v2=$(env_or OPENFSD_V2_LISTEN 0.0.0.0:6810) web=$(http_addr)
    for p in $(fw_ports); do
        case $p in
        "${v2##*:}/udp") w="clients" ;;
        80/tcp) w="certificate" ;;
        443/tcp | "${web##*:}/tcp") w="website" ;;
        *) w="old port, officially unsupported" ;;
        esac
        out+=", $([ "${p#*/}" = udp ] && echo UDP || echo TCP) ${p%/*} ($w)"
    done
    printf '%s' "${out#, }"
}
# What to say at the end. It is printed on the normal terminal, where it stays: the password is shown only there.
setup_summary_text() {
    local web link pw n=1 v w=${1:-0} old='' moved_addr='' nodns='' # COLUMNS: for the console, which prints it
    # colours for a terminal only, and lines that fit it (0: as they are)
    if [ "$w" != 0 ]; then :; elif [ -t 1 ]; then w=$(stty size </dev/tty 2>/dev/null); w=${w#* }; [ "${w:-0}" -ge 40 ] || w=80; else local C_0='' C_B='' C_D='' C_ACC='' C_OK='' C_WARN='' C_ERR=''; fi
    out() { # TEXT [INDENT]
        [ "$w" = 0 ] || [ -z "$1" ] && { printf '%s\n' "$1"; return; }
        wrap_ $((w - 1)) "$1" "${2:-  }"
        printf '%s\n' "${WRAP[@]}"
    }
    web=$(web_url)
    [ ! -e "$RUN/https-why" ] || web="http://$W_HOST:${W_WEB##*:}"
    if ! is_ip "$W_HOST" && [ -z "$(resolve_host "$W_HOST")" ]; then
        nodns=1
        [ "$W_HTTPS" = keep ] || web="http://$W_PUB:${W_WEB##*:}"
    fi
    link=$(join_link)
    pw=$(cat "$RUN/admin_pw" 2>/dev/null)
    [ -n "$W_MIGRATE" ] && [ -f "$OLDD/parts" ] && old=1
    [ "${IS_SET:-0}" = 1 ] && [ -z "$W_MIGRATE" ] && [ "$W_HOST" != "$WAS_HOST" ] && moved_addr=1
    out "$C_OK$G_OK$C_0 ${C_B}Your server is running.$C_0"
    if [ -e "$RUN/https-why" ]; then
        out ""
        out "  $C_WARN$G_WARN No HTTPS yet$C_0: $(cat "$RUN/https-why")." "    "
        if [ -e "$RUN/https-none" ]; then out "    Until then the website is plain http. To try again: ${C_ACC}sudo openfsdctl setup$C_0, Apply." "    "
        else out "    Until then the website is plain http. When that is done, HTTPS starts by itself; then run ${C_ACC}sudo openfsdctl setup$C_0 and choose Apply, which closes plain http." "    "; fi
    fi
    if [ -s "$RUN/site-why" ]; then
        out ""
        out "  $C_WARN$G_WARN Not changed$C_0, because it takes an administrator's sign-in: $(paste -sd, "$RUN/site-why" | sed 's/,/, /g'). Change it on the website, or with ${C_ACC}sudo openfsdctl$C_0." "    "
    fi
    if [ -e "$RUN/terrain-soon" ]; then
        terrain_pin
        out ""
        out "  The heights of the earth, so that hills block radio, are being fetched in the background ($T_PACKED MB)." "  "
    fi
    out ""
    if [ "${IS_SET:-0}" = 1 ] && [ -z "$W_MIGRATE" ] && [ -z "$pw" ]; then
        out "  Website: $C_ACC$web$C_0 (sign in as before)" "    "
        out ""
        if [ -n "$moved_addr" ]; then out "  The address has changed: send your members this new join link." "  "; else out "  The join link for your members:"; fi
    else
        out "  Next:"
        out "  $((n++)). Sign in on the website: $C_ACC$web$C_0" "     "
        if [ -n "$W_MIGRATE" ]; then while IFS= read -r v; do out "     $v" "     "; done < <(moved_passwords)
        elif [ "$pw" = chosen ]; then out "     CID 1, with the password you chose"
        elif [ -n "$pw" ]; then
            out "     CID 1, password $C_B$pw$C_0 "
            out "     Write it down, or change it there under Account: it is not shown again." "     "
        fi
        if [ -z "$W_MIGRATE" ]; then out "  $((n++)). Make an account for each member: on the website, or with ${C_ACC}sudo openfsdctl$C_0, Users." "     "; fi
        out "  $((n++)). Send your members the openfsd client, https://github.com/$REPO/releases, and this join link. They open it, or paste it into the client:" "     "
    fi
    printf '\n%s\n\n' "$C_B${link:-(the join link is not there yet: sudo openfsdctl link)}$C_0"
    if [ -n "$nodns" ]; then
        out "  $C_WARN$G_WARN$C_0 $W_HOST leads nowhere yet. The link works as soon as the name has a DNS record of type A with the value $(dns_value)." "    "
        out ""
    fi
    if is_private_ip "$W_HOST"; then
        out "  $C_WARN$G_WARN$C_0 $W_HOST is a private address: only people in the same network can use this link. For others, run ${C_ACC}sudo openfsdctl setup$C_0 and choose a domain name or your public address." "    "
    elif behind_nat; then
        out "  $C_WARN$G_WARN$C_0 This machine is behind the address ${W_PUB}, as $W_LAN. The link works from outside only when these ports are forwarded to $W_LAN in your router, or opened in your cloud provider's firewall:" "    "
        out "      $(ports_words)" "      "
    else
        out "  Ports to open, if a router or a cloud provider's firewall is in front of this machine: $(ports_words)" "  "
    fi
    if [ "$W_LEGACY" = 1 ]; then
        out ""
        out "  Port $(fsd_port_list) $([ -n "$W_MIGRATE" ] && echo "stays open, so nobody is cut off today" || echo "is open"). Connecting there is ${C_WARN}officially unsupported$C_0: it is unencrypted, there is no help with it, and it may go away in any release. When your members have changed to the openfsd client, close it:" "  "
        printf '  %s\n' "${C_ACC}sudo openfsdctl set OPENFSD_FSD_LEGACY=127.0.0.1:6809$C_0"
    fi
    if [ -n "$old" ]; then
        out ""
        out "  The old server is stopped, with its data as it was. Back to it:"
        printf '  %s\n' "${C_ACC}sudo openfsdctl legacy-rollback$C_0"
    fi
    if [ -n "$W_MIGRATE" ] && [ "${LG["$W_MIGRATE|src"]}" = mysql ]; then # on one line, to copy
        printf '\n  %s\n\n%s\n' "${C_WARN}Tell your members$C_0, whose separate website password no longer works. For example:" \
            "Our server was updated. On its website, please sign in with your CID and the password you use in your pilot or controller client. The separate website password no longer works. Nothing else changes for you."
    fi
    out ""
    out "  Manage the server, or see the link again: ${C_ACC}sudo openfsdctl$C_0"
}

# setup_run [welcome]: the questions and the steps, until they are through or the user gives up. Status 0: done; 1: the
# user quit, nothing was changed; 2: a step failed (SETUP_WHY), and everything is as it was.
setup_run() {
    local at=${1:-} r
    SETUP_WHY=''
    r=$(node_role)
    if [ "$r" = edge ] || [ "$r" = relay ] || is_witness; then
        ui_msg "Setup" "This machine is part of the network $(fleet_network), as its $(is_witness && echo witness || echo "$r"). The setup is for a server with accounts of its own. To change this machine, use Network or Server settings in the console: sudo openfsdctl"
        return 1
    fi
    wiz_given keep
    while :; do
        if [ "$at" != again ]; then wizard "$at" || { [ -z "$SETUP_WHY" ] || return 2; return 1; }; fi
        setup_apply && return 0
        [ "${UI_ACTIVE:-0}" = 1 ] || return 2 # a move: what happened is on the terminal
        menu_reset
        menu_add ready "Change an answer" "They are all still there."
        menu_add again "Try again" "With the same answers, when you have fixed the cause."
        menu_add log "Show the log" "What each step said."
        menu_add quit "Quit" "To try again later: sudo openfsdctl setup"
        while :; do
            ui_menu "The setup did not work out" "$SETUP_WHY"$'\n\n'"$(cat "$RUN/now" 2>/dev/null)" "${REPLY_KEY:-}" || return 2
            [ "$REPLY_KEY" = log ] || break
            steps_log "The setup did not work out"
        done
        at=$REPLY_KEY
        [ "$at" != quit ] || return 2
    done
}
setup_failed_text() { # after status 2 of setup_run, on the normal terminal
    printf '%s\n' "${C_ERR}$G_NO$C_0 The setup did not work out. $SETUP_WHY"
    [ ! -s "$RUN/now" ] || echo "  $(cat "$RUN/now")"
    echo "  Details: $RUN_LOG"
    if [ "$UI_TTY" = 1 ]; then echo "  To try again: ${C_ACC}sudo openfsdctl setup$C_0"
    else echo "  To try again, run the same command. Another port for the website: --web-port N, for the openfsd client: --client-port N"; fi
}
cmd_setup() { # the interactive setup on an installed server
    ui_start || die "$NEEDS_TERMINAL"
    run_dir
    STOP_NOTE="Stopped. Nothing was changed."
    if ! root_fn legacy_settle >"$RUN/settle" 2>&1; then ui_stop; cat "$RUN/settle"; return 1; fi
    log_start
    setup_run welcome
    case $? in
    0) ui_stop; setup_summary_text ;;
    1) ui_stop; echo "Nothing was changed."; is_set_up || echo "openfsd is installed, but not set up yet: sudo openfsdctl setup"; return 1 ;;
    *) ui_stop; setup_failed_text; return 1 ;;
    esac
}
setup_console() { # the same from the console: the summary is printed, to be read and copied, before it goes on
    root_fn legacy_settle >>"${RUN_LOG:-/dev/null}" 2>&1
    setup_run
    case $? in
    0) mapfile -t VIEW_LINES < <(setup_summary_text "$COLS"); ui_print ;;
    2) [ "${UI_ACTIVE:-0}" = 1 ] || { ui_start; ui_msg "The setup did not work out" "$SETUP_WHY $(cat "$RUN/now" 2>/dev/null) Details: $RUN_LOG" err; } ;; # a move
    esac
}

# ----------------------------------------------------------------------------
# The console
#
# Every screen that shows a list keeps the bar on what was chosen last. A
# small change is confirmed in the next screen's first line (NOTE); something
# that restarts the server or can fail half way runs as a step (scr_do).
# ----------------------------------------------------------------------------

busy() { # MESSAGE: a one-line "working" screen
    UI_TITLE=${UI_TITLE:-}
    UI_BODY=("" "  ${C_ACC}${G_SPIN[0]}${C_0} $1")
    UI_HINT=''
    ui_draw
}
NOTE=''
say_ok() { NOTE="$C_OK$G_OK$C_0 $1"$'\n'; } # shown once, above the next menu
crumb() { local IFS=$'\n' s; s="$*"; printf '%s' "${s//$'\n'/ $G_ARROW }"; } # A B C -> "A › B › C"

# While classic clients can connect from the network: one line for the console and after a move
old_port_note() {
    local ports n
    ports=$(fsd_public_ports | paste -sd, -)
    [ -n "$ports" ] || return 0
    n=$(old_port_users)
    printf 'Port %s is open to classic clients%s. That is officially unsupported: unencrypted, and it may go away in any release. Close it: %s' \
        "$ports" "${n:+ ($n connected now)}" "sudo openfsdctl set OPENFSD_FSD_LEGACY=127.0.0.1:6809"
}
old_port_users() { curl -s -m 2 -H @<(printf 'Authorization: Bearer %s\n' "$(env_or OPENFSD_METRICS_TOKEN "")") "$(http_base)/metrics" 2>/dev/null | sed -n 's/^openfsd_fsd_connections \([0-9]*\).*/\1/p'; }

hdr_refresh() { srv_state; H_VERSION=$(bin_version); hdr_set; }
hdr_set() { # from the last srv_state: one word, the sentence is on Home
    local c=$C_OK w=$ST_WORD net me
    if [ -n "${NET_TOP:-}" ]; then HDR_CONTEXT=$(fleet_network) HDR_STATUS=''; return; fi # no server on this machine
    case $ST_KIND in warn) c=$C_WARN ;; err) c=$C_ERR ;; esac
    case $w in "running, "*) w="needs attention" ;; esac
    net=$(fleet_network) me=$(fleet_self)
    HDR_CONTEXT="${net:+$net $G_ARROW }${me:-$(hostname -s)}"
    HDR_STATUS="$c$G_DOT $w$C_0  $C_D${H_VERSION:-}$C_0"
}

# online_look: ON_ALL people and simulated aircraft, ON_DEMO of them simulated, ON_OLD on classic clients (officially
# unsupported). Status 1, and ON_ALL empty, when the server does not answer.
online_look() {
    local j
    ON_ALL='' ON_DEMO=0 ON_OLD=0
    j=$(curl -s -m 3 "$(http_base)/api/v1/online" 2>/dev/null) || return 1
    read -r ON_ALL ON_DEMO ON_OLD < <(jq -r '.clients | "\(length) \(map(select(.client == "openfsd demo")) | length) \(map(select(.v2 == false)) | length)"' <<<"$j" 2>/dev/null)
    [ -n "$ON_ALL" ]
}
# who_notices: what a restart means for the people online, as a sentence in R (empty: nobody is there)
who_notices() {
    local n
    R=''
    online_look || return 0
    n=$((ON_ALL - ON_DEMO))
    if [ $n = 0 ]; then R="Nobody is online."; return 0; fi
    if [ $n = 1 ]; then R="One person is online."; else R="$n people are online."; fi
    if [ "$ON_OLD" -lt $n ]; then R+=" With the openfsd client they are back by themselves within seconds."; fi
    if [ "$ON_OLD" -gt 0 ]; then R+=" $ON_OLD on classic clients (officially unsupported) have to connect again by hand."; fi
}

# scr_do TITLE DONE CMD...: runs a change as one step and says what came of it. DONE is the sentence for when it worked,
# or a function (one word) that prints it. When it did not work: what the step said last, and how the server is now.
scr_do() {
    local title=$1 good=$2 said
    shift 2
    steps_reset
    step_add "$title" "$@"
    if S_QUIET=1 steps_run "$title"; then
        hdr_refresh
        case $good in *' '* | *.) ;; *) good=$("$good") ;; esac
        ui_msg "$title" "$good" ok
        return 0
    fi
    hdr_refresh
    said=${S_SAID:-It did not work.}
    if [ "$ST_KIND" = err ]; then state_text; said+=$'\n\n'"Now: $R"; fi
    while :; do
        menu_reset
        menu_add ok "Back"
        menu_add log "Show what it did, line by line"
        ui_menu "$C_ERR$G_NO $title: this did not work$C_0" "$said" ok || return 1
        [ "$REPLY_KEY" = log ] || return 1
        mapfile -t VIEW_LINES < <(tail -n 300 "$RUN_LOG" | log_hide)
        VIEW_LINES+=("" "All of it: $RUN_LOG")
        ui_view "What it did" "" "" end
    done
}
scr_apply() { local t=$1; shift; scr_do "$t" "Done." "$@"; } # TITLE CMD...

# ---- starting, stopping, signing in ----------------------------------------------

state_text() { # -> R: how the server is, in sentences (from the last srv_state)
    local since=''
    [ -z "$ST_SINCE" ] || since=" since $(when "$ST_SINCE")"
    case $ST_WORD in
    running) R="Running$since." ;;
    "running, disk nearly full") R="Running$since, but the disk is nearly full: $ST_WHY." ;;
    "running, with a problem") case $ST_WHY in
        "event loop lag"* | "worker queue"* | "output backlog"*) R="Running$since, but overloaded: $ST_WHY. People may see delays." ;;
        store:*) R="Running$since, but its database is slow or does not answer ($ST_WHY)." ;;
        *) R="Running$since, with a problem: $ST_WHY." ;;
        esac ;;
    stopped) R="Stopped$since. Nobody can connect, and the website is off." ;;
    "does not start") R="The server does not start: $ST_WHY. Nobody can connect." ;;
    starting) R="Starting$G_ELL" ;;
    *) R="${ST_WORD^}$since${ST_WHY:+: $ST_WHY}." ;;
    esac
}
sh_start() { svc start 2>/dev/null; wait_healthy 120; } # wait_healthy says what is wrong, in the server's words
sh_restart() { cluster_step_down; svc restart 2>/dev/null; wait_healthy 120; }
sh_stop() { cluster_step_down; srv_halt; }
srv_start() { scr_do "Start the server" "The server runs. People can connect." sh_start; }
srv_restart() {
    local t
    if ! cluster_spare_me; then
        ui_confirm "Restart all the same?" "Better not now: $CLUSTER_WHY." no "Restart" "Leave it running" || return 1
    fi
    who_notices; t=$R
    ui_confirm "Restart the server?" "${t:-Everybody is disconnected for a few seconds.}" yes "Restart" "Cancel" || return 1
    scr_do "Restart the server" "The server runs again." sh_restart
}
srv_stop() {
    online_look
    ui_confirm "Stop the server?" "$([ "${ON_ALL:-0}" -gt "${ON_DEMO:-0}" ] && echo "$((ON_ALL - ON_DEMO)) people are online now and are disconnected. ")Until you start it again nobody can connect, and the website is off. It also starts when this machine is restarted." no "Stop it" "Leave it running" || return 1
    scr_do "Stop the server" "The server is stopped. To start it again: Home, or sudo openfsdctl start." sh_stop
}

# need_server TITLE: the server answers; if not, the user is told why and can start it. Status 1: it still does not.
need_server() {
    while :; do
        srv_state
        [ "$ST_KIND" = err ] || return 0
        hdr_set
        state_text
        ui_confirm "$1" "$R This screen needs the running server." yes "Start the server" "Back" || return 1
        srv_start || return 1
    done
}
v_cid() { case $1 in "" | *[!0-9]* | ??????????*) echo "A CID is a number. The first administrator has 1."; return 1 ;; esac; }

# need_api [WHY]: signed in, or asked for it until it works. Status 1: the user went back.
need_api() {
    local cid=${API_CID:-1} err=${1:-}
    [ -n "$API_TOKEN" ] && return 0
    need_server "Sign in" || return 1
    while :; do
        ui_input "$(crumb "Sign in" "Your CID")" "${err:+$C_WARN$G_WARN$C_0 $err$'\n\n'}Users and the server's name are changed by somebody with an account on this server: a supervisor or an administrator. The first administrator is CID 1; its password was shown when openfsd was installed." "$cid" "" v_cid || return 1
        cid=$((10#$REPLY)) err=''
        while ui_input "$(crumb "Sign in" "Password for CID $cid")" "${err:+$C_ERR$G_NO $err$C_0}" "" secret; do
            [ -n "$REPLY" ] || { err="Type the password, or go back with esc."; continue; }
            busy "Signing in$G_ELL"
            if ! api_login "$cid" "$REPLY"; then
                err=$(api_err)
                [ "$API_CODE" != 000 ] || need_server "Sign in" || return 1
                continue
            fi
            # the password was right; who is it?
            api_raw POST /api/v1/user/load "{\"cid\":$cid}" &&
                IFS=$'\x1f' read -r API_RATING API_NAME < <(jq -r '.data | [(.network_rating | tostring), ((.first_name // "") + " " + (.last_name // "") | gsub("[[:cntrl:]]"; " ") | sub(" +$"; ""))] | join("\u001f")' <<<"$API_BODY")
            [ "${API_RATING:-12}" -lt 11 ] || return 0
            err="CID $cid is $(rating_name "$API_RATING"). This needs a supervisor or an administrator."
            api_forget
            break
        done
    done
}
need_admin() { # TITLE
    need_api || return 1
    while [ "${API_RATING:-12}" -lt 12 ]; do
        ui_confirm "$1" "Only an administrator can change this. You are signed in as $API_NAME (CID $API_CID, $(rating_name "$API_RATING"))." yes "Sign in as somebody else" "Back" || return 1
        api_forget
        need_api || return 1
    done
}
item_signout() { menu_add signout "Sign out" "Or sign in as somebody else: the console asks again when it needs to know." "$C_D${API_NAME:0:24} (CID $API_CID)$C_0"; }

# On an edge or a relay the accounts and the name are somewhere else
at_core() { # TITLE
    case $(node_role) in edge | relay) ;; *) return 0 ;; esac
    ui_msg "$1" "This server is $(node_role | sed 's/^edge/an edge/; s/^relay/a relay/') of a network. Accounts, the name and the backups are kept by the network's core server: open the console there (sudo openfsdctl)." warn
    return 1
}

# ---- who is online ---------------------------------------------------------------

CL_ROWS=() # one a session: ID CALLSIGN CID NAME KIND WHERE CLIENT (separated by \x1f)
CL_WAS=''
scr_clients_fill() { # (was: the item the bar is on, of ui_menu)
    local j sel_id=${was:-} rows=() r id cs cid name kind where client wn n=0 atc=0 t
    if j=$(curl -s -m 5 "$(http_base)/api/v1/online" 2>/dev/null) && mapfile -t rows < <(jq -r '
        .clients | sort_by(.callsign)[] | [.id, .callsign, (.cid | tostring), .name, (if .kind == "atc" then "controller" else .kind end),
        (if .kind == "atc" then .frequency else "\(.altitude // 0) ft" end), .client] | map(tostring | gsub("[[:cntrl:]]"; " ")) | join("\u001f"), "end"' <<<"$j" 2>/dev/null) && [ "${j:0:1}" = '{' ]; then
        case $sel_id in c:*) for r in "${CL_ROWS[@]}"; do [ "${r%%$'\x1f'*}" != "${sel_id#c:}" ] || { IFS=$'\x1f' read -r id CL_WAS _ <<<"$r"; }; done ;; *) CL_WAS='' ;; esac
        CL_ROWS=(); for r in "${rows[@]}"; do [ "$r" = end ] || CL_ROWS+=("$r"); done
        t=''
    else
        t="$C_ERR$G_NO The server does not answer.$C_0 This is who was online before."$'\n' # not "nobody is online"
        hdr_refresh
    fi
    menu_reset
    M_REFRESH=scr_clients_fill M_TICK=5 M_FIT=scr_clients_fit
    [ ${#CL_ROWS[@]} = 0 ] || menu_add bc "Message everyone"
    wn=$((W - 6 - 12 - 9 - 12 - 10)) # a name gets what the others leave (each column is followed by a space)
    row_ 11 CALLSIGN 8 CID $((wn - 1)) NAME 11 "" 0 ""
    menu_sep "   $R"
    for r in "${CL_ROWS[@]}"; do
        IFS=$'\x1f' read -r id cs cid name kind where client <<<"$r"
        n=$((n + 1)); [ "$kind" = controller ] && atc=$((atc + 1))
        row_ 11 "$cs" 8 "$cid" $((wn - 1)) "$name" 11 "$kind" 0 "$where"
        menu_add "c:$id" "$R"
    done
    # the bar is on somebody else now: said until the next key
    [ -z "$CL_WAS" ] || [[ " ${M_KEYS[*]} " == *" $sel_id "* ]] || t+="$C_WARN$CL_WAS has left.$C_0 "
    if [ $n = 0 ]; then t+="Nobody is online."; else t+="$n online: $((n - atc)) pilots, $atc controllers. Choose one to send a message or to disconnect."; fi
    M_INTRO="$NOTE$t"
}
scr_clients_fit() { local was=$k; scr_clients_fill; } # (k: the item the bar is on, of ui_menu)
v_text() { [ -n "${1// /}" ] || { echo "Type the message first."; return 1; }; [ ${#1} -le 1000 ] || { echo "At most 1000 characters."; return 1; }; }
scr_clients() {
    local def='' next=''
    need_server "Who is online" || return 0
    while :; do
        busy "Looking who is online$G_ELL"
        scr_clients_fill
        NOTE=''
        [[ " ${M_KEYS[*]} " == *" $def "* ]] || def=$next
        ui_menu "Who is online" "" "$def" || return 0
        def=$REPLY_KEY
        case $def in
        bc)
            need_api || continue
            ui_input "$(crumb "Who is online" "Message everyone")" "Everybody who is online gets it, as a message from the server." "" "" v_text || continue
            if api POST /api/v1/fsdconn/broadcast "$(jq -cn --arg t "$REPLY" '{text:$t}')"; then say_ok "Sent to everyone."; else ui_msg "Not sent" "$(api_err)" err; fi
            ;;
        c:*)
            next=$(printf '%s\n' "${M_KEYS[@]}" | grep -A1 -xF "$def" | tail -n1) # when they are gone, the bar is on the one after them
            scr_client "${def#c:}"
            ;;
        esac
    done
}
scr_client() { # SESSION-ID
    local id cs cid name kind where client r t
    for r in "${CL_ROWS[@]}"; do IFS=$'\x1f' read -r id cs cid name kind where client <<<"$r"; [ "$id" != "$1" ] || break; done
    t=$(crumb "Who is online" "$cs")
    menu_reset
    menu_add msg "Send a message"
    menu_add kick "Disconnect" "They can connect again at once. To keep somebody out, suspend the account."
    if [ "$client" != "openfsd demo" ]; then
        menu_add suspend "Suspend the account" "CID $cid is disconnected and cannot sign in until you lift it. The rating is remembered."
        menu_add account "Open the account" "Name, rating, password."
    fi
    ui_menu "$t" "$name, CID $cid, $kind, $where$([ "$client" = "openfsd demo" ] && echo ". Simulated by the server's demo traffic" || echo "${client:+, with $client}")." msg || return 0
    need_api || return 0
    case $REPLY_KEY in
    msg)
        ui_input "$t" "The message for $name. They see it as a message from the server." "" "" v_text || return 0
        if api POST /api/v1/fsdconn/message "$(jq -cn --arg i "$id" --arg t "$REPLY" '{id:$i,text:$t}')"; then say_ok "Sent to $cs."; else ui_msg "Not sent" "$(api_err)" err; fi
        ;;
    kick)
        ui_input "$t" "Disconnect $name (CID $cid). This is the reason they are shown; change it if you like." "Disconnected by a supervisor" || return 0
        if api POST /api/v1/fsdconn/kickuser "$(jq -cn --arg i "$id" --arg r "$REPLY" '{id:$i,reason:$r}')"; then say_ok "$cs is disconnected."; else ui_msg "Not disconnected" "$(api_err)" err; fi
        ;;
    suspend) user_suspend "$cid" "$name" ;;
    account) scr_user "$cid" ;;
    esac
}

# ---- users -----------------------------------------------------------------------

RATINGS=("-1 Inactive" "0 Suspended" "1 Observer" "2 Student 1" "3 Student 2" "4 Student 3" "5 Controller 1" "6 Controller 2" "7 Controller 3" "8 Instructor 1" "9 Instructor 2" "10 Instructor 3" "11 Supervisor" "12 Administrator")
rating_() { local r; R=$1; for r in "${RATINGS[@]}"; do [ "${r%% *}" != "$1" ] || R=${r#* }; done; } # NUMBER -> R
rating_name() { rating_ "$1"; printf '%s' "$R"; }
pick_rating() { # TITLE DEFAULT [MORE] -> REPLY: up to one's own
    local r t
    menu_reset
    for r in "${RATINGS[@]}"; do
        case ${r%% *} in
        -1) t="Cannot sign in: an account that is not used any more." ;;
        0) t="Cannot sign in." ;;
        1) t="The usual one: pilots, and controllers who only watch." ;;
        11) t="May also message and disconnect people, and manage the accounts below supervisor." ;;
        12) t="May do everything, also change the server's name and settings on the website." ;;
        *) t='' ;;
        esac
        [ "${r%% *}" -gt "${API_RATING:-12}" ] || menu_add "${r%% *}" "${r#* }" "$t"
    done
    ui_menu "$1" "What this person may do.${3:+ $3}" "$2" || return 1
    REPLY=$REPLY_KEY
}

v_long() { [ "$(bytes "$1")" -le "$2" ] || { echo "That is too long: $2 letters at most, and a letter such as ü or Я counts as two."; return 1; }; } # TEXT BYTES
v_name_opt() { v_long "$1" 63; }
v_person() { [ -n "${1// /}" ] || { echo "Type a name."; return 1; }; v_name_opt "$1"; }
v_email() { case $1 in "") ;; *" "* | *@*@*) echo "An address like name@example.org, or nothing."; return 1 ;; ?*@?*) v_long "$1" 127 || return 1 ;; *) echo "An address like name@example.org, or nothing."; return 1 ;; esac; }
v_pilot() { [[ $1 =~ ^[0-9]{1,3}$ ]] && [ $((10#$1)) -le 255 ] || { echo "A whole number from 0 to 255. Most servers leave it at 0."; return 1; }; }

scr_users() {
    local q='' page=1 total def=search c f l r e wn t
    at_core "Users" || return 0
    need_api || return 0
    while :; do
        busy "Loading the users$G_ELL"
        api GET "/api/v1/users?page=$page&query=$(jq -rn --arg q "$q" '$q|@uri')" || { ui_msg "Users" "$(api_err)" err; return 0; }
        total=$(jq -r '.data.total // 0' <<<"$API_BODY")
        [ "$page" = 1 ] || [ $(((page - 1) * 50)) -lt "$total" ] || { page=$((page - 1)); continue; } # the last one on a page was deleted
        menu_reset
        menu_add search "Find somebody$G_ELL" "By CID, or part of a name or email address."
        [ -z "$q" ] || menu_add all "Show everybody again"
        menu_add new "+ Create an account"
        item_signout
        [ "$page" = 1 ] || menu_add prev "Previous 50"
        wn=$((W - 6 - 9 - 14 - 1)); [ "$W" -lt 90 ] || wn=$((wn - 32))
        row_ 8 CID $wn NAME 13 RATING 0 "$([ "$W" -lt 90 ] || echo EMAIL)"
        M_FIT="return" # the columns are made for this width
        [ "$total" = 0 ] || menu_sep "   $R"
        while IFS=$'\x1f' read -r c f l r e; do # \x1f, not a tab: read makes one of several empty fields
            t="$f $l"; [ -n "${t// /}" ] || t="$C_D(no name)$C_0"
            rating_ "$r"; [ "$r" -gt 0 ] || R="$C_WARN$R$C_0"
            row_ 8 "$c" $wn "$t" 13 "$R" 0 "$([ "$W" -lt 90 ] || printf %s "$e")"
            menu_add "u$c" "$R"
        done < <(jq -r '.data.users[] | [.cid, .first_name // "", .last_name // "", .network_rating, .email // ""] | map(tostring | gsub("[[:cntrl:]]"; " ")) | join("\u001f")' <<<"$API_BODY")
        [ $((page * 50)) -ge "$total" ] || menu_add next "Next 50"
        if [ "$total" = 0 ]; then t="Nobody matches \"$q\"."
        else
            t="$total users"; [ "$total" != 1 ] || t="One user"
            [ -z "$q" ] || t+=" with \"$q\""
            [ "$total" -le 50 ] || t+=", here $(((page - 1) * 50 + 1)) to $((page * 50 < total ? page * 50 : total))"
            t+=.
        fi
        t=$NOTE$t NOTE=''
        ui_menu "Users" "$t" "$def" || return 0
        def=$REPLY_KEY
        case $def in
        new) scr_user_create ;;
        search) ui_input "$(crumb Users "Find somebody")" "A CID, or part of a name or email address." "$q" && { q=$REPLY; page=1; } ;;
        all) q='' page=1 def=search ;;
        prev) page=$((page - 1)); [ $page -gt 1 ] || def=next ;;
        next) page=$((page + 1)); [ $((page * 50)) -lt "$total" ] || def=prev ;;
        signout) api_forget; need_api || return 0 ;;
        u*) scr_user "${def#u}" ;;
        esac
    done
}

# The website as people reach it: the address in the server's own feed (its web address setting, or else the name it was
# asked by). Status 1: only this machine can open it.
web_addr() {
    local h a
    a=$(http_addr) h=$(env_or OPENFSD_V2_PUBLIC_HOST "$(primary_ip)")
    case $h in *:*:*) h="[$h]" ;; esac
    h=$(curl -s -m 3 -H "Host: $h$([ "${a##*:}" = 80 ] || echo ":${a##*:}")" "$(http_base)/api/v1/data/status.json" 2>/dev/null | jq -r '.data.v3[0] // empty' 2>/dev/null)
    h=${h%/api/*}
    if [ "$(conf_or HTTPS off)" = caddy ] && [ -n "$(conf_or DOMAIN "")" ]; then h=https://$(conf_or DOMAIN ""); fi
    [ -n "$h" ] || return 1
    case $h in https:*) ;; *) case $a in 127.* | localhost:* | "[::1]"*) return 1 ;; esac ;; esac
    printf '%s' "$h"
}
show_login() { # TITLE CID NAME PASSWORD: what to send to somebody, in one piece
    local w l
    w=$(web_addr) l=$(join_link)
    ui_msg "$1" "The password is not shown again. Send this to $3:"$'\n\n'"CID: $2"$'\n'"Password: $4${w:+$'\n'Website: $w}${l:+$'\n'Join link: $l}" ok keep
}
scr_user_create() {
    local f='' l='' e='' r=1 p='' pw err='' def=first cid
    while :; do # a form: what was typed stays until it is created or left
        menu_reset
        row_ 14 "First name" 0 "$f"; menu_add first "$R"
        row_ 14 "Last name" 0 "$l"; menu_add last "$R"
        row_ 14 "Email" 0 "${e:-${C_D}none$C_0}"; menu_add email "$R" "Only supervisors and administrators see it."
        rating_ "$r"; row_ 14 "Rating" 0 "$R"; menu_add rating "$R"
        row_ 14 "Password" 0 "$([ -n "$p" ] && echo "chosen" || echo "${C_D}a random one$C_0")"; menu_add pw "$R"
        menu_add create "Create the account"
        ui_menu "$(crumb Users "Create an account")" "${err:+$C_ERR$G_NO $err$C_0$'\n'}The server gives out the CID, the number they sign in with." "$def" || {
            [ -z "$f$l$e$p" ] && return
            ui_confirm "Leave without creating the account?" "What you typed is not kept." no "Leave" "Go on" && return
            continue
        }
        def=$REPLY_KEY err=''
        case $def in
        first) ui_input "First name" "" "$f" "" v_person && { f=$REPLY; def=last; } ;;
        last) ui_input "Last name" "" "$l" "" v_name_opt && { l=$REPLY; def=create; } ;;
        email) ui_input "Email" "Not needed. It helps to find somebody." "$e" "" v_email && { e=$REPLY; def=create; } ;;
        rating) pick_rating "Rating" "$r" && { r=$REPLY; def=create; } ;;
        pw) ui_input "Password" "8 to 72 characters. Leave it empty for a random one." "" secret v_pw_opt && { p=$REPLY; def=create; } ;;
        create)
            [ -n "${f// /}" ] || { err="A first name, please."; def=first; continue; }
            pw=${p:-$(rand_pw)}
            if ! api POST /api/v1/user/create "$(P=$pw jq -cn --arg f "$f" --arg l "$l" --arg e "$e" --argjson r "$r" '{first_name:$f,last_name:$l,email:$e,network_rating:$r,password:env.P}')"; then err=$(api_err); continue; fi
            cid=$(jq -r '.data.cid' <<<"$API_BODY")
            show_login "Account created" "$cid" "$f${l:+ $l}" "$pw"
            say_ok "$f${l:+ $l} has CID $cid."
            return
            ;;
        esac
    done
}

# user_get CID -> A_FIRST A_LAST A_EMAIL A_RATING A_PILOT A_CREATED A_CHANGED, and A_NAME for sentences.
# (POST /user/load has only the names and the rating.)
user_get() {
    local page=1 n row
    while :; do
        api GET "/api/v1/users?page=$page&query=$1" || return 1
        { read -r n; IFS='' read -r row; } < <(jq -r --argjson c "$1" '(.data.users | length), (.data.users[] | select(.cid == $c)
            | [.first_name, .last_name, .email, .network_rating, .pilot_rating, .created_at, .updated_at] | map(. // "" | tostring | gsub("[[:cntrl:]]"; " ")) | join("\u001f"))' <<<"$API_BODY")
        [ -z "$row" ] || break
        [ "${n:-0}" -ge 50 ] || { API_CODE=404 API_BODY=''; return 1; }
        page=$((page + 1))
    done
    IFS=$'\x1f' read -r A_FIRST A_LAST A_EMAIL A_RATING A_PILOT A_CREATED A_CHANGED <<<"$row"
    A_NAME="$A_FIRST $A_LAST" A_NAME=${A_NAME# } A_NAME=${A_NAME% }
    [ -n "$A_NAME" ] || A_NAME="CID $1"
}
user_patch() { api PATCH /api/v1/user/update "$(V=$3 jq -cn --argjson c "$1" --arg k "$2" '{cid:$c} + {($k):(env.V | fromjson)}')"; } # CID FIELD JSON
# Suspended and Inactive are ratings, so the one before is gone from the server. It is kept here, for the day they
# come back: $ETC/history/ratings.json, one line each, the newest last.
RATING_HISTORY() { printf '%s/history/ratings.json' "$ETC"; }
rating_keep() { # CID RATING
    local line
    line=$(jq -cn --argjson t "$(now)" --argjson c "$1" --argjson r "$2" '{at:$t, cid:$c, rating:$r}') && as_root install -d -m 0750 "$ETC/history" &&
        printf '%s\n' "$line" | as_root sh -c 'umask 077; f=$1; { tail -n 1999 "$f" 2>/dev/null; cat; } >"$f.new" && mv -f "$f.new" "$f"' sh "$(RATING_HISTORY)"
}
rating_kept() { # CID -> KEPT KEPT_AT; status 1 and nothing when it is not known here
    KEPT='' KEPT_AT=''
    IFS=' ' read -r KEPT KEPT_AT < <(as_root cat "$(RATING_HISTORY)" 2>/dev/null | jq -r --argjson c "$1" 'select(.cid == $c) | "\(.rating) \(.at)"' 2>/dev/null | tail -n1)
    [ -n "$KEPT" ]
}
# The account we are signed in with keeps its rating. That also keeps the last administrator: only administrators
# change administrators, so whoever changes another one is still there.
not_me() { # CID NAME: status 1, and why, when it is
    [ "$1" = "$API_CID" ] || return 0
    if [ "${API_RATING:-12}" -ge 12 ]; then
        ui_msg "This is your own account" "You are signed in as $2, so this account keeps its rating and cannot be suspended or deleted. If it were the last administrator, nobody could make another one."$'\n\n'"To change it, sign in as another administrator. If there is none yet, first give somebody you trust the rating Administrator." warn
    else ui_msg "This is your own account" "You are signed in as $2, so this account keeps its rating and cannot be suspended or deleted here. An administrator can do that." warn; fi
    return 1
}
user_lower() { # CID NAME OLD NEW DONE [MORE]: a rating of 0 or -1 locks them out, and the old one is kept for later
    local kept=''
    user_patch "$1" network_rating "$4" || { ui_msg "Not changed" "$(api_err)" err; return 1; }
    if [ "$4" -lt 1 ] && [ "$3" -ge 1 ]; then
        if rating_keep "$1" "$3"; then kept=" Before: $(rating_name "$3"), remembered here."; else kept=" Note it, it is kept nowhere: the rating before was $(rating_name "$3")."; fi
    fi
    say_ok "$5$kept${6:+ $6}"
}
user_suspend() { # CID NAME
    not_me "$1" "$2" || return 1
    user_get "$1" || { ui_msg "Not suspended" "$(api_err)" err; return 1; }
    [ "$A_RATING" -ge 1 ] || { ui_msg "$2" "This account cannot sign in already: it is $(rating_name "$A_RATING")." ok; return 1; }
    ui_confirm "Suspend $2 (CID $1)?" "They are disconnected and cannot sign in until you lift it. Their rating is $(rating_name "$A_RATING") now; it is remembered, and offered when you lift the suspension. Nothing else changes." no "Suspend" "Cancel" || return 1
    user_lower "$1" "$2" "$A_RATING" 0 "$2 is suspended." "To lift it: Users, CID $1."
}
scr_user() { # CID
    local cid=$1 def=first t p me=0 v above
    [ "$cid" = "$API_CID" ] && me=1
    while :; do
        user_get "$cid" || { [ "$API_CODE" != 404 ] || API_BODY='{"err":"x"}'; ui_msg "$(crumb Users "CID $cid")" "$([ "$API_CODE" = 404 ] && echo "There is no account with CID $cid." || api_err)" err; return; }
        t=$(crumb Users "$A_NAME")
        menu_reset
        row_ 14 "First name" 0 "$A_FIRST"; menu_add first "$R"
        row_ 14 "Last name" 0 "${A_LAST:-${C_D}none$C_0}"; menu_add last "$R"
        row_ 14 "Email" 0 "${A_EMAIL:-${C_D}none$C_0}"; menu_add email "$R"
        rating_ "$A_RATING"
        if [ "$A_RATING" -lt 1 ]; then v=$R; R="$C_WARN$v$C_0 (cannot sign in$(rating_kept "$cid" && echo ", was $(rating_name "$KEPT")"))"; fi
        row_ 14 "Rating" 0 "$R"; menu_add rating "$R"
        row_ 14 "Pilot rating" 0 "$A_PILOT"; menu_add pilot "$R"
        # a supervisor changes only accounts below their own
        above=0; [ $me = 1 ] || [ "$API_RATING" -ge 12 ] || [ "$A_RATING" -lt "$API_RATING" ] || above=1
        [ $above = 1 ] || menu_add password "Set a new password" "For somebody who forgot theirs. They are signed out everywhere and disconnected."
        if [ $above = 1 ]; then :
        elif [ "$A_RATING" -lt 1 ]; then menu_add lift "$([ "$A_RATING" = 0 ] && echo "Lift the suspension" || echo "Let them sign in again")" "They can sign in again, with the rating you choose."
        elif [ $me = 0 ]; then menu_add suspend "Suspend" "They are disconnected and cannot sign in until you lift it. The rating is remembered."; fi
        [ $((me + above)) -gt 0 ] || menu_add delete "Delete the account"
        v="CID $cid$([ $me = 1 ] && echo ", the account you are signed in with")."
        [ -z "$A_CREATED" ] || v+=" Created $(when "$(epoch "$A_CREATED")"), last changed $(when "$(epoch "$A_CHANGED")")."
        [ $above = 0 ] || v+=" Only an administrator can change this account: its rating is not below yours."
        v=$NOTE$v NOTE=''
        ui_menu "$t" "$v" "$def" || return
        def=$REPLY_KEY
        [ $above = 0 ] || continue
        case $def in
        first) ui_input "$(crumb "$t" "First name")" "" "$A_FIRST" "" v_person && user_field "$cid" first_name "$A_FIRST" "The first name is now $REPLY." ;;
        last) ui_input "$(crumb "$t" "Last name")" "" "$A_LAST" "" v_name_opt && user_field "$cid" last_name "$A_LAST" "The last name is now ${REPLY:-empty}." ;;
        email) ui_input "$(crumb "$t" "Email")" "" "$A_EMAIL" "" v_email && user_field "$cid" email "$A_EMAIL" "The email address is now ${REPLY:-empty}." ;;
        pilot) ui_input "$(crumb "$t" "Pilot rating")" "A number from 0 to 255 that other programs can show. It gives no rights here." "$A_PILOT" "" v_pilot && REPLY=$((10#$REPLY)) && user_field "$cid" pilot_rating "$A_PILOT" "The pilot rating is now $REPLY." ;;
        rating | lift)
            not_me "$cid" "$A_NAME" || { def=rating; continue; }
            v=''
            if [ "$A_RATING" -lt 1 ]; then
                if rating_kept "$cid"; then v="Until $(when "$KEPT_AT"): $(rating_name "$KEPT")."; else v="Which rating they had before is not known on this server."; KEPT=1; fi
                [ "$KEPT" -le "${API_RATING:-12}" ] || KEPT=1
            fi
            pick_rating "$(crumb "$t" "Rating")" "$([ "$def" = lift ] && echo "$KEPT" || echo "$A_RATING")" "$v" || continue
            def=rating
            [ "$REPLY" != "$A_RATING" ] || continue
            if [ "$REPLY" -lt "$A_RATING" ]; then
                v=$REPLY
                ui_confirm "Make $A_NAME $(rating_name "$v")?" "That is less than $(rating_name "$A_RATING"), which they are now. They are signed out and disconnected once." no "Make them $(rating_name "$v")" "Cancel" || continue
                user_lower "$cid" "$A_NAME" "$A_RATING" "$v" "$A_NAME is now $(rating_name "$v")."
            else user_field "$cid" network_rating "$A_RATING" "$A_NAME is now $(rating_name "$REPLY")."; fi
            ;;
        password)
            ui_input "$(crumb "$t" "New password")" "8 to 72 characters. Leave it empty for a random one." "" secret v_pw_opt || continue
            v=$REPLY p=${REPLY:-$(rand_pw)}
            if ! user_patch "$cid" password "$(json_str "$p")"; then ui_msg "Not changed" "$(api_err)" err; continue; fi
            [ $me = 0 ] || api_login "$cid" "$p" || api_forget # the change signed us out as well
            if [ $me = 1 ] && [ -n "$v" ]; then say_ok "Your password is changed."; else show_login "New password for $A_NAME" "$cid" "$A_NAME" "$p"; fi
            ;;
        suspend) user_suspend "$cid" "$A_NAME"; def=lift ;;
        delete)
            not_me "$cid" "$A_NAME" || continue
            ui_confirm "Delete $A_NAME (CID $cid)?" "The account and its flight plans are removed, and they are disconnected. There is no undo; only an earlier backup still has it. To keep somebody out for a while, suspend them instead." no "Delete" "Keep" || continue
            if api DELETE "/api/v1/user/$cid"; then say_ok "$A_NAME (CID $cid) was deleted."; return; else ui_msg "Not deleted" "$(api_err)" err; fi
            ;;
        esac
    done
}
user_field() { # CID FIELD OLD DONE: saves REPLY, when it is something new
    local v
    [ "$REPLY" != "$3" ] || return 0
    case $2 in *_rating) v=$REPLY ;; *) v=$(jq -cn --arg v "$REPLY" '$v') ;; esac
    if user_patch "$1" "$2" "$v"; then say_ok "$4"; else ui_msg "Not saved" "$(api_err)" err; fi
}

# ---- name and welcome message (stored in the database) ----------------------------

declare -A SITE=()
site_label() {
    case $1 in
    FSD_SERVER_IDENT) echo "Name" ;;
    WELCOME_MESSAGE) echo "Welcome message" ;;
    FSD_SERVER_LOCATION) echo "Location" ;;
    API_SERVER_BASE_URL) echo "Website address" ;;
    FSD_SERVER_HOSTNAME) echo "Host in the server list" ;;
    *) echo "$1" ;;
    esac
}
site_load() { # -> SITE
    local k v
    api GET /api/v1/config/load || return 1
    SITE=()
    while IFS=$'\x1f' read -r -d $'\x1e' k v; do SITE[$k]=$v; done < <(jq -rj '.data.key_value_pairs[] | .key, "\u001f", (.value | gsub("\r"; "")), "\u001e"' <<<"$API_BODY")
}
# site_save KEY VALUE: what it was goes to the history first, one line of JSON a change
SITE_HISTORY() { printf '%s/history/site.json' "$ETC"; }
site_save() {
    local line
    api POST /api/v1/config/update "$(jq -cn --arg k "$1" --arg v "$2" '{key_value_pairs:[{key:$k,value:$v}]}')" || return 1
    line=$(jq -cn --arg t "$(now)" --arg k "$1" --arg o "${SITE[$1]:-}" --arg v "$2" '{at:($t | tonumber), key:$k, old:$o, new:$v}')
    as_root install -d -m 0750 "$ETC/history"
    printf '%s\n' "$line" | as_root sh -c 'umask 077; f=$1; { tail -n 49 "$f" 2>/dev/null; cat; } >"$f.new" && mv -f "$f.new" "$f"' sh "$(SITE_HISTORY)"
    SITE[$1]=$2
}
bytes() { local LC_ALL=C; printf '%s' ${#1}; } # the server counts bytes; called in $(...) only
v_site() { # the validator for SITE_KEY
    local max=127
    case $SITE_KEY in
    FSD_SERVER_IDENT) max=63; [ -n "${1// /}" ] || { echo "The server needs a name."; return 1; } ;;
    FSD_SERVER_HOSTNAME) case $1 in *[[:space:]/]*) echo "Only the host, such as fsd.example.org: no address with http:// and no spaces."; return 1 ;; esac ;;
    API_SERVER_BASE_URL)
        [ -z "$1" ] || [[ $1 =~ ^https?://[A-Za-z0-9.:@%~_-]|^https?://\[ ]] && [[ ! $1 =~ [^]A-Za-z0-9.:@%~_/[-] ]] || { echo "An address such as https://fsd.example.org, or nothing."; return 1; }
        return 0
        ;;
    esac
    case $1 in *:*) echo "A ':' is not possible here: it separates fields in what the server sends."; return 1 ;; esac
    [ "$(bytes "$1")" -le $max ] || { echo "That is too long: $max letters at most."; return 1; }
}
one_line() { # TEXT -> R: its first line, and how many there are
    local n=${1//[!$'\n']/}
    R=${1%%$'\n'*}
    [ -z "$n" ] || R+=" $C_D(${#n} more)$C_0"
}
scr_site() {
    local k def=FSD_SERVER_IDENT t help typed title="Name and welcome message"
    at_core "$title" || return 0
    need_admin "$title" || return 0
    while :; do
        site_load || { ui_msg "$title" "$(api_err)" err; return; }
        menu_reset
        for k in FSD_SERVER_IDENT WELCOME_MESSAGE FSD_SERVER_LOCATION API_SERVER_BASE_URL FSD_SERVER_HOSTNAME; do
            one_line "${SITE[$k]:-}"
            case $k in
            FSD_SERVER_IDENT) help="People see it on the website and in their client." ;;
            WELCOME_MESSAGE) help="Everybody who connects gets it, one message a line."; R=${R/ more)/ more lines)} R=${R/(1 more lines)/(1 more line)} ;;
            FSD_SERVER_LOCATION) help="Where the server is, for lists of servers: a town or a country." ;;
            API_SERVER_BASE_URL) help="How people reach the website, such as https://fsd.example.org. Empty: the address each of them used." ;;
            FSD_SERVER_HOSTNAME) help="For programs that read lists of servers. It is not the address in the join link; that one is in Server settings, Network." ;;
            esac
            row_ 25 "$(site_label "$k")" 0 "${R:-${C_D}empty$C_0}"
            menu_add "$k" "$R" "$help"
        done
        as_root test -s "$(SITE_HISTORY)" && menu_add history "What was changed, and undo" "The changes made with openfsdctl."
        item_signout
        t="$NOTE"'A change is there at once; nothing is restarted. All servers of a network share it.' NOTE=''
        ui_menu "$title" "$t" "$def" || return
        def=$REPLY_KEY
        case $def in
        history) scr_site_history ;;
        signout) api_forget; need_admin "$title" || return 0 ;;
        WELCOME_MESSAGE) scr_welcome ;;
        *)
            SITE_KEY=$def typed=${SITE[$def]:-}
            while ui_input "$(crumb "$title" "$(site_label "$def")")" "$(site_help "$def")" "$typed" "" v_site; do
                typed=$REPLY
                [ "$typed" != "${SITE[$def]:-}" ] || break
                if site_save "$def" "$typed"; then say_ok "$(site_label "$def") is now ${typed:-empty}."; break; fi
                ui_msg "Not saved" "$(api_err)" err # and again, with what was typed
            done
            ;;
        esac
    done
}
site_help() {
    case $1 in
    FSD_SERVER_IDENT) echo "The name of your server, as people see it on the website and in their client." ;;
    FSD_SERVER_LOCATION) echo "A town or a country, for lists of servers." ;;
    API_SERVER_BASE_URL) echo "How people reach the website, such as https://fsd.example.org. Empty: the address each of them used." ;;
    *) echo "The host for lists of servers, such as fsd.example.org." ;;
    esac
}
v_welcome() { [ "$(bytes "$1")" -le 500 ] || { echo "That is too long for one line. Make two of it."; return 1; }; }
scr_welcome() { # line by line; the server sends each as a message of its own, and no empty ones
    local -a L=() R0=()
    local t i def=add dirty=0 v title
    title=$(crumb "Name and welcome message" "Welcome message")
    mapfile -t R0 <<<"${SITE[WELCOME_MESSAGE]:-}"
    for t in "${R0[@]}"; do [ -z "${t//[[:space:]]/}" ] || L+=("$t"); done
    while :; do
        menu_reset
        for i in "${!L[@]}"; do menu_add "l$i" "${L[i]}"; done
        menu_add add "+ Add a line"
        [ $dirty = 0 ] || menu_add save "Save"
        t="Everybody who connects gets these lines, from top to bottom."
        [ ${#L[@]} -gt 0 ] || t="There is no welcome message. Add a line to have one."
        [ $dirty = 0 ] || t+=" ${C_WARN}Not saved yet.$C_0"
        if ! ui_menu "$title" "$t" "$def"; then
            [ $dirty = 1 ] || return 0
            menu_reset; menu_add save "Save"; menu_add drop "Throw the changes away"; menu_add on "Go on editing"
            ui_menu "$title" "The changes are not saved yet." save || continue
            case $REPLY_KEY in drop) return 0 ;; on) continue ;; esac
        fi
        def=$REPLY_KEY
        case $def in
        add) ui_input "$(crumb "$title" "New line")" "" "" "" v_welcome && [ -n "${REPLY// /}" ] && { L+=("$REPLY"); dirty=1; } ;;
        l*)
            i=${def#l}
            menu_reset
            menu_add edit "Change it"
            menu_add above "Add a line above it"
            menu_add del "Remove it"
            ui_menu "$(crumb "$title" "Line $((i + 1))")" "${L[i]}" || continue
            case $REPLY_KEY in
            edit) ui_input "$(crumb "$title" "Line $((i + 1))")" "" "${L[i]}" "" v_welcome && [ "$REPLY" != "${L[i]}" ] && { dirty=1; if [ -n "${REPLY// /}" ]; then L[i]=$REPLY; else L=("${L[@]:0:i}" "${L[@]:i+1}"); fi; } ;;
            above) ui_input "$(crumb "$title" "New line")" "It goes above: ${L[i]}" "" "" v_welcome && [ -n "${REPLY// /}" ] && { L=("${L[@]:0:i}" "$REPLY" "${L[@]:i}"); dirty=1; } ;;
            del) L=("${L[@]:0:i}" "${L[@]:i+1}"); dirty=1 ;;
            esac
            [ -n "${L[i]+x}" ] || def=add
            ;;
        save)
            v=$(printf '%s\n' "${L[@]}")
            if [ "$(bytes "$v")" -gt 2000 ]; then ui_msg "Not saved" "The welcome message is too long: 2000 letters at most, now $(bytes "$v"). Remove or shorten a line." err; continue; fi
            if site_save WELCOME_MESSAGE "$v"; then say_ok "The welcome message is saved (${#L[@]} $([ ${#L[@]} = 1 ] && echo line || echo lines))."; return 0; fi
            ui_msg "Not saved" "$(api_err)" err
            ;;
        esac
    done
}
scr_site_history() {
    local -a T=() WHAT=() FROM=() TO=()
    local t k o v i title
    title=$(crumb "Name and welcome message" "What was changed")
    while IFS=$'\x1f' read -r -d $'\x1e' t k o v; do T+=("$t") WHAT+=("$k") FROM+=("$o") TO+=("$v"); done < <(as_root cat "$(SITE_HISTORY)" | jq -rj '"\(.at)\u001f\(.key)\u001f\(.old)\u001f\(.new)\u001e"' 2>/dev/null)
    menu_reset
    for ((i = ${#T[@]} - 1; i >= 0; i--)); do
        one_line "${TO[i]}"; v=${R:-empty}; one_line "${FROM[i]}"
        row_ 14 "$(when "${T[i]}")" 0 "$(site_label "${WHAT[i]}"): from ${R:-empty} to $v"
        menu_add "$i" "$R"
    done
    ui_menu "$title" "Choose a change to put back what was there before it." || return 0
    i=$REPLY_KEY
    ui_confirm "Put this back?" "$(site_label "${WHAT[i]}"):"$'\n\n'"${FROM[i]:-(empty)}" yes "Put it back" "Cancel" || return 0
    if site_save "${WHAT[i]}" "${FROM[i]}"; then say_ok "$(site_label "${WHAT[i]}") is as it was before $(when "${T[i]}")."; else ui_msg "Not changed" "$(api_err)" err; fi
}

# ---- server settings (the server's environment) -----------------------------------

# The catalog in arrays: a list of settings is drawn without a process for each. set_ KEY VALUE [SET] -> R: the value
# for people (secrets hidden, a default marked as one).
cat_load() {
    [ "${#CAT_L[@]}" = 0 ] || return 0
    local k g t l h d
    CAT_KEYS=()
    while IFS='|' read -r k g t l h d; do CAT_KEYS+=("$k"); CAT_G[$k]=$g CAT_T[$k]=$t CAT_L[$k]=$l CAT_H[$k]=$h CAT_D[$k]=$d; done < <(catalog)
}
declare -A CAT_G=() CAT_T=() CAT_L=() CAT_H=() CAT_D=()
set_() { # KEY VALUE IS-SET(1|0)
    if [ "$3" = 0 ] || [ -z "$2" ]; then R="${CAT_D[$1]:-not set}"; [ "$R" = "not set" ] || R+=" (default)"; return; fi
    if [ "${CAT_T[$1]:-}" = secret ]; then R="(hidden)"; else hide_ "$2"; fi
    case ${CAT_T[$1]:-}:$R in 01:1) R=on ;; 01:0) R=off ;; esac
}
env_all() { # FILE...: every setting in them, unquoted: FILE-NUMBER \x1f KEY \x1f VALUE
    local f
    for f in "$@"; do printf '\034\n'; as_root cat "$f" 2>/dev/null; echo; done | awk '
        /^\034$/ { n++; next }
        /^OPENFSD_[A-Z0-9_]+=/ {
            i = index($0, "="); v = substr($0, i + 1)
            if (v ~ /^".*"$/ && length(v) > 1) { v = substr(v, 2, length(v) - 2); gsub(/\\"/, "\"", v); gsub(/\\\\/, "\\", v) }
            else if (v ~ /^\047.*\047$/ && length(v) > 1) v = substr(v, 2, length(v) - 2)
            printf "%d\037%s\037%s\n", n - 1, substr($0, 1, i - 1), v
        }'
}

CAT_GROUPS=("Network|Addresses and ports, peer to peer, weather, demo traffic." "Voice|Talking over the radios, and the hills that block them." "Limits|How many people, and how many logins from one address."
    "Backups|Where to, how often, and how many are kept." "Health|When the server counts as overloaded, and what it does then."
    "Performance|How positions are written to classic clients (officially unsupported)." "Storage|The database, the server's key, the log file." "Cluster|A core of several servers.")
scr_config() {
    local g l n k def=Network title="Server settings" _
    local -A NOW=()
    cat_load
    while :; do
        NOW=()
        while IFS=$'\x1f' read -r _ k l; do NOW[$k]=$l; done < <(env_all "$ENVF")
        menu_reset
        for l in "${CAT_GROUPS[@]}" "-|Set by the Network screens and the setup. Only to look at."; do
            g=${l%%|*} n=0
            for k in "${CAT_KEYS[@]}"; do [ "${CAT_G[$k]}" != "$g" ] || [ -z "${NOW[$k]:-}" ] || [ "${NOW[$k]}" = "${CAT_D[$k]}" ] || n=$((n + 1)); done
            case $g in
            -) [ $n -gt 0 ] || continue; g="Roles and groups" ;;
            Cluster) in_cluster || [ $n -gt 0 ] || continue ;;
            esac
            [ $n = 0 ] && n='' || n="$C_D$n changed$C_0"
            menu_add "${l%%|*}" "$g" "${l#*|}" "$n"
        done
        menu_add history "What was changed, and undo" "Every change of these settings, with the way back."
        ui_menu "$title" "$NOTE"'Ports, limits, backups and the like. A change restarts the server; people with the openfsd client are back within seconds. If the server does not start with it, the old setting is put back by itself.' "$def" || return
        NOTE='' def=$REPLY_KEY
        if [ "$def" = history ]; then scr_config_history; else scr_config_group "$def"; fi
    done
}
scr_config_group() { # GROUP
    local g=$1 k l lw=0 def='' name=$1 set _
    local -A NOW=()
    cat_load
    [ "$g" = - ] && name="Roles and groups"
    for k in "${CAT_KEYS[@]}"; do [ "${CAT_G[$k]}" != "$g" ] || [ "${#CAT_L[$k]}" -le $lw ] || lw=${#CAT_L[$k]}; done
    while :; do
        NOW=()
        while IFS=$'\x1f' read -r _ k l; do NOW[$k]=$l; done < <(env_all "$ENVF")
        menu_reset
        [ $((lw + 2)) -le $((W - 6 - 16)) ] || lw=$((W - 6 - 18)) # the value keeps 16 columns; the label wraps nowhere else
        for k in "${CAT_KEYS[@]}"; do
            [ "${CAT_G[$k]}" = "$g" ] || continue
            set=0; [ -z "${NOW[$k]+x}" ] || set=1
            # a second name for another setting, and what only matters in a network: seen when somebody uses it
            case $k in OPENFSD_FSD_ADDR | OPENFSD_STORE) [ $set = 1 ] || continue ;; OPENFSD_RELAY_POLICY | OPENFSD_MARGIN_NM) [ $set = 1 ] || [ "$(node_role)" != all ] || continue ;; esac
            [ "$g" != - ] || [ $set = 1 ] || continue
            set_ "$k" "${NOW[$k]:-}" $set
            [ $set = 1 ] && [ -n "${NOW[$k]}" ] || R="$C_D$R$C_0"
            row_ $((lw + 2)) "${CAT_L[$k]}" 0 "$R"
            menu_add "$k" "$R" "${CAT_H[$k]} (${k#OPENFSD_})"
        done
        l=$NOTE NOTE=''
        ui_menu "$(crumb "Server settings" "$name")" "$l" "$def" || return
        def=$REPLY_KEY
        if [ "$g" = - ]; then ui_msg "${CAT_L[$def]}" "The Network screens and the setup set this one, so that the servers of a network fit together. If you know what you are doing: sudo openfsdctl set ${def#OPENFSD_}=VALUE" warn; continue; fi
        scr_config_edit "$def"
    done
}
# cfg_ask TITLE KEY CURRENT IS-SET SAY: another value for a setting -> NEW. Status 1: it stays as it is. IS-SET 2: it is not
# the same on every server, so every answer is a change.
cfg_ask() {
    local title=$1 k=$2 cur=$3 set=$4 say=$5 t=${CAT_T[$2]} def=${CAT_D[$2]} o
    local -a opts=()
    CFG_KEY=$k
    case $t in
    onoff | 01 | enum:*)
        menu_reset
        case $t in onoff) opts=(on off) ;; 01) opts=(1 0) ;; *) IFS=, read -ra opts <<<"${t#enum:}" ;; esac
        for o in "${opts[@]}"; do set_ "$k" "$o" 1; menu_add "$o" "$R" "" "$C_D$([ "$o" != "$def" ] || echo default)$C_0"; done
        [ $set = 1 ] && [ -n "$cur" ] || cur=$def
        ui_menu "$title" "${CAT_H[$k]}$say" "$cur" || return 1
        NEW=$REPLY_KEY
        [ "$NEW" != "$cur" ] || [ "$set" = 2 ] || return 1
        ;;
    *)
        ui_input "$title" "${CAT_H[$k]}"$'\n'"Default: ${def:-not set}. Leave it empty for the default.$say" "$cur" "$([ "$t" = secret ] && echo secret)" v_cfg || return 1
        NEW=$REPLY
        [ "$NEW" != "$cur" ] || [ "$set" = 2 ] || return 1
        ;;
    esac
    return 0
}
scr_config_edit() { # KEY
    local k=$1 t cur title set=1 new say
    cat_load
    t=${CAT_T[$k]}
    title=$(crumb "Server settings" "${CAT_L[$k]}")
    cur=$(env_get "$k") || set=0
    say=" Enter saves it and restarts the server$(online_look && [ "$ON_ALL" -gt "$ON_DEMO" ] && echo " ($((ON_ALL - ON_DEMO)) people online; with the openfsd client they are back within seconds)")."
    cfg_ask "$title" "$k" "$cur" $set "$say" || return
    new=$NEW
    set_ "$k" "$new" 1
    say="${CAT_L[$k]} is now $R."
    [ "$t" != secret ] || [ -z "$new" ] || say="${CAT_L[$k]}: the new value is saved."
    case $k in OPENFSD_V2_LISTEN | OPENFSD_HTTP_ADDR) say+=" If this machine has a firewall: sudo openfsdctl firewall opens the port there. Your router or hoster may need to know too." ;;
    OPENFSD_V2_PUBLIC_HOST) say+=" The join link has changed with it: give people the new one." ;; esac
    local -a how=(cmd_set "$k=$new")
    [ -n "$new" ] || how=(cmd_unset "$k")
    case $k in OPENFSD_VOICE | OPENFSD_TERRAIN) SAY=$say say=terrain_said how=(terrain_with "${how[@]}") ;; esac
    scr_do "Change: ${CAT_L[$k]}" "$say" "${how[@]}"
}
# the validator for the setting being edited (CFG_KEY)
v_cfg() { local w; w=$(validate "$CFG_KEY" "$1") || { echo "Expected: $w"; return 1; }; }

# hist_load: every change of the settings, newest first. Each file in the history is what was there before a change, so a
# change is the difference to the next file. HI_AT time, HI_FILE the file, HI_N how many, and for each change
# HI_K[i.n] key, HI_OLD[i.n] and HI_NEW[i.n] values ($'\x1d' in front: it was not set).
hist_load() {
    local -a files=()
    local f i k v n c=-1 s
    local -A V=() KEYS=()
    HI_AT=() HI_FILE=() HI_N=() HI_K=() HI_OLD=() HI_NEW=()
    mapfile -t files < <(as_root sh -c "ls -1 '$ETC/history'/openfsd.env.* 2>/dev/null" | sort)
    [ ${#files[@]} -gt 0 ] || return 0
    while IFS=$'\x1f' read -r i k v; do V[$i.$k]=$v KEYS[$k]=1; done < <(env_all "${files[@]}" "$ENVF")
    for ((i = ${#files[@]} - 1; i >= 0; i--)); do
        n=0 f=${files[i]##*/openfsd.env.}
        for k in "${!KEYS[@]}"; do
            [ "${V[$i.$k]-$'\x1d'}" != "${V[$((i + 1)).$k]-$'\x1d'}" ] || continue
            [ $n -gt 0 ] || c=$((c + 1))
            HI_K[$c.$n]=$k HI_OLD[$c.$n]=${V[$i.$k]-$'\x1d'} HI_NEW[$c.$n]=${V[$((i + 1)).$k]-$'\x1d'}
            n=$((n + 1))
        done
        [ $n -gt 0 ] || continue # refused by the server and put back
        s=${f%%.*}
        HI_FILE[c]=${files[i]} HI_N[c]=$n
        HI_AT[c]=$(epoch "${s:0:4}-${s:4:2}-${s:6:2} ${s:9:2}:${s:11:2}:${s:13:2}")
    done
}
declare -A HI_K=() HI_OLD=() HI_NEW=()
hist_words() { # KEY OLD NEW -> R
    local o
    if [ "${2:0:1}" = $'\x1d' ]; then set_ "$1" "" 0; else set_ "$1" "$2" 1; fi
    o=$R
    if [ "${3:0:1}" = $'\x1d' ]; then set_ "$1" "" 0; else set_ "$1" "$3" 1; fi
    if [ "$o" = "$R" ]; then R="${CAT_L[$1]:-$1}: another value, $R"; else R="${CAT_L[$1]:-$1}: from $o to $R"; fi
}
scr_config_history() {
    local c n t def='' title k v later
    local -a pairs keys
    title=$(crumb "Server settings" "What was changed")
    cat_load
    while :; do
        busy "Looking through the changes$G_ELL"
        hist_load
        [ ${#HI_N[@]} -gt 0 ] || { ui_msg "$title" "Nothing has been changed yet."; return; }
        menu_reset
        for c in "${!HI_N[@]}"; do
            hist_words "${HI_K[$c.0]}" "${HI_OLD[$c.0]}" "${HI_NEW[$c.0]}"
            [ "${HI_N[c]}" = 1 ] || R+=", and $((HI_N[c] - 1)) more"
            row_ 14 "$(when "${HI_AT[c]}")" 0 "$R"
            menu_add "${HI_FILE[c]}" "$R"
        done
        ui_menu "$title" "$NOTE"'Newest first. Choose a change to see all of it, or to undo it.' "$def" || return
        NOTE='' def=$REPLY_KEY
        for c in "${!HI_N[@]}"; do [ "${HI_FILE[c]}" != "$def" ] || break; done
        t='' pairs=() keys=() later=''
        for ((n = 0; n < HI_N[c]; n++)); do
            k=${HI_K[$c.$n]}
            hist_words "$k" "${HI_OLD[$c.$n]}" "${HI_NEW[$c.$n]}"
            t+="$R"$'\n'
            if [ "${HI_OLD[$c.$n]:0:1}" = $'\x1d' ]; then keys+=("$k"); else pairs+=("$k=${HI_OLD[$c.$n]}"); fi
            v=$(env_get "$k") || v=$'\x1d'
            [ "$v" = "${HI_NEW[$c.$n]}" ] || later=1
        done
        menu_reset
        if hist_managed 0 "$c"; then # only the Network screens know what else belongs to it
            t+=$'\n'"This, or a change after it, was made for the network (roles, groups). Such changes are undone in Network, not here."
        else
            menu_add undo "Undo this change" "Only what is shown here; what was changed after it stays.$([ -z "$later" ] || echo " It was changed again since then; that is undone with it.")"
            [ "$c" = 0 ] || menu_add all "Put everything back as it was before $(when "${HI_AT[c]}")" "This change and the $c after it are undone."
        fi
        menu_add back "Back"
        ui_menu "$(crumb "$title" "$(when "${HI_AT[c]}")")" "$t" || continue
        case $REPLY_KEY in
        undo) scr_do "Undo the change" "Undone. The server runs with the setting it had before." sh_undo "${#keys[@]}" "${keys[@]}" "${pairs[@]}" ;;
        all) scr_do "Put the settings back" "The settings are as they were before $(when "${HI_AT[c]}"). What was there until now is in this list too." sh_restore_env "$def" ;;
        esac
    done
}
hist_managed() { # FROM TO: did one of these changes touch what the Network screens look after?
    local c n
    for ((c = $1; c <= $2; c++)); do for ((n = 0; n < HI_N[c]; n++)); do [ "${CAT_G[${HI_K[$c.$n]}]:-}" != - ] || [ "${HI_K[$c.$n]}" = OPENFSD_UPDATE_NOTICE ] || return 0; done; done
    return 1
}
sh_undo() { # HOW-MANY KEY... KEY=VALUE...: the first ones are unset
    local n=$1 kv
    shift
    cluster_let_go || return 1
    cfg_begin || return 1
    for kv in "$@"; do if [ "$n" -gt 0 ]; then cfg_unset "$kv"; else cfg_set "${kv%%=*}" "${kv#*=}"; fi || { cfg_unwritten; return 1; }; n=$((n - 1)); done
    cluster_step_down
    cfg_commit
}
sh_restore_env() { cluster_let_go && cfg_begin "$1" || return 1; root_fn put_file "$1" "$ENVF" || { cfg_unwritten; return 1; }; cluster_step_down; cfg_commit; }

# ---- backups ---------------------------------------------------------------------------

free_mb() { df -Pm "$DATA" 2>/dev/null | awk 'NR==2{print $4}'; }
mb_() { if [ "$1" -lt 1024 ]; then R="$1 MB"; else R="$(($1 / 1024)).$(($1 % 1024 * 10 / 1024)) GB"; fi; } # MB -> R
dur_s() { # 90s, 30m, 6h, 1d -> seconds; 0: off
    case $1 in off | 0 | "") echo 0 ;; *s) echo "${1%s}" ;; *m) echo $((${1%m} * 60)) ;; *h) echo $((${1%h} * 3600)) ;; *d) echo $((${1%d} * 86400)) ;; *) echo "$1" ;; esac
}
# backup_age: BK_AT the newest backup (empty: none), BK_DUE=1 when it is older than it should be, BK_WHY in words
backup_age() {
    local every t
    BK_DUE=0 BK_WHY='' BK_AT=''
    db_sqlite_path >/dev/null || return 0
    case $(node_role) in edge | relay) return 0 ;; esac
    IFS=$'\t' read -r BK_AT _ < <(backup_list)
    every=$(dur_s "$(env_or OPENFSD_BACKUP_INTERVAL 6h)")
    if [ -z "$BK_AT" ]; then BK_DUE=1 BK_WHY="There is no backup yet"; return 0; fi
    t=$(($(now) - BK_AT))
    if [ "$every" = 0 ]; then every=604800; fi # by hand only: once a week is not too much
    [ $t -le $((every * 2 + 600)) ] || BK_DUE=1 BK_WHY="The newest backup is $(span $t) old"
}
scr_backups() {
    local t s f w wn def=now free head every keep
    at_core Backups || return 0
    db_sqlite_path >/dev/null || { ui_msg "Backups" "This server's database is PostgreSQL: back it up with its own tools (pg_dump)." warn; return 0; }
    while :; do
        every=$(env_or OPENFSD_BACKUP_INTERVAL 6h) keep=$(env_or OPENFSD_BACKUP_KEEP 12)
        backup_age
        menu_reset
        menu_add now "Back up now"
        menu_add plan "How often, and how many are kept" "Restarts the server when you change it." "$C_D$([ "$(dur_s "$every")" = 0 ] && echo "only by hand" || echo "every $every, $keep kept")$C_0"
        wn=$((W - 6 - 14 - 10 - 9))
        row_ 13 "MADE" 9 "" $((wn - 1)) "KIND" 0 SIZE; head=$R
        M_FIT="return" # the columns are made for this width
        [ -z "$BK_AT" ] || menu_sep "   $head"
        while IFS=$'\t' read -r t s f w; do
            size_ "$s"; s=$R
            row_ 13 "$(when "$t")" 9 "$C_D$(span $(($(now) - t)))$C_0" $((wn - 1)) "$w" 0 "$s"
            menu_add "f:$f" "$R"
        done < <(backup_list)
        free=$(free_mb); mb_ "${free:-0}"
        t="Copies of the accounts, passwords, flight plans, the server's name and welcome message. $R are free on the disk. Keep a copy on another computer too."
        [ $BK_DUE = 0 ] || t="$C_WARN$G_WARN $BK_WHY.$C_0"$'\n'"$t"
        t=$NOTE$t NOTE=''
        ui_menu "Backups" "$t" "$def" || return
        def=$REPLY_KEY
        case $def in
        now) scr_do "Back up now" said_backup cmd_backup ;;
        plan) scr_config_group Backups ;;
        f:*) scr_backup "${def#f:}" || true ;;
        esac
    done
}
said_backup() { local f; f=$(sed -n 's/.* backup: //p' "$RUN_LOG" | tail -n1); size_ "$(as_root stat -c %s "$f" 2>/dev/null || echo 0)"; echo "Saved as $(basename "$f") ($R). It is on this machine; choose it to copy it to your computer."; }
scr_backup() { # FILE
    local f=$1 t s p w title made n
    while IFS=$'\t' read -r t s p w; do [ "$p" != "$f" ] || break; done < <(backup_list)
    [ "$p" = "$f" ] || return 0
    made=$(when "$t"); size_ "$s"
    title=$(crumb Backups "$made")
    menu_reset
    menu_add restore "Go back to this backup$G_ELL" "Asks first."
    menu_add computer "Copy it to your computer" "Shows the command for it."
    menu_add folder "Copy it to a folder on this machine" "A USB disk, or a network drive."
    menu_add delete "Delete it"
    ui_menu "$title" "From $made ($(span $(($(now) - t))) ago), $w, $R."$'\n'"$C_D$f$C_0" || return 0
    case $REPLY_KEY in
    restore)
        in_cluster && { ui_msg "$title" "This server is a member of a group: its data comes back by making a new group from the backup (docs/runbook.md)." warn; return 0; }
        n='' && online_look && [ "$ON_ALL" -gt "$ON_DEMO" ] && n=" $((ON_ALL - ON_DEMO)) people are online and are disconnected."
        ui_confirm "Go back to $made?" "Everything that changed since then is lost: accounts that were created, new passwords and ratings, flight plans, the server's name and welcome message.$n"$'\n\n'"The data as it is now is kept as a backup first, and if the server does not run with the old data, it is put back by itself." no "Go back to $made" "Cancel" || return 0
        scr_do "Go back to $made" "The server runs with the data of $made. The data from before is in Backups, as \"before a restore\"." cmd_restore "$f"
        ;;
    computer) backup_to_computer "$f" ;;
    folder)
        ui_input "$title" "The folder it goes to. It has to be there already." "" "" v_dir || return 0
        s=${REPLY%/}/$(basename "$f")
        backup_place "$s" || { ui_msg "Not copied" "${BK_NOT^}." err; return 0; }
        if as_root test -e "$s" && ! ui_confirm "Replace it?" "There is a file $s already." no "Replace it" "Cancel"; then return 0; fi
        scr_do "Copy the backup" "It is there: $s" root_fn backup_copy "$f" "$s"
        ;;
    delete)
        ui_confirm "Delete the backup of $made?" "$(basename "$f"), $w. It cannot be brought back." no "Delete" "Keep" || return 0
        if as_root rm -f "$f" "$f-wal" "$f-shm"; then say_ok "The backup of $made is deleted."; else ui_msg "Not deleted" "The file could not be removed: $f" err; fi
        ;;
    esac
}
# (root) backup_copy FILE TO [OWNER]: a copy that is whole, in one file (db_copy), and only then has that name
backup_copy() {
    if (umask 077; db_copy "$1" "$2.new.$$") && { [ -z "${3:-}" ] || chown "$3" "$2.new.$$"; } && mv -f "$2.new.$$" "$2"; then return 0; fi
    rm -f "$2.new.$$" "$2.new.$$.tmp"
    return 1
}
v_dir() { case $1 in /*) as_root test -d "$1" || { echo "There is no folder $1."; return 1; } ;; *) echo "The whole path of a folder, such as /mnt/usb."; return 1 ;; esac; }
backup_to_computer() { # FILE: a command to run over there. Only root can read our folder, so somebody else gets a copy at home
    local f=$1 u=${SUDO_USER:-root} home host key t made=0
    host=$(env_or OPENFSD_V2_PUBLIC_HOST "$(primary_ip)")
    key=$(v2_key_path)
    if [ "$u" != root ]; then
        home=$(getent passwd "$u" 2>/dev/null | cut -d: -f6)
        [ -d "${home:-/nonexistent}" ] || { u=root home=''; }
    fi
    if [ "$u" != root ]; then
        ui_confirm "Copy it to your computer" "Only root can read the backups. A copy goes to $home, for $u alone, and you fetch it from there." yes "Make the copy" "Cancel" || return 0
        root_fn backup_copy "$f" "$home/$(basename "$f")" "$u" || { ui_msg "Not copied" "$home could not be written to." err; return 0; }
        f=$home/$(basename "$f") made=1
    elif as_root test -s "$f-wal"; then # its last changes are in a file of their own: one command fetches one file
        t=$DATA/backups/whole-$(basename "$f").db
        root_fn backup_copy "$f" "$t" || { ui_msg "Not copied" "There is no room for a copy in $DATA/backups." err; return 0; }
        f=$t made=1
    fi
    ui_msg "Copy it to your computer" "Run this on your computer, in a terminal (Windows, macOS and Linux have scp):"$'\n\n'"scp $u@$host:$f ."$'\n\n'"It holds everybody's password (scrambled) and email address, so keep it safe.$([ $made = 0 ] || echo " Then delete the copy here: rm $f")"$'\n\n'"For a whole new machine you also need the server's key, or the join link changes: $key" ok keep
}

# ---- logs ---------------------------------------------------------------------------------

# LOG_ONLY=1: warnings and errors. Times are this machine's; the server's own stamp (UTC) and the program's name go, so
# that the message is what is seen.
# The server says the first administrator's password once, in its log. The screens show logs to whoever looks on, and
# "p" prints them to be passed on, so there it is hidden; "openfsdctl logs" has it, for root.
log_hide() { sed 's/\(created administrator: CID [0-9]*, password \)[^ ]*/\1(hidden)/'; }
scr_logs_build() {
    local f n=2000 k
    f=$(env_or OPENFSD_LOG_FILE "")
    [ "${LOG_ONLY:-0}" = 0 ] || n=20000
    [ -z "${LOG_NODE:-}" ] || logs_fetch
    mapfile -t VIEW_LINES < <(
        { if [ -n "${LOG_NODE:-}" ]; then cat "$RUN/logs.$LOG_NODE" 2>/dev/null; elif [ -n "$f" ]; then as_root tail -n $n "$f" 2>&1; else as_root journalctl -u openfsd --no-pager -o short --no-hostname -n $n 2>&1; fi; } | log_hide | awk -v only="${LOG_ONLY:-0}" \
            -v red="$C_ERR" -v yel="$C_WARN" -v dim="$C_D" -v off="$C_0" -v max=600 '
            /^-- / { next }
            {
                day = ""; t = ""
                if ($0 ~ /^[A-Z][a-z][a-z] [ 0-9][0-9] [0-9:]+ /) { day = ($2 + 0) " " $1; t = $3; $0 = substr($0, 17); sub(/^[^ ]+: /, "") }
                if ($0 ~ /^[0-9]+-[0-9]+-[0-9]+T[0-9:]+[+-][0-9:]+ [^ ]+ [^ ]+: /) { day = substr($0, 1, 10); t = substr($0, 12, 8); sub(/^[^ ]+ [^ ]+ [^ ]+: /, "") }
                if ($0 ~ /^[0-9]+-[0-9]+-[0-9]+T[0-9:]+Z +/) { if (t == "") { day = substr($0, 1, 10) " (UTC)"; t = substr($0, 12, 8) } sub(/^[^ ]+ +/, "") }
                if (only && $0 ~ /v2 join link:|created administrator:/) next # warnings only so that nobody misses them
                lev = $1; c = ""
                if (lev == "ERROR") c = red; else if (lev == "WARN") c = yel; else if (only) next
                if (lev == "INFO" || c != "") { sub(/^[A-Z]+ +/, ""); s = dim t off " " c (c == "" ? "" : lev " ") $0 off } else s = dim t " " $0 off
                if (day != "" && day != last) { a[++n] = ""; a[++n] = "-- " day " --"; last = day }
                a[++n] = s
            }
            END { for (i = (n > max ? n - max + 1 : 1); i <= n; i++) if (i > 1 || a[i] != "") print a[i] }')
    [ ${#VIEW_LINES[@]} -gt 0 ] || VIEW_LINES=("$([ "${LOG_ONLY:-0}" = 1 ] && echo "No warnings and no errors." || echo "Nothing yet.")")
    if [ -n "${LOG_NODE:-}" ]; then
        k=$(cat "$RUN/logs.$LOG_NODE.why" 2>/dev/null)
        VIEW_LINES=("${k:+$C_WARN$k What it said last:$C_0}" "${VIEW_LINES[@]}")
        [ -n "$k" ] || VIEW_LINES=("${VIEW_LINES[@]:1}")
        return
    fi
    VIEW_LINES=("${C_D}The newest lines. All of them: sudo openfsdctl logs -n 100000$C_0" "${VIEW_LINES[@]}")
}
# shellcheck disable=SC2034 # title, VIEW_HINT: ui_view's
logs_key() { # e: everything, or warnings and errors only
    [ "$1" = e ] || return 1
    LOG_ONLY=$((1 - ${LOG_ONLY:-0}))
    logs_title
    title=$R
    scr_logs_build
}
logs_title() {
    local t=${LOG_NODE:+$(crumb Network "$LOG_NODE" "")}Logs
    if [ "${LOG_ONLY:-0}" = 1 ]; then R=$(crumb "$t" "warnings and errors") VIEW_HINT="e everything"; else R=$t VIEW_HINT="e errors only"; fi
}
scr_logs() { # [errors]
    LOG_ONLY=0
    [ "${1:-}" != errors ] || LOG_ONLY=1
    busy "Reading the logs$G_ELL"
    scr_logs_build
    logs_title
    VIEW_KEYFN=logs_key
    ui_view "$R" scr_logs_build 3 end
    VIEW_KEYFN='' VIEW_HINT=''
}

# ---- join link and ports ---------------------------------------------------------------------

scr_share() {
    local link web p old
    need_server "Join link" || return 0
    busy "Looking up the link$G_ELL"
    link=$(join_link)
    web=$(web_addr)
    old=$(fsd_public_ports | paste -sd, -)
    VIEW_LINES=("${C_B}Join link$C_0" "${link:-The server has none: its client port is off (Server settings, Network).}" "")
    VIEW_LINES+=("Pilots and controllers paste it into the openfsd client.${web:+ Or they open the website and click \"Join this network\".} Everybody also needs an account (Users)." "")
    if [ -n "$web" ]; then VIEW_LINES+=("${C_B}Website$C_0" "$web" ""); else VIEW_LINES+=("${C_B}Website$C_0" "Only this machine can open it (Server settings, Network, Website address and port)." ""); fi
    VIEW_LINES+=("${C_B}Ports that have to be open$C_0, in this machine's firewall and in your router or at your hoster:")
    for p in $(fw_ports); do
        case $p in
        */udp) VIEW_LINES+=("  ${p%/*} UDP   the openfsd client") ;;
        *) if [[ ,$old, == *,"${p%/*}",* ]]; then VIEW_LINES+=("  ${p%/*} TCP   classic clients (officially unsupported, unencrypted)"); else VIEW_LINES+=("  ${p%/*} TCP   the website"); fi ;;
        esac
    done
    [ -z "$old" ] || VIEW_LINES+=("" "Port $old for classic clients is officially unsupported and may go away in any release. Move people to the openfsd client, then close it: Home shows how many still use it.")
    ui_view "Join link"
}

# ---- network (fleet) -----------------------------------------------------------------

v_ssh() { [[ $1 =~ ^([A-Za-z0-9_][A-Za-z0-9_.-]*@)?(\[[0-9A-Fa-f:]+\]|[A-Za-z0-9][A-Za-z0-9._-]*)(:[0-9]{1,5})?$ ]] || { echo "USER@HOST or USER@HOST:PORT, such as root@203.0.113.5"; return 1; }; }
v_caddr() { is_listen "$1" && is_ip4 "${1%:*}" || { echo "a numeric address and port, such as 10.0.0.5:$CLUSTER_PORT"; return 1; }; }

# ---- the network -------------------------------------------------------------------------
#
# The servers are asked beside the screen: it is drawn with what they said last, and each line changes when its server
# answers. One that is off never holds up a key.

# net_poll [NAME...]: one tick of that. Status 1: nothing new to draw.
net_poll() {
    if [ "${ASK_OPEN:-0}" -gt 0 ]; then
        fleet_heard && return 0
        [ "$ASK_OPEN" = 0 ] || return 1
    else fleet_ask "$@"; fi
    return 0
}
net_tick() { M_REFRESH=${1}_fill M_FIT=${1}_fit; if [ "${ASK_OPEN:-0}" -gt 0 ]; then M_TICK=0.2; else M_TICK=10; fi; } # after the items are built
# ui_wait TEXT CMD...: runs CMD beside the screen, with its output in $RUN/wait. Status 130: the user gave up.
ui_wait() {
    local text=$1 pid i=0 t0=$SECONDS t
    shift
    run_dir
    ("$@") >"$RUN/wait" 2>"$RUN/wait.err" </dev/null &
    pid=$!
    while kill -0 $pid 2>/dev/null; do
        t=$((SECONDS - t0)) i=$((i + 1))
        UI_BODY=("" "  $C_ACC${G_SPIN[i % ${#G_SPIN[@]}]}$C_0 $text$G_ELL  $C_D$([ $t -lt 3 ] || echo "$t s")$C_0") UI_HINT="esc give up"
        ui_draw
        if ui_key 0.12 && [ "$KEY" = esc ]; then
            kill $pid 2>/dev/null
            return 130
        fi
    done
    wait $pid
}
# net_do TITLE CMD...: a change of the network, and how it ended: ROLL_SAID, or what failed and how things are now.
net_do() {
    local title=$1 said
    shift
    run_dir new # nothing in it from the operation before
    S_SAID='' ROLL_SAID=''
    if S_QUIET=1 "$@"; then ui_msg "$title" "${ROLL_SAID:-Done.}" ok; return 0; fi
    if [ -n "$ROLL_SAID" ]; then ui_msg "$title" "$ROLL_SAID" warn; return 0; fi # done, but for those that do not answer
    said=${S_SAID:-$(tail -n 1 "$RUN_LOG" | cut -d' ' -f2-)}
    [ ! -s "$RUN/now" ] || said+=$'\n\n'$(cat "$RUN/now")
    while :; do
        menu_reset
        menu_add ok "Back"
        menu_add log "Show what it did, line by line"
        ui_menu "$C_ERR$G_NO $title: this did not work$C_0" "$said" ok || return 1
        [ "$REPLY_KEY" = log ] || return 1
        mapfile -t VIEW_LINES < <(tail -n 400 "$RUN_LOG")
        VIEW_LINES+=("" "All of it: $RUN_LOG")
        ui_view "What it did" "" "" end
    done
}
# The newest list first: a change to an old one would be lost. Two that are different: the user says which one counts.
net_newest() { # TITLE
    fleet_newest && return 0
    scr_sync_clash "$1"
}
scr_sync_clash() { # TITLE
    local a=${SYNC_CLASH[0]} b=${SYNC_CLASH[1]}
    busy "Comparing the two lists$G_ELL"
    local text
    text="$([ "$a" = here ] && echo "This machine" || echo "$a") and $b have different lists of the servers: two people changed it at the same time."$'\n\n'"$(fleet_differences "$a" "$b" | head -n 8)"
    menu_reset
    menu_add "$a" "Use the list of $([ "$a" = here ] && echo "this machine" || echo "$a")"
    menu_add "$b" "Use the list of $b"
    menu_add '' "Decide later"
    ui_menu "$1" "$text"$'\n\n'"Which one is right? It is copied to every server." "" && [ -n "$REPLY_KEY" ] || return 1
    net_do "Sync the servers" fleet_sync "$REPLY_KEY"
}

role_words() { # NAME: its part, in a word or two
    local role crole
    role=$(fleet_field "$1" 3) crole=$(fleet_field "$1" 8)
    case $role in
    all | core)
        if [ "$crole" = spare ]; then role="spare"; else role="core"; fi
        [ -z "$(fleet_field "$1" 7)" ] || [ "$(fleet_fact "$1" cluster_leader)" != "$(fleet_field "$1" 7)" ] || [ "$(fleet_fact "$1" unreachable)" = 1 ] || role+=", leads"
        ;;
    esac
    printf '%s' "$role"
}
role_about() { # edge|relay|voter|witness|spare|core|all: what it is for
    case $1 in
    edge) echo "Takes clients, for more room or closer to people. Accounts and logins stay on the core." ;;
    relay) echo "Passes traffic on between regions that are far apart. It takes no clients." ;;
    voter) echo "Another full server of the core: it has all the accounts, takes clients, and takes over when another one fails." ;;
    witness) echo "Only votes on which core server leads. It takes no clients, and a very small machine is enough." ;;
    spare) echo "Has all the accounts, and takes the place of a core server that stays off." ;;
    core) echo "Has the accounts and logins of the network. It takes no clients itself." ;;
    all) echo "Has the accounts and logins of the network, and takes clients." ;;
    esac
}
net_items() {
    local n wn=8 t d v newest='' dot count clients='' off=''
    count=$(fleet_count)
    for n in $(fleet_names); do
        [ ${#n} -le $wn ] || wn=${#n}
        v=$(fleet_fact "$n" version)
        [ -z "$v" ] || { [ -n "$newest" ] && ver_lt "$v" "$newest"; } || newest=$v
    done
    [ $wn -le 20 ] || wn=20
    [ "${W:-80}" -ge 66 ] || [ $wn -le 14 ] || wn=14
    menu_reset
    if [ "${W:-80}" -lt 54 ]; then row_ $((wn + 2)) SERVER 0 STATUS; else row_ $((wn + 2)) SERVER 13 ROLE 9 CLIENTS 0 STATUS; fi
    M_HEADER=$R
    for n in $(fleet_names); do
        fleet_state "$n"
        case $NS_KIND in ok) dot=$C_OK ;; warn) dot=$C_WARN ;; err) dot=$C_ERR off+=", $n" ;; *) dot=$C_D ;; esac
        [ -z "${NS_CLIENTS//[0-9]/}" ] && [ -n "$NS_CLIENTS" ] && [ -z "$(fleet_fact "$n" old)" ] && clients=$((${clients:-0} + NS_CLIENTS))
        v=$(fleet_fact "$n" version)
        d=''
        [ -z "$NS_WHY" ] || d="${NS_WHY%.}. "
        if [ "$(fleet_fact "$n" unreachable)" = 1 ]; then d+=$([ -n "$(fleet_fact "$n" fix)" ] && echo "Enter shows what to do." || echo "Enter: ask it again, change its address, or take it out."); else d+="$(fleet_field "$n" 2)$([ -z "$(fleet_field "$n" 6)" ] || echo ", region $(fleet_field "$n" 6)"). $(role_about "$(case $(fleet_field "$n" 8) in witness | spare) fleet_field "$n" 8 ;; *) fleet_field "$n" 3 ;; esac)")"; fi
        if [ "${W:-80}" -lt 54 ]; then row_ $((wn + 2)) "$n" 0 "$dot$G_DOT $NS_WORD$C_0"
        else row_ $((wn + 2)) "$n" 13 "$(role_words "$n")" 9 "${NS_CLIENTS:--}" 0 "$dot$G_DOT $NS_WORD$C_0"; fi
        if [ -z "$v" ] || [ "$v" = "$newest" ]; then v=''; else d="openfsd $v, others run $newest. $d"; fi
        [ "${W:-80}" -ge 70 ] || v=''
        menu_add "n:$n" "$R" "$d" "${v:+$C_WARN$v$C_0}"
    done
    t="$count server$([ "$count" = 1 ] || echo s)"
    [ -z "$clients" ] || t+=", $clients client$([ "$clients" = 1 ] || echo s) online"
    [ -z "$newest" ] || t+=", openfsd $newest"
    [ -z "$off" ] || t+=". Not well: ${off#, }"
    if [ "$count" -lt 2 ]; then M_INTRO="This server works alone so far. More servers give more room, or a network that goes on when a machine fails."
    else
        if [ "${ASK_OPEN:-0}" = 0 ]; then # while some have not answered: what was found the last time
            NET_WRONG=''
            [ -z "$(fleet_clashes)" ] || NET_WRONG="Two servers have the same edge number: the core lets only one of them in. "
            fleet_same_list || NET_WRONG+="The servers do not all have the newest list. "
            [ -z "$(fleet_ghosts)" ] || NET_WRONG+="The core counts a server that is not in the list. "
        fi
        M_INTRO="$t.${NET_WRONG:+ $C_WARN${NET_WRONG}Choose \"Sync the servers\".$C_0}"
    fi
    for n in $(fleet_names); do
        [ "$(fleet_fact "$n" cluster_cut)" != 1 ] || M_INTRO+=" ${C_WARN}Making the core redundant was cut short$([ "$count" -lt 2 ] || echo " on $n"): \"Make the core redundant\"$([ "$count" -lt 2 ] || echo " there") finishes it, or goes back.$C_0"
    done
    menu_sep ""
    menu_add add "Add a server" "An edge or a relay$(fleet_has_cluster && echo ", or another member of the core"). openfsd is installed there over SSH; it takes about ten seconds."
    fleet_has_cluster || menu_add group "Make the core redundant" "The accounts and logins on three servers in place of one, so that any of them can fail. It takes two more machines."
    [ "$count" -gt 1 ] || return 0
    menu_add update "Update every server" "One at a time, each healthy before the next."
    menu_add restart "Restart every server" "One at a time, each healthy before the next."
    menu_add setall "Change a setting everywhere" "Limits, peer to peer, weather and so on, with the same value on every server."
    menu_add sync "Sync the servers" "The newest list for all of them, and what each missed while it was off." "${NET_WRONG:+${C_WARN}needed$C_0}"
}
net_fit() { net_items; net_tick net; }
net_fill() { net_poll || return 0; net_fit; }
# While a core of one or two servers restarts there is nobody to log in with. NAME: only when it is part of the core.
net_logins() { # [NAME]
    local n
    [ -z "${1:-}" ] || case $(fleet_field "$1" 3):$(fleet_field "$1" 8) in all:spare | core:spare | edge:* | relay:*) return ;; esac
    n=$(fleet_nodes | awk -F'\t' '($3=="all" || $3=="core" || $3=="witness") && $8!="spare"' | grep -c .)
    case $n in
    1) printf ' Nobody can log in for the seconds that %s restarts.' "$(fleet_cores | head -n 1)" ;;
    2) printf ' The core has only two servers: nobody can log in for the seconds that %s restarts.' "${1:-each of them}" ;;
    esac
}
net_online() { # what a change to several servers means for the people online, as a sentence
    local n c sum=0
    for n in $(fleet_names); do c=$(fleet_fact "$n" fsd_clients); [ -n "${c//[0-9]/}" ] || sum=$((sum + ${c:-0})); done
    [ $sum = 0 ] || printf ' %s client%s online: those on a server that restarts are back within seconds, on it or on another one.' "$sum" "$([ $sum = 1 ] && echo " is" || echo "s are")"
}
scr_network() {
    local def=''
    run_dir
    fleet_ensure_self
    fleet_recall
    while :; do
        [ "${ASK_OPEN:-0}" -gt 0 ] || fleet_ask
        fleet_heard
        net_fit
        [ -z "${NET_TOP:-}" ] || M_TOP=1
        ui_menu "Network" "" "$def" || return
        def=$REPLY_KEY
        NET_WRONG='' # it may be put right by what follows; the next answers say
        case $def in
        n:*) scr_node "${def#n:}" ;;
        add) scr_add_server ;;
        group) scr_make_group ;;
        update) net_newest "Update every server" && scr_fleet_update ;;
        restart)
            net_newest "Restart every server" && ui_confirm "Restart every server?" "One at a time, each healthy before the next: $(fleet_rolling_order | paste -sd, - | sed 's/,/, /g').$(net_online)$(net_logins)" no "Restart them" "Cancel" && net_do "Restart every server" fleet_restart
            ;;
        setall) net_newest "Change a setting everywhere" && scr_set_all ;;
        sync)
            fleet_sync_ask
            ;;
        esac
        ASK_OPEN=${#ASK_PID[@]}
    done
}
fleet_sync_ask() {
    fleet_newest || { scr_sync_clash "Sync the servers"; return; }
    net_do "Sync the servers" fleet_sync
}

# ---- one server ----

node_items() { # NAME
    local n=$1 t v prev newer='' role
    role=$(fleet_field "$n" 3)
    fleet_state "$n"
    menu_reset
    if [ "$(fleet_fact "$n" unreachable)" = 1 ]; then
        t="$C_ERR$G_DOT$C_0 $NS_WHY"
        v=$(fleet_fact "$n" seen)
        [ -z "$v" ] || t+=" It last answered $(when "$v")$([ -z "$(fleet_fact "$n" version)" ] || echo ", with openfsd $(fleet_fact "$n" version)")."
        [ -z "$(fleet_fact "$n" fix)" ] || menu_add fix "What to do about it" "The commands for it, to copy."
        menu_add again "Ask it again"
        menu_add edit "Address, name, region" "When it has another address now."
        [ "$(fleet_count)" -lt 2 ] || menu_add remove "Take it out of the network" "It cannot be stopped from here while it does not answer."
        M_INTRO=$t
        return
    fi
    case $NS_KIND in ok) t="$C_OK$G_DOT$C_0 Healthy" ;; warn) t="$C_WARN$G_DOT$C_0 ${NS_WORD^}" ;; err) t="$C_ERR$G_DOT$C_0 ${NS_WORD^}" ;; *) t="$C_D$G_DOT$C_0 Asking it$G_ELL Last known" ;; esac
    t=${t%.}
    [ -z "$NS_CLIENTS" ] || t+=", $NS_CLIENTS client$([ "$NS_CLIENTS" = 1 ] || echo s)"
    v=$(fleet_fact "$n" version)
    [ -z "$v" ] || t+=", openfsd $v"
    v=$(role_words "$n")
    M_INTRO="$t. ${v^}. $(role_about "$(case $(fleet_field "$n" 8) in witness | spare) fleet_field "$n" 8 ;; *) echo "$role" ;; esac)")"
    v=$(fleet_fact "$n" version)
    menu_add facts "Details"
    menu_add logs "Logs" "What the server says."
    [ "$(fleet_fact "$n" active)" = inactive ] || menu_add restart "Restart"
    [ "$(fleet_fact "$n" active)" = active ] && [ "$(fleet_field "$n" 7)" = "" ] && [ "$role" = edge ] && menu_add stop "Stop" "Its clients move to another server. It stays part of the network."
    [ "$(fleet_fact "$n" active)" != inactive ] || menu_add start "Start"
    newer=$(fleet_top)
    if [ -n "$v" ] && [ -n "$newer" ] && [ "$v" != "$newer" ] && ver_lt "$v" "$newer"; then menu_add update "Update to $newer" "What the network runs. For a newer release: Update every server."; fi
    prev=$(fleet_fact "$n" previous_version)
    [ -z "$prev" ] || menu_add rollback "Go back to $prev" "The version it ran before."
    case $role in all | core) menu_add backup "Back up now" "A copy of the accounts and settings, on that server." ;; esac
    menu_add edit "Address, name, region"
    [ "$(fleet_count)" -lt 2 ] || menu_add remove "Take it out of the network"
}
node_fit() { node_items "$NET_NODE"; net_tick node; }
node_fill() { net_poll "$NET_NODE" || return 0; node_fit; }
scr_node() { # NAME
    local n=$1 def='' v who
    NET_NODE=$n
    while :; do
        [ -n "$(fleet_field "$n" 1)" ] || return
        [ "${ASK_OPEN:-0}" -gt 0 ] || fleet_ask "$n"
        node_fit
        ui_menu "$(crumb Network "$n")" "" "$def" || return
        def=$REPLY_KEY
        v=$(fleet_fact "$n" fsd_clients)
        who=''; [ "${v:-0}" = 0 ] || who=" Its $(clients_text "$v" | sed 's/ are$//;s/ is$//') resume on it within seconds, or move to another server."
        case $def in
        facts) node_details "$n"; ui_view "$(crumb Network "$n" Details)" ;;
        logs) scr_node_logs "$n" ;;
        fix) mapfile -t VIEW_LINES <<<"$(fleet_fact "$n" why)"$'\n\n'"$(fleet_fact "$n" fix)"; ui_print ;;
        again) fleet_refresh "$n" ;;
        restart) ui_confirm "Restart $n?" "It is away for a few seconds.${who:- Nobody is connected to it.}$(net_logins "$n")" yes "Restart it" "Cancel" && node_do "Restart $n" "$n runs again and is healthy." "$n" restart ;;
        stop) ui_confirm "Stop $n?" "It stays part of the network, and starts again with the machine or with \"Start\" here.${who/resume on it within seconds, or/}" no "Stop it" "Cancel" && node_do "Stop $n" "$n is stopped." "$n" stop ;;
        start) node_do "Start $n" "$n runs." "$n" start ;;
        update) v=$(fleet_top); ui_confirm "Update $n to $v?" "The database is backed up and the server restarts. If $v does not work there, the version it has now comes back by itself.$who$(net_logins "$n")" yes "Update it" "Cancel" && scr_do "Update $n" "$n runs openfsd $v now." fs_update_node "$n" "$v" && fleet_refresh "$n" ;;
        rollback)
            v=$(fleet_fact "$n" previous_version)
            ui_confirm "Go back to $v on $n?" "It ran $v before. The server restarts, and what runs now is kept.$who$(net_logins "$n")" no "Go back" "Cancel" && node_do "Go back to $v on $n" "$n runs openfsd $v again." "$n" rollback
            ;;
        backup) node_do "Back up $n" "The backup is on $n, in $DATA/backups." "$n" backup ;;
        edit) scr_node_edit "$n" ;;
        remove)
            net_newest "Take $n out of the network" || continue
            fleet_remove_look "$n" || { ui_msg "Take $n out of the network" "$FLEET_NO" warn; continue; }
            ui_confirm "Take $n out of the network?" "$FLEET_ASK" no "Take it out" "Keep it" || continue
            net_do "Take $n out of the network" fleet_remove_node "$n" force
            ;;
        esac
    done
}
node_do() { # TITLE DONE NAME COMMAND...: one command on one server, and then how it is
    local title=$1 good=$2 n=$3
    shift 3
    scr_do "$title" "$good" node_ctl "$n" "$@"
    [ -d "${RUN:-}/ask" ] && fleet_refresh "$n"
}
node_details() { # NAME -> VIEW_LINES
    local n=$1 v
    det() { [ -z "$2" ] || { row_ 15 "$1" 0 ""; VIEW_LINES+=("  ${R% }$2"); }; }
    fct() { printf '%s' "${FACTS["$n|$1"]:-}"; }
    fleet_state "$n"
    VIEW_LINES=("${C_B}Server$C_0")
    v=$(fct since_epoch)
    det State "${NS_WORD^}$([ "$NS_KIND" != ok ] || [ -z "$v" ] || echo ", since $(when "$v")")"
    det Version "$(fct version)$([ -z "$(fct previous_version)" ] || echo " ($(fct previous_version) is kept as well)")"
    det Role "$(role_words "$n"). $(role_about "$(case $(fleet_field "$n" 8) in witness | spare) fleet_field "$n" 8 ;; *) fleet_field "$n" 3 ;; esac)")"
    det Region "$(fleet_field "$n" 6)"
    if [ -n "$(fct cluster_id)" ]; then
        det Group "$(fct cluster_id), member $(fct cluster_node)$([ -z "$(fct cluster_leader)" ] || echo ", member $(fct cluster_leader) leads")$([ "$(fct cluster_writable)" != false ] || echo ", ${C_ERR}too few members answer: nobody can log in$C_0")"
        det "" "$([ -z "$(fct cluster_halted)" ] || echo "${C_ERR}stopped: $(fct cluster_halted)$C_0")"
    fi
    det "Edge number" "$(fleet_field "$n" 5)"
    det Online "$NS_CLIENTS"
    case $(fleet_field "$n" 3) in all | core) det "Join link" "$(fct join_link)" ;; esac
    VIEW_LINES+=("" "${C_B}Addresses$C_0")
    det "For clients" "$(fleet_field "$n" 4)"
    det SSH "$(fleet_field "$n" 2)$([ "$(fleet_ssh "$n")" = "$(fleet_field "$n" 2)" ] || echo ", from this computer $(fleet_ssh "$n")")"
    det "In the group" "$(fleet_field "$n" 9)"
    VIEW_LINES+=("" "${C_B}Machine$C_0")
    [ -z "$(fct disk_free_mb)" ] || { mb_ "$(fct disk_free_mb)"; det "Disk free" "$R"; }
    [ -z "$(fct mem_free_mb)" ] || { mb_ "$(fct mem_free_mb)"; det "Memory free" "$R"; }
    det Load "$(fct load)"
    det Clock "$(case $(fct clock_synced) in yes) echo "set from the network" ;; no) echo "${C_WARN}not set from the network$C_0" ;; esac)"
    det System "$(fct os), $(fct arch)$([ -z "$(fct hostname)" ] || echo ", $(fct hostname)")"
    v=$(fct seen)
    [ -z "$v" ] || VIEW_LINES+=("" "${C_D}It said this $(when "$v").$C_0")
}
logs_fetch() { # beside the screen: what it said until now is drawn, the rest comes with the next tick
    local f=$RUN/logs.$LOG_NODE
    [ -z "${LOG_PID:-}" ] || ! kill -0 "$LOG_PID" 2>/dev/null || return 0
    (
        SSH_QUICK=1
        if node_ctl "$LOG_NODE" logs -n 2000 >"$f.new" 2>"$f.err" </dev/null; then mv "$f.new" "$f"; rm -f "$f.why"
        else ssh_why "$(fleet_ssh "$LOG_NODE")" "$(cat "$f.err")"; echo "$SSH_WHY" >"$f.why"; fi
    ) &
    LOG_PID=$!
}
pid_gone() { while kill -0 "$1" 2>/dev/null; do sleep 0.2; done; }
scr_node_logs() { # NAME
    LOG_NODE=$1 LOG_PID=''
    run_dir
    logs_fetch
    ui_wait "Reading the logs of $1" pid_gone "$LOG_PID"
    scr_logs
    LOG_NODE=''
}

# ---- forms: what is known is filled in, every line can be changed, and all of it stays when something fails ----

form_row() { row_ $((${W:-80} < 54 ? 13 : 22)) "$2" 0 "${3:-$C_D-$C_0}"; menu_add "$1" "$R" "${4:-}"; M_FIT="return"; } # KEY LABEL VALUE HELP
look_at() { # TARGET: beside the screen. What is there in $RUN/look; or why not in $RUN/look.why
    local e
    rm -f "$RUN/look" "$RUN/look.why"
    if ! ssh_root "$1" "$RUN/look.err"; then
        printf 'SSH_KIND=%q SSH_WHY=%q SSH_FIX=%q\n' "$SSH_KIND" "$SSH_WHY" "$SSH_FIX" >"$RUN/look.why"
        return 1
    fi
    target_ask "$1" >"$RUN/look" 2>"$RUN/look.err" </dev/null
    grep -q '^mark=' "$RUN/look" && return 0
    e=$(grep . "$RUN/look.err" | tail -n 1)
    printf 'SSH_KIND=other SSH_WHY=%q SSH_FIX=\n' "The login works, but looking at the machine does not: ${e:-no answer}." >"$RUN/look.why"
    return 1
}
# scr_target TITLE TEXT ADDRESS: asks for a machine, logs in and looks what is there -> TARGET, TF. Status 1: back.
scr_target() {
    local title=$1 text=$2 t=${3:-root@}
    run_dir
    while :; do
        ui_input "$title" "$text" "$t" "" v_ssh || return 1
        t=$REPLY
        while :; do
            ui_wait "Logging in to $t, to see what is there" look_at "$t"
            case $? in
            0)
                facts_target <"$RUN/look"
                TARGET=$t
                fleet_vet "$(free_name)" "$([ "$title" = "Add a server" ] && echo edge || echo voter)" && return 0
                ui_msg "$title" "$VET_NO" warn
                break
                ;;
            130) break ;;
            esac
            SSH_KIND=other SSH_WHY="$t cannot be reached." SSH_FIX=''
            # shellcheck disable=SC1091 # written by look_at
            [ ! -r "$RUN/look.why" ] || . "$RUN/look.why"
            menu_reset
            menu_add again "Try again"
            if [ "$SSH_KIND" = key ]; then
                if ssh_pubkey >/dev/null; then menu_add copy "Bring this machine's key there" "It asks for the password of ${t%%@*} on ${t#*@}, once."
                else menu_add make "Make an SSH key for this machine" "It has none yet. The new one is then brought there."; fi
            fi
            [ -z "$SSH_FIX" ] || menu_add show "Show the commands, to copy"
            menu_add other "Another address"
            ui_menu "$title" "$SSH_WHY" "$([ "$SSH_KIND" = key ] && { ssh_pubkey >/dev/null && echo copy || echo make; })" || return 1
            case $REPLY_KEY in
            other) break ;;
            show) mapfile -t VIEW_LINES <<<"$SSH_WHY"$'\n\n'"$SSH_FIX"; ui_print ;;
            make | copy) ssh_bring_key "$t" ;;
            esac
        done
    done
}
ssh_bring_key() { # TARGET: on the normal terminal, because it asks for a password
    local f port='' home
    home=$(getent passwd "$(id -u)" 2>/dev/null | cut -d: -f6)
    home=${home:-$HOME}
    ui_stop
    if ! f=$(ssh_pubkey); then
        f=$home/.ssh/id_ed25519
        mkdir -p "$home/.ssh" && chmod 700 "$home/.ssh" && ssh-keygen -q -t ed25519 -N '' -f "$f" </dev/tty && f=$f.pub || f=''
    fi
    if [ -n "$f" ]; then
        ssh_args "$1"
        case $1 in *@*:*[0-9]) port=${1##*:} ;; esac
        printf 'Bringing the key %s to %s.\n\n' "$f" "$SSH_DEST"
        ssh-copy-id -i "$f" ${port:+-p "$port"} -o StrictHostKeyChecking=accept-new "$SSH_DEST" </dev/tty ||
            printf '\nThat did not work. If the machine takes no passwords, add this line to .ssh/authorized_keys there:\n  %s\n' "$(cat "$f")"
    fi
    printf '\nEnter goes on.'
    read -r _ </dev/tty
    ui_start
}
free_name() { # the name the machine in TF has, or the next one that nobody in the network has
    local n=${TF[hostname]%%.*} i=2
    v_node "$n" >/dev/null || n=server
    [ -z "$(fleet_field "$n" 1)" ] || { while [ -n "$(fleet_field "$n-$i" 1)" ]; do i=$((i + 1)); done; n=$n-$i; }
    printf '%s' "$n"
}
v_new_node() { v_node "$1" || return 1; [ -z "$(fleet_field "$1" 1)" ] || { echo "There is a server called $1 in this network already."; return 1; }; }
machine_words() { printf '%s, %s%s' "${TF[os]:-Linux}" "${TF[arch]:-}" "$([ "${TF[installed]:-0}" = 1 ] && echo ", openfsd ${TF[version]:-} is there" || echo ", no openfsd yet")"; } # the machine in TF

add_says() { # ROLE: what adding it does, and to whom
    local s t=''
    s="openfsd $(fleet_version) is installed there"
    case $1 in
    edge | relay) s+=". The core restarts once to let it in; its clients are back within seconds." ;;
    witness) s+=". Nothing restarts." ;;
    *)
        [ "$1" != voter ] || t=$(edges_text)
        s+=", and all accounts are copied to it.${t:- Nothing restarts.}"
        ;;
    esac
    printf '%s' "$s"
}
scr_add_server() {
    local t name role=edge host region='' caddr def=go say
    scr_target "Add a server" "Which machine? USER@ADDRESS, as you would give it to ssh. A fresh Linux server is fine. This machine has to be able to log in there with an SSH key, as root or a user with sudo; when it cannot yet, the next screen helps." "${ADD_T:-}" || return
    ADD_T=$TARGET t=$TARGET
    name=$(free_name) host=$(target_host "$t") caddr=$(target_caddr)
    while :; do
        fleet_vet "$name" "$role"
        menu_reset
        [ -n "$VET_NO" ] || menu_add go "Add it" "$(add_says "$role")"
        form_row ssh Machine "$t" "$(machine_words)."
        form_row name Name "$name" "What it is called in this network."
        form_row role Role "$role" "$(role_about "$role")"
        [ "$role" = witness ] || form_row host "Address for clients" "$host" "The name or IP address that clients and the other servers reach it at. Found there: $(printf '%s\n' "${TF[primary_ip]:-}" "${TF[public_ip]:-}" | grep . | sort -u | paste -sd, - | sed 's/,/ and /')."
        case $role in
        edge | relay) form_row region Region "$region" "$([ "$role" = relay ] && echo "Which region's edges it serves" || echo "Only when there are relays: which one serves it"). A short word such as eu or us-east." ;;
        *) form_row caddr "Address in the core" "$caddr" "Where the other core servers reach it: a numeric address and a UDP port. A private network between them is best." ;;
        esac
        [ "$def" != go ] || [ -z "$VET_NO" ] || def=name
        if [ -n "$VET_NO" ]; then say=$C_ERR$VET_NO$C_0; elif [ -n "$VET_ASK" ]; then say=$C_WARN$VET_ASK$C_0; else say="This is what was found there. Change what is not right, then add it."; fi
        ui_menu "Add a server" "$say" "$def" || return
        def=$REPLY_KEY
        case $def in
        go)
            [ -z "$VET_ASK" ] || ui_confirm "Take that machine?" "$VET_ASK" no "Take it" "Cancel" || continue
            net_newest "Add a server" || continue
            fleet_vet "$name" "$role" || continue
            fleet_add_ask "$role"
            CORE_FORCE=''
            [ -z "$FLEET_ASK" ] || { ui_confirm "Add it now?" "$FLEET_ASK" no "Add it now" "Cancel" || continue; CORE_FORCE=1; }
            net_do "Add $name" fleet_add "$t" "$name" "$role" "$host" "${region:-}" "$(case $role in edge | relay) ;; *) echo "$caddr" ;; esac)" && { ADD_T=''; return; }
            ;;
        ssh) scr_target "Add a server" "Which machine? USER@ADDRESS, as you would give it to ssh." "$t" && ADD_T=$TARGET t=$TARGET name=$(free_name) host=$(target_host "$TARGET") caddr=$(target_caddr) ;;
        name) ui_input "Name" "What it is called in this network." "$name" "" v_new_node && name=$REPLY ;;
        role) scr_role "$role" && role=$REPLY_KEY ;;
        host) ui_input "Address for clients" "The name or IP address that clients and the other servers reach it at." "$host" "" v_host && host=$REPLY ;;
        region) ui_input "Region" "A short word such as eu, us-east or ap. A relay serves the edges of its region. Without relays it changes nothing." "$region" "" v_region && region=$REPLY ;;
        caddr) ui_input "Address in the core" "A numeric address and a UDP port where the other core servers reach it." "$caddr" "" v_caddr && caddr=$REPLY ;;
        esac
    done
}
scr_role() { # ROLE -> REPLY_KEY
    local r more='' roles="edge relay"
    if fleet_has_cluster; then
        roles+=" voter witness spare"
        r=$(fleet_nodes | awk -F'\t' '$8=="voter" || $8=="witness"' | grep -c .)
        [ $((r % 2)) = 0 ] || more="The core has $([ "$r" = 1 ] && echo "one server that votes" || echo "$r servers that vote"). One more vote does not let another one of them fail: that takes two. An edge gives more room, a spare is ready to take over."
    else more="To keep the accounts on more than one server, go back and choose \"Make the core redundant\"."; fi
    menu_reset
    for r in $roles; do menu_add "$r" "$(case $r in edge) echo "Edge" ;; relay) echo "Relay" ;; voter) echo "Voter: another full core server" ;; witness) echo "Witness" ;; *) echo "Spare" ;; esac)" "$(role_about "$r")"; done
    ui_menu "Role" "$more" "$1"
}

scr_make_group() {
    local title="Make the core redundant" id a1 i j def=go no ask online
    local -a T=() N=() A=() H=() M=() S=() O=()
    fleet_group_may || { ui_msg "$title" "$FLEET_NO" warn; return; }
    if group_cut; then
        if group_works; then
            menu_reset
            menu_add keep "Keep the group" "What was left to do is done now.$(edges_text)"
            menu_add back "Go back to one server" "$(group_back_text)"
            ui_menu "$title" "The last try was cut short, but the group works: this server, ${GP[3]} and ${GP[7]}." keep || return
            if [ "$REPLY_KEY" = keep ]; then net_do "$title" fleet_group_finish
            else ui_confirm "Go back to one server?" "$(group_back_text)" no "Go back" "Cancel" && net_do "Go back to one server" fleet_group_cancel; fi
            return
        fi
        ui_confirm "$title" "The last try was cut short. $(group_back_text) After that you can try once more." yes "Go back to one server" "Not now" || return
        net_do "Go back to one server" fleet_group_cancel || return
    fi
    for i in 2 3; do
        scr_target "$title" "$([ $i = 2 ] && echo "The accounts and logins are then on three servers: this one and two more. Any of them can fail, and the network goes on. It takes two Linux machines that this one can log in to with SSH."$'\n\n'"The second server, USER@ADDRESS:" || echo "The third server, USER@ADDRESS. A very small machine is enough for it.")" "${GROUP_T[i]:-}" || return
        GROUP_T[i]=$TARGET
        [ $i != 3 ] || [ "${TF[mark]:-}" != "${M[2]:-}" ] || { ui_msg "$title" "$TARGET is the same machine as ${T[2]}: a group needs three." warn; GROUP_T[3]=''; return; }
        T[i]=$TARGET N[i]=$(free_name) A[i]=$(target_caddr) H[i]=$(target_host "$TARGET") M[i]=${TF[mark]:-} S[i]=$(machine_words) O[i]="$(declare -p TF)"
    done
    [ "${N[2]}" != "${N[3]}" ] || N[3]+=-2 # cloud images: every machine is called debian
    id=$(group_id) a1=$(primary_ip):$CLUSTER_PORT
    R3=voter
    online=$(net_online)
    while :; do
        no='' ask=''
        for i in 2 3; do
            eval "${O[i]/declare -A TF/TF}"
            fleet_vet "${N[i]}" "$([ $i = 2 ] && echo voter || echo "$R3")" || no+="${T[i]}: $VET_NO "
            [ -z "$VET_ASK" ] || ask+="${T[i]}: $VET_ASK "
        done
        [ "${N[2]}" != "${N[3]}" ] || no+="Both servers are called ${N[2]}: give one another name."
        menu_reset
        [ -n "$no" ] || menu_add go "Make it redundant" "It takes about ten seconds. This server is backed up and restarts once.$(edges_text)$online If something fails, it is a single server again with all its data, unless the other two could go on without it."
        form_row id "Name of the group" "$id" "Servers of a group with another name are refused."
        form_row a1 "This server, core" "$a1" "Where the other two reach this server: a numeric address and a UDP port. A private network between them is best."
        for i in 2 3; do
            j=$([ $i = 2 ] && echo Second || echo Third)
            menu_sep "$j server: ${T[i]}"
            form_row "n$i" Name "${N[i]}" "${S[i]}."
            [ $i = 2 ] || form_row r3 Kind "$([ "$R3" = voter ] && echo "full server (voter)" || echo "witness, only votes")" "$(role_about "$R3")"
            form_row "a$i" "Address in the core" "${A[i]}" "Where the other two reach it: a numeric address and a UDP port."
            [ $i = 3 ] && [ "$R3" = witness ] || form_row "h$i" "Address for clients" "${H[i]}" "The name or IP address that clients reach it at."
        done
        [ "$def" != go ] || [ -z "$no" ] || def=n2
        ui_menu "$title" "$([ -n "$no" ] && echo "$C_ERR$no$C_0" || { [ -n "$ask" ] && echo "$C_WARN$ask$C_0" || echo "This is what was found. Change what is not right."; })" "$def" || return
        def=$REPLY_KEY i=${def:1}
        case $def in
        go)
            [ -z "$ask" ] || ui_confirm "Take these machines?" "$ask" no "Take them" "Cancel" || continue
            net_do "$title" fleet_make_group "$id" "$a1" "${T[2]}" "${N[2]}" "${A[2]}" "${H[2]}" "${T[3]}" "${N[3]}" "${A[3]}" "${H[3]}" "$R3" && { GROUP_T=(); return; }
            ;;
        id) ui_input "Name of the group" "Any short name." "$id" "" v_node && id=$REPLY ;;
        r3) menu_reset; menu_add voter "Full server (voter)" "$(role_about voter)"; menu_add witness "Witness" "$(role_about witness)"; ui_menu "The third server" "" "$R3" && R3=$REPLY_KEY ;;
        a1) ui_input "This server, core" "Where the other two reach this server: a numeric address and a UDP port." "$a1" "" v_caddr && a1=$REPLY ;;
        n?) ui_input "Name" "What it is called in this network." "${N[i]}" "" v_new_node && N[i]=$REPLY ;;
        a?) ui_input "Address in the core" "Where the other two reach it: a numeric address and a UDP port." "${A[i]}" "" v_caddr && A[i]=$REPLY ;;
        h?) ui_input "Address for clients" "The name or IP address that clients reach it at." "${H[i]}" "" v_host && H[i]=$REPLY ;;
        esac
    done
}

scr_node_edit() { # NAME
    local n=$1 ssh host region name def=name title changed
    title=$(crumb Network "$n" "Address, name, region")
    ssh=$(fleet_field "$n" 2) host=$(fleet_field "$n" 4) region=$(fleet_field "$n" 6) name=$n
    while :; do
        changed=''
        [ "$ssh|$host|$region|$name" = "$(fleet_field "$n" 2)|$(fleet_field "$n" 4)|$(fleet_field "$n" 6)|$n" ] || changed=1
        menu_reset
        [ -z "$changed" ] || menu_add go "Save it" "$([ "$host|$region" = "$(fleet_field "$n" 4)|$(fleet_field "$n" 6)" ] && echo "Nothing restarts." || echo "$n restarts; its clients are back within seconds.")"
        form_row name Name "$name" "What it is called in this network."
        form_row ssh "SSH address" "$ssh" "USER@ADDRESS: how the other servers and your own computer log in there."
        [ "$(fleet_field "$n" 3)" = witness ] || form_row host "Address for clients" "$host" "$(case $(fleet_field "$n" 3) in all | core) echo "It is part of the join link: people need the new link when it changes." ;; *) echo "The name or IP address that clients reach it at." ;; esac)"
        case $(fleet_field "$n" 3) in edge | relay) form_row region Region "$region" "A relay serves the edges of its region." ;; esac
        ui_menu "$title" "" "$def" || return
        def=$REPLY_KEY
        case $def in
        go)
            net_newest "Change $n" || continue
            net_do "Change $n" fleet_edit "$n" "$ssh" "$host" "$([ "$region" = "$(fleet_field "$n" 6)" ] || echo "${region:--}")" "$name" || continue
            NET_NODE=$name
            return
            ;;
        name) ui_input "Name" "What it is called in this network." "$name" "" v_node && { [ "$REPLY" = "$n" ] || [ -z "$(fleet_field "$REPLY" 1)" ] || { ui_msg "Name" "There is a server called $REPLY already." warn; continue; }; name=$REPLY def=go; } ;;
        ssh) ui_input "SSH address" "USER@ADDRESS, or USER@ADDRESS:PORT." "$ssh" "" v_ssh && ssh=$REPLY def=go ;;
        host) ui_input "Address for clients" "A name or an IP address, without a port." "$host" "" v_host && host=$REPLY def=go ;;
        region) ui_input "Region" "A short word such as eu, us-east or ap. Empty: none." "$region" "" v_region && region=$REPLY def=go ;;
        esac
    done
}

# ---- everywhere ----

set_all_items() { # from V, SAME, names of scr_set_all
    local k i g='' lw=0
    menu_reset
    M_FIT=set_all_items
    for k in "${CAT_KEYS[@]}"; do [ ${#CAT_L[$k]} -le $lw ] || lw=${#CAT_L[$k]}; done
    [ $((lw + 2)) -le $((W - 24)) ] || lw=$((W - 26))
    for k in "${CAT_KEYS[@]}"; do
        setting_shared "$k" || continue
        [ "${CAT_G[$k]}" = "$g" ] || { g=${CAT_G[$k]}; menu_sep "$g"; }
        SAME[$k]=1
        for i in "${!names[@]}"; do [ "${V["$i|$k"]:-}" = "${V["0|$k"]:-}" ] || SAME[$k]=''; done
        if [ -n "${SAME[$k]}" ]; then set_ "$k" "${V["0|$k"]:-}" 1; [ -n "${V["0|$k"]:-}" ] || R=$C_D$R$C_0
        else R="${C_WARN}differs$C_0"; fi
        row_ $((lw + 2)) "${CAT_L[$k]}" 0 "$R"
        menu_add "$k" "$R" "${CAT_H[$k]}"
    done
}
scr_set_all() {
    local def='' k n v i title="Change a setting everywhere" say
    local -a names files
    local -A V SAME
    cat_load
    while :; do
        ui_wait "Reading the settings of every server" set_all_read || return
        names=() files=() V=() SAME=()
        for n in $(fleet_names); do [ ! -s "$RUN/envs/$n" ] || { names+=("$n"); files+=("$RUN/envs/$n"); }; done
        [ ${#names[@]} -gt 0 ] || { ui_msg "$title" "No server answers." err; return; }
        while IFS=$'\x1f' read -r i k v; do V["$i|$k"]=$v; done < <(env_all "${files[@]}")
        set_all_items
        ui_menu "$title" "What is set for one server alone (addresses, ports, files) is not here: that is on the server itself, under Server settings." "$def" || return
        def=$REPLY_KEY k=$def say=''
        if [ -z "${SAME[$k]}" ]; then
            say=" Now:"
            for i in "${!names[@]}"; do set_ "$k" "${V["$i|$k"]:-}" 1; say+=" $R on ${names[i]},"; done
            say=${say%,}.
        fi
        cfg_ask "$(crumb "Everywhere" "${CAT_L[$k]}")" "$k" "$([ -n "${SAME[$k]}" ] && echo "${V["0|$k"]:-}")" "$([ -n "${SAME[$k]}" ] && echo 1 || echo 2)" "$say" || continue
        if [ -n "${SAME[$k]}" ]; then set_ "$k" "${V["0|$k"]:-}" 1; say="It is $R now. "; else say=''; fi
        set_ "$k" "$NEW" 1
        ui_confirm "${CAT_L[$k]}: $R, on every server?" "$say$(fleet_count) servers restart, one at a time: $(fleet_rolling_order | paste -sd, - | sed 's/,/, /g').$(net_online)$(net_logins)" yes "Change it" "Cancel" || continue
        net_do "Change ${CAT_L[$k]}" fleet_set_all "$k=$NEW"
    done
}
set_all_read() { # the settings of every server that answers, in $RUN/envs
    local n
    rm -rf "$RUN/envs"
    mkdir "$RUN/envs" || return 1
    for n in $(fleet_names); do (SSH_QUICK=1; node_ssh "$n" "cat $ENVF" >"$RUN/envs/$n" 2>/dev/null </dev/null) & done
    wait
}

scr_fleet_update() {
    local n v behind='' def='' title="Update every server" cur t
    fleet_refresh
    busy "Asking GitHub for releases$G_ELL"
    fleet_choose
    cur=$(fleet_top)
    for n in $(fleet_names); do v=$(fleet_fact "$n" version); [ -z "$v" ] || [ "$v" = "$cur" ] || behind+=", $n runs $v"; done
    while :; do
        menu_reset
        if [ -n "$REL_TAG" ]; then
            menu_add go "Update to $REL_TAG$G_ELL" "Published $(when "$REL_PUB")."
            menu_add notes "What is new"
        fi
        [ -z "$behind" ] || menu_add same "Bring every server to $cur$G_ELL" "No download from GitHub: this version runs in the network already."
        menu_add other "Another version$G_ELL"
        menu_add back "Back"
        t="$([ -n "$behind" ] && echo "The newest version in this network is openfsd $cur; ${behind#, }." || echo "Every server$([ -z "$(net_away)" ] || echo " that answers") runs openfsd $cur.")"
        [ -z "$FLEET_V_WHY" ] || t+=" ${FLEET_V_WHY%.}."
        ui_menu "$title" "$t" "$def" || return
        def=$REPLY_KEY
        case $def in
        go) v=$REL_TAG ;;
        same) v=$cur ;;
        notes)
            busy "Asking GitHub$G_ELL"
            mapfile -t VIEW_LINES < <(rel_notes "$REL_TAG")
            [ ${#VIEW_LINES[@]} -gt 0 ] || VIEW_LINES=("There are no notes for it here. Its page: https://github.com/$REPO/releases/tag/$REL_TAG")
            ui_view "What is new in $REL_TAG"
            continue
            ;;
        other)
            ui_input "$title" "Which version? A release such as v2.1.0. Not one that is older than what runs now: it may not be able to read the data." "${REL_TAG:-}" "" v_newer || continue
            v=v${REPLY#v}
            ;;
        *) return ;;
        esac
        ui_confirm "Update the network to $v?" "One server at a time: $(fleet_rolling_order | paste -sd, - | sed 's/,/, /g'). Each is backed up first and watched for 20 seconds before the next. If $v does not work on one, that server goes back to what it runs now and the rest stays as it is.$(net_online)$(net_logins)$([ -z "$(net_away)" ] || echo " Without $(net_away), which does not answer.")" yes "Update them" "Cancel" || continue
        net_do "$title" fleet_update "$v"
        return
    done
}
net_away() { local n; for n in $(fleet_names); do [ "$(fleet_fact "$n" unreachable)" != 1 ] || echo "$n"; done | paste -sd, - | sed 's/,/, /g'; }
v_newer() { # VERSION: for the whole network
    local n
    ver_is_release "v${1#v}" || { echo "a version such as v2.1.0"; return 1; }
    n=$(fleet_newer "v${1#v}")
    [ -z "$n" ] || { echo "It is older than what runs on $n."; return 1; }
}

# The console on a machine that is no server: only the network. It needs no root.
net_console() {
    ui_start || die "the console needs a terminal (try: openfsdctl help fleet)"
    log_start
    NET_TOP=1
    hdr_set
    scr_network
    ui_stop
}

# ---- updates (this server) ------------------------------------------------------------

upd_newer() { # -> R: the release that waits for this server, as the last check found it. Status 1: none
    R=$(cat "$(notice_file)" 2>/dev/null)
    [ -n "$R" ] && ver_lt "$1" "$R"
}
scr_updates() {
    local cur new prev t def='' u undone
    while :; do
        cur=$(bin_version) prev=''
        upd_newer "$cur" && new=$R || new=''
        update_settings
        [ -x "$SHARE/openfsd.prev" ] && { prev=$(cat "$SHARE/openfsd.prev.version" 2>/dev/null); prev=${prev:-$(bin_version "$SHARE/openfsd.prev")}; }
        menu_reset
        if update_unfinished && ! upd_running; then
            if [ "$(conf_or UPDATE_KIND "")" = waits ]; then menu_add finish "Look again now" "The update is finished if openfsd $(upd_mark TO) runs well now."
            else menu_add finish "Finish the update now" "openfsd $(upd_mark TO) stays if it runs well here. If it never did, openfsd $(upd_mark FROM) comes back."; fi
            [ -n "$def" ] || def=finish
        fi
        [ -z "$new" ] || menu_add install "Install openfsd $new$G_ELL" "Shows what is new, and asks first."
        t=$(conf_or LAST_CHECK "")
        menu_add check "Look for a new release now" "" "$C_D$([ -n "$t" ] && echo "checked $(when "$(epoch "$t")")" || echo "never checked")$C_0"
        t=$(conf_or AUTO_UPDATE on)
        menu_add auto "Automatic updates" "$([ "$t" = on ] && echo "New releases are installed by themselves, and undone by themselves when they do not work here." || echo "Off: administrators are told about new releases when they log in, and you install them here.") Enter switches it $([ "$t" = on ] && echo off || echo on)." "$t"
        menu_add channel "Which releases" "stable: finished releases. beta: also release candidates. dev: also every development build." "$U_CHANNEL"
        if [ "$t" = on ]; then
            menu_add window "At what time of day" "Between these hours, this machine's time." "$([ "$U_WINDOW" = any ] && echo "any time" || echo "$U_WINDOW h")"
            menu_add soak "How long to wait after a release" "So that problems show up elsewhere first." "$U_SOAK h"
            [ "$(fleet_count)" -lt 2 ] || menu_add stagger "Time between two servers of the network" "They take turns, so they are never away together." "$U_STAGGER min"
        fi
        # what was taken back because it did not work is no way back
        undone=$(upd_undone)
        if [ -n "$prev" ] && [ "${undone#"openfsd $prev "}" = "$undone" ]; then
            if ver_lt "$prev" "$cur"; then menu_add rollback "Go back to openfsd $prev$G_ELL" "The version from before the last update."
            else menu_add rollback "Go to openfsd $prev again$G_ELL" "This server went back from it."; fi
        fi
        t="This server runs openfsd $cur."
        u=$(conf_or UPDATE_STATUS "")
        [ -z "$new" ] || t+=" ${C_WARN}openfsd $new is out.$C_0"
        case $(conf_or UPDATE_KIND ""):$u in
        *: | new:* | undone:*) ;;
        unfinished:*)
            if upd_running; then t+=$'\n'"An update to openfsd $(upd_mark TO) is being installed right now."
            else t+=$'\n'"$C_WARN$G_WARN$C_0 The update from openfsd $(upd_mark FROM) to $(upd_mark TO) was cut short. Within the hour it is finished by itself."; fi
            ;;
        waits:openfsd*) t+=$'\n'"$C_WARN$G_WARN$C_0 $u." ;; # (its name has no capital letter)
        waits:*) t+=$'\n'"$C_WARN$G_WARN$C_0 ${u^}." ;;
        updated:*) t+=$'\n'"It ${u/#updated/was updated} on $(when "$(epoch "$(conf_or LAST_UPDATE "" | cut -d' ' -f1)")")." ;;
        *) [ -n "$new" ] || t+=$'\n'"The last check said: $u." ;;
        esac
        [ -z "$undone" ] || t+=$'\n'"$C_WARN$G_WARN$C_0 $undone."
        t=$NOTE$t NOTE=''
        ui_menu "Updates" "$t" "${def:-${new:+install}}" || return
        def=$REPLY_KEY
        case $def in
        install) scr_update_offer "$cur" "$new" ;;
        finish) def=''; scr_do "Finish the update" "The update is finished." sh_finish ;;
        check)
            busy "Asking GitHub$G_ELL"
            update_look
            case $? in
            0) scr_update_offer "$cur" "$REL_TAG" "$REL_PUB" ;;
            1)
                if [ "$REL_KIND" = refused ] && [[ $REL_WHY =~ --version\ (v[^ ]+) ]]; then
                    new=${BASH_REMATCH[1]}
                    ui_confirm "openfsd $new is out" "This server went back from it before, so it is not installed by itself. You can try it again: if it does not work, $cur comes back as it did then." no "Try it again" "Leave it" && scr_update_offer "$cur" "$new"
                else ui_msg "No update" "$REL_WHY." "$(case $REL_KIND in newest | ahead) echo ok ;; *) echo warn ;; esac)"; fi
                ;;
            *) ui_msg "Nothing was checked" "$REL_WHY. Try again later." err ;;
            esac
            ;;
        auto) if [ "$(conf_or AUTO_UPDATE on)" = on ]; then u=off; else u=on; fi; upd_conf AUTO_UPDATE $u && cmd_auto_update_units; say_ok "Automatic updates are $u." ;;
        channel)
            menu_reset
            menu_add stable "stable" "Finished releases. For servers people rely on."
            menu_add beta "beta" "Also release candidates: nearly finished, and tried by few."
            menu_add dev "dev" "Also a build of every change. Expect trouble."
            ui_menu "$(crumb Updates "Which releases")" "" "$U_CHANNEL" && upd_conf CHANNEL "$REPLY_KEY" && say_ok "Releases are taken from $REPLY_KEY."
            ;;
        window) ui_input "$(crumb Updates "At what time of day")" "Two hours such as 02-05: updates start from 2 in the night until 5. Or any. It is $(date '+%H:%M') on this machine now." "$U_WINDOW" "" v_window && upd_conf WINDOW "$REPLY" && say_ok "Updates are installed $([ "$REPLY" = any ] && echo "at any time" || echo "between $REPLY h")." ;;
        soak) ui_input "$(crumb Updates "How long to wait after a release")" "In hours. 24 is a good value; 0: at once." "$U_SOAK" "" v_soak && upd_conf SOAK_HOURS "$REPLY" && say_ok "Releases are installed when they are $REPLY h old." ;;
        stagger) ui_input "$(crumb Updates "Time between two servers")" "In minutes." "$U_STAGGER" "" v_stagger && upd_conf STAGGER_MIN "$REPLY" && say_ok "The servers are updated $REPLY min apart." ;;
        rollback)
            who_notices
            if ver_lt "$prev" "$cur"; then
                ui_confirm "Go back to openfsd $prev?" "The server restarts. $R"$'\n\n'"$(back_tells "$prev")"$'\n\n'"openfsd $cur is not installed by itself again after this; you can still install it here." no "Go back" "Cancel" || continue
            else
                ui_confirm "Go to openfsd $prev again?" "The server restarts. $R" no "Go to $prev" "Cancel" || continue
            fi
            scr_do "Go to openfsd $prev" "openfsd $prev runs now." sh_rollback "$cur" "$prev"
            ;;
        esac
    done
}
sh_update() { # TAG: when it is taken back, the last line says why, not only that the old one runs
    local t
    (cmd_update --version "$1") && return 0
    t=$(upd_undone)
    case $t in "openfsd $1 "*) log "$t. openfsd $(bin_version) $(srv_state; [ "$ST_KIND" = err ] && echo "is back, but does not run either" || echo "runs again")" ;; esac
    return 1
}
sh_finish() { update_lock || { log "another update is running"; return 1; }; update_settle && health; }
sh_rollback() { # NOW BEFORE, as in the question
    update_lock || { log "another update is running"; return 1; }
    rollback_ready
    case $? in 0) rollback_go "$1" "$2" ;; 2) health ;; *) return 1 ;; esac
}
scr_update_offer() { # CURRENT NEW [PUBLISHED]
    local cur=$1 new=$2 def=go many=0 t
    [ "$(fleet_count)" -lt 2 ] || many=1
    who_notices; t=$R
    while :; do
        menu_reset
        [ $many = 0 ] || menu_add net "Update the whole network$G_ELL" "One server at a time, each healthy before the next."
        menu_add go "Install it$([ $many = 0 ] || echo " on this server only")"
        menu_add notes "What is new"
        menu_add no "Not now"
        ui_menu "openfsd $new is out" "${3:+Published $(when "$3"). }This server runs $cur."$'\n\n'"The database is backed up first, then the server restarts. ${t:+$t }If $new does not work here, $cur comes back by itself." "$def" || return 0
        def=$REPLY_KEY
        case $def in
        notes)
            busy "Asking GitHub$G_ELL"
            mapfile -t VIEW_LINES < <(rel_notes "$new")
            [ ${#VIEW_LINES[@]} -gt 0 ] || VIEW_LINES=("There are no notes for it here. Its page: https://github.com/$REPO/releases/tag/$new")
            ui_view "What is new in $new"
            ;;
        net) scr_fleet_update; return 0 ;;
        go) scr_do "Update to $new" "openfsd $new runs now." sh_update "$new"; return 0 ;;
        *) return 0 ;;
        esac
    done
}
cmd_auto_update_units() {
    # the timer stays on either way: with AUTO_UPDATE=off it only checks
    [ "$HAS_SYSTEMD" = 1 ] || return 0
    as_root systemctl enable --now openfsd-update.timer >/dev/null 2>&1
}

# ---- this server -------------------------------------------------------------------------

scr_details_build() {
    local k v w
    VIEW_LINES=()
    local -A F=()
    while IFS='=' read -r k v; do F[$k]=$v; done < <(cmd_facts 2>/dev/null)
    det() { [ -z "$2" ] || { row_ 15 "$1" 0 ""; VIEW_LINES+=("  ${R% }$2"); }; }
    srv_state; state_text
    VIEW_LINES+=("${C_B}Server$C_0")
    det State "$R"
    det Version "${F[version]:-?}$([ -z "${F[previous_version]:-}" ] || echo " (${F[previous_version]} is kept as well)")"
    [ "${F[role]:-all}" = all ] && det Role "everything on one server" || det Role "${F[role]} server of a network"
    if [ -n "${F[cluster_id]:-}" ]; then
        det Group "${F[cluster_id]}, member ${F[cluster_node]}, leader ${F[cluster_leader]:-?}, $([ "${F[cluster_writable]:-}" = true ] && echo "in order" || echo "${C_ERR}cannot write: too few members answer$C_0")"
        det "" "compatibility level ${F[cluster_level]:-?} (this release goes up to ${F[compat]:-1})"
        [ -z "${F[cluster_halted]:-}" ] || det "" "${C_ERR}stopped: ${F[cluster_halted]}$C_0"
    fi
    det Online "${F[fsd_clients]:-0}"
    det "Join link" "${F[join_link]:-}"
    det Website "$(web_addr || echo "only this machine can open it")"
    VIEW_LINES+=("" "${C_B}Machine$C_0")
    mb_ "${F[disk_free_mb]:-0}"; det "Disk free" "$R"
    mb_ "${F[mem_free_mb]:-0}"; det "Memory free" "$R"
    det Load "${F[load]:-?} (with $(nproc 2>/dev/null || echo "?") processors)"
    case ${F[clock_synced]:-} in yes) w="set from the network" ;; no) w="${C_WARN}not set from the network$C_0" ;; *) w="" ;; esac
    det Clock "$(when "$(now)")${w:+, $w}"
    det System "${F[os]:-?}, ${F[arch]:-?}, $(hostname)"
    VIEW_LINES+=("" "${C_B}Where things are$C_0")
    det Settings "$ENVF"
    det Database "$(show_value OPENFSD_DB "$(env_or OPENFSD_DB "$DATA/openfsd.db")")"
    det "Server's key" "$(v2_key_path)"
    det Backups "$(backup_dirs | paste -sd' ' -)"
    det "What we did" "$LOGF"
}
scr_server() {
    local def='' title="This server"
    while :; do
        hdr_refresh
        state_text; [ "$ST_KIND" = ok ] || R="$C_WARN$G_WARN$C_0 $R"
        menu_reset
        if [ "$ST_KIND" = err ]; then
            menu_add start "Start it"
            [ "$ST_WORD" = stopped ] || menu_add stop "Stop trying" "It is started again every few seconds until you stop it."
        else
            menu_add restart "Restart it$G_ELL"
            menu_add stop "Stop it$G_ELL"
        fi
        menu_add details "Details" "Version, addresses, disk, memory, clock, and where the files are."
        case $(node_role) in edge | relay) ;; *) menu_add everyone "Sign everyone out$G_ELL" "When a password or a sign-in may have got into the wrong hands." ;; esac
        menu_add setup "The setup questions again$G_ELL" "Name, address, HTTPS, ports, firewall, backups, updates: how they are now, to change what you like. Nothing changes until you choose Apply."
        R=$NOTE$R NOTE=''
        ui_menu "$title" "$R" "$def" || return
        def=$REPLY_KEY
        case $def in
        start) srv_start ;;
        restart) srv_restart ;;
        stop) if [ "$ST_KIND" = err ]; then scr_do "Stop the server" "It is stopped." sh_stop; else srv_stop; fi ;;
        details) busy "Looking at this machine$G_ELL"; scr_details_build; ui_view "$(crumb "$title" Details)" scr_details_build 10 ;;
        everyone)
            need_admin "Sign everyone out" || continue
            ui_confirm "Sign everyone out?" "Everybody has to sign in again on the website and in other programs, you included. People who are online now stay online." no "Sign everyone out" "Cancel" || continue
            if api POST /api/v1/config/resetsecretkey; then api_forget; say_ok "Everybody was signed out."; else ui_msg "Not done" "$(api_err)" err; fi
            ;;
        setup) setup_console ;;
        esac
    done
}

# ---- home --------------------------------------------------------------------------------
#
# How the server is, what needs attention, and the way to everything else. It is drawn with what was known last and
# looks again at once and every five seconds; what takes longer or changes slowly is looked at once a minute (H_SLOW).
H_SLOW=0
home_look() {
    srv_state
    ON_ALL=''
    [ "$ST_KIND" = err ] || online_look
    if [ $(($(now) - H_SLOW)) -ge 60 ]; then home_look_slow; fi
    hdr_set
}
home_look_slow() {
    local t
    H_SLOW=$(now)
    H_VERSION=$(bin_version)
    upd_newer "$H_VERSION" && H_NEW=$R || H_NEW=''
    H_UNDONE=''; [ "$(conf_or UPDATE_KIND "")" != undone ] || H_UNDONE=$(upd_undone)
    backup_age
    H_PORT=$(fsd_public_ports | paste -sd, -) H_PORT_N=''
    [ -z "$H_PORT" ] || [ "$ST_KIND" = err ] || H_PORT_N=$(old_port_users)
    H_FREE=$(free_mb)
    H_CLOCK=$(timedatectl show -p NTPSynchronized --value 2>/dev/null)
    H_NODES=$(fleet_count 2>/dev/null)
    t=$(env_or OPENFSD_LOG_FILE "")
    H_ERRORS=$(if [ -n "$t" ]; then as_root tail -n 5000 "$t" 2>/dev/null | grep "^$(date -u +%Y-%m-%d)"; else as_root journalctl -u openfsd --no-pager -o cat --since today -n 5000 2>/dev/null; fi | grep -c '^[0-9TZ:-]* *ERROR ')
}
home_undo() { # is there a change of the settings to undo when the server does not start? -> R what it was
    cat_load
    hist_load
    [ ${#HI_N[@]} -gt 0 ] && ! hist_managed 0 0 || return 1
    hist_words "${HI_K[0.0]}" "${HI_OLD[0.0]}" "${HI_NEW[0.0]}"
    R="$(when "${HI_AT[0]}"), $R"
}
home_todo() { # what needs attention, as items: Enter does something about it
    local w="$C_WARN$G_WARN$C_0"
    case $ST_WORD in
    "not installed") return 0 ;;
    stopped) menu_add start "$w Start the server" ;;
    "does not start")
        case $ST_WHY in
        "port "*" is used by "*) menu_add start "$w Try to start it again" "First stop ${ST_WHY##* is used by }, or give openfsd another port in Server settings, Network." ;;
        *) menu_add start "$w Try to start it again" ;;
        esac
        home_undo && menu_add undo "$w Undo the last change of the settings" "$R"
        menu_add errors "$w See what it says" "The errors in the logs."
        ;;
    "running, with a problem") menu_add errors "$w See what it says" "The warnings and errors in the logs." ;;
    esac
    [ -z "$H_FREE" ] || [ "$H_FREE" -ge $DISK_LOW_MB ] || menu_add disk "$w The disk is nearly full: $H_FREE MB are free" "Without room the server cannot save anything. Delete backups you do not need, or make the disk larger."
    [ -z "$H_UNDONE" ] || menu_add undone "$w An update was undone" "$H_UNDONE."
    [ "$ST_KIND" != err ] || return 0 # the rest can wait until it runs
    [ -z "$H_NEW" ] || menu_add new "$w openfsd $H_NEW is out" "$([ "$(conf_or AUTO_UPDATE on)" = on ] && echo "It is installed by itself. Enter installs it now, or shows what is new." || echo "Enter shows what is new, and installs it.")"
    [ -z "$H_PORT" ] || menu_add port "$w Port $H_PORT (officially unsupported) is open$G_ELL" "$(home_port_text) Enter closes it." "$([ "${H_PORT_N:-0}" = 0 ] || echo "$C_WARN$H_PORT_N connected$C_0")"
    [ $BK_DUE = 0 ] || menu_add backup "$w $BK_WHY" "Enter goes to Backups."
    [ "$H_CLOCK" != no ] || menu_add clock "$w The clock is not set from the network" "Sign-ins and links with other servers need the right time. Enter switches it on."
}
home_port_text() { printf 'It is for classic clients: officially unsupported, unencrypted, and it may go away in any release.%s' "$(case ${H_PORT_N:-} in "") ;; 0) echo " Nobody uses it now." ;; 1) echo " 1 client uses it now." ;; *) echo " $H_PORT_N clients use it now." ;; esac)"; }
home_items() {
    local dot=$C_OK t="" n
    case $ST_KIND in warn) dot=$C_WARN ;; err) dot=$C_ERR ;; esac
    menu_reset
    M_TOP=1 M_REFRESH=home_fill M_TICK=5
    state_text; t="$dot$G_DOT$C_0 $R"
    if [ -n "$ON_ALL" ]; then
        t+=" $ON_ALL online"
        [ "$ON_DEMO" = 0 ] || t+=" ($ON_DEMO simulated)"
        t+=.
    fi
    [ "${BK_DUE:-0}" = 1 ] || [ -z "${BK_AT:-}" ] || t+=" Last backup $(span $(($(now) - BK_AT))) ago."
    M_INTRO=${H_NOTE:-}$t
    home_todo
    n=${#M_KEYS[@]}
    # a line between the two, where there is room for all of it
    [ "$n" = 0 ] || [ $((n + 23)) -gt "${ROWS:-24}" ] || menu_sep ""
    if [ "$ST_WORD" != "not installed" ]; then
        menu_add clients "Who is online" "Send messages, disconnect or suspend somebody." "$C_D$ON_ALL$C_0"
        menu_add users "Users" "Create accounts, find somebody, ratings, forgotten passwords."
        menu_add share "Join link" "What to give your users, and the ports that have to be open."
        menu_add site "Name and welcome message" "Also the location and the website's address."
        menu_add config "Server settings" "Ports, limits, backups, demo traffic; and undoing a change."
        menu_add backups "Backups" "Make one, go back to one, copy one to your computer." "$C_D$([ -z "${BK_AT:-}" ] || echo "$(span $(($(now) - BK_AT))) ago")$C_0"
        menu_add updates "Updates" "New releases, automatic updates, and going back." "$([ -n "$H_NEW" ] && echo "$C_WARN$H_NEW is out$C_0" || echo "$C_D$H_VERSION$C_0")"
        menu_add logs "Logs" "What the server says." "$([ "${H_ERRORS:-0}" = 0 ] || echo "$C_WARN$H_ERRORS $([ "$H_ERRORS" = 1 ] && echo error || echo errors) today$C_0")"
        menu_add network "Network" "More servers: add, remove, update them, and make the core redundant." "$([ "${H_NODES:-0}" -lt 2 ] || echo "$C_D$H_NODES servers$C_0")"
        menu_add server "This server" "Start, stop, restart, details, and the setup questions."
    else
        menu_add network "Network" "The servers you manage from this machine."
    fi
}
home_fill() { home_look; home_items; }
sh_close_port() { # PORTS: the classic listener (officially unsupported) answers this machine only
    local p
    cmd_set OPENFSD_FSD_LEGACY=127.0.0.1:6809 || return 1
    for p in ${1//,/ }; do fw_close "$p/tcp"; done
    return 0
}
sh_clock() {
    as_root timedatectl set-ntp true || return 1
    local i
    for ((i = 0; i < 20; i++)); do [ "$(timedatectl show -p NTPSynchronized --value 2>/dev/null)" != yes ] || return 0; sleep 1; done
    log "it is switched on, but no time has arrived yet. If it stays like this, the network may keep it out (UDP port 123)"
    return 1
}
console() {
    local def=''
    ui_start || die "the console needs a terminal (try: openfsdctl help)"
    log_start
    run_dir
    busy "Looking at this server$G_ELL"
    home_look
    while :; do
        H_NOTE=$NOTE NOTE=''
        [ "$ST_KIND" != err ] || def='' # what to do about it is at the top
        home_items
        [ -n "$def" ] && [ "$H_SLOW" = 0 ] && M_TICK=0.05 # drawn with what was known; then it looks at once
        ui_menu Home "" "$def" || break
        def=$REPLY_KEY
        case $def in
        start) srv_start ;;
        undo) ui_confirm "Undo the last change of the settings?" "$(home_undo && echo "$R")"$'\n\n'"The server is started again with what was there before." yes "Undo it" "Cancel" && scr_do "Undo the change" "Undone, and the server runs again." sh_restore_env "${HI_FILE[0]:-}" ;;
        errors) scr_logs errors ;;
        undone) scr_updates ;;
        new) busy "Asking GitHub$G_ELL"; REL_PUB=''; update_look; scr_update_offer "$H_VERSION" "${REL_TAG:-$H_NEW}" "$REL_PUB" ;;
        port)
            ui_confirm "Close port $H_PORT?" "$(home_port_text) People who still use such a client need the openfsd client and the join link then."$'\n\n'"The server restarts. To open it again (officially unsupported): Server settings, Network." no "Close it" "Leave it open" && scr_do "Close port $H_PORT (officially unsupported)" "Closed: from outside nobody can connect that way any more." sh_close_port "$H_PORT"
            ;;
        clock) scr_do "Set the clock from the network" "The clock is right now, and stays right." sh_clock ;;
        clients) scr_clients ;;
        users) scr_users ;;
        share) scr_share ;;
        site) scr_site ;;
        config) scr_config ;;
        backups | backup | disk) scr_backups ;;
        updates) scr_updates ;;
        logs) scr_logs ;;
        network) scr_network ;;
        server) scr_server ;;
        esac
        H_SLOW=0
    done
    ui_stop
}

# ----------------------------------------------------------------------------
# install
# ----------------------------------------------------------------------------

ins_tools() { ensure_tools; }
ins_get_bundle() { # writes the bundle's path to $RUN/bundle; "none" to $RUN/why when only building it here can help
    local b='' tag=${I_VERSION:-} ch=${I_CHANNEL:-}
    if [ -n "$I_BUNDLE" ]; then
        b=$I_BUNDLE
        tar -tzf "$b" openfsd/openfsd >/dev/null 2>&1 || { log "$b is not an openfsd bundle"; return 1; }
    elif [ -n "$I_SOURCE${I_REF:-}" ]; then
        b=$(src_bundle "$I_SOURCE" "$RUN/openfsd-source.tar.gz" "$I_REF") || return 1
    else
        as_root install -d -m 0755 "$CACHE"
        if [ -z "$tag" ] && installed; then
            ins_newer || return 1
            [ ! -e "$RUN/keep" ] || return 0
            tag=$REL_TAG
        elif [ -n "$tag" ] && installed; then update_may "$(bin_version)" "$tag"
        elif [ -z "$tag" ]; then
            rel_ask || { log "$REL_ERR"; return 1; }
            # the newest on this server's channel; before the first release,
            # the newest pre-release, then the newest development build
            ch=${ch:-$(conf_or CHANNEL stable)}
            tag=$(rel_newest "$ch")
            [ -n "$tag" ] || tag=$(rel_newest beta)
            [ -n "$tag" ] || tag=$(rel_newest dev)
            if [ -z "$tag" ]; then
                log "there is no openfsd release for this kind of machine (linux-$ARCH) yet"
                echo none >"$RUN/why"
                return 1
            elif ver_is_dev "$tag" && [ "$ch" != dev ]; then
                log "no openfsd release yet: installing the development build $tag (it moves to the first release on its channel)"
            fi
        fi
        b=$(as_root bash -c "$(declare -f rel_fetch fetch sha256_of have log); REPO=$REPO GH_DL=$GH_DL LOGF=$LOGF; rel_fetch $tag $ARCH $CACHE/$tag") || return 1
    fi
    printf '%s' "$b" >"$RUN/bundle"
}
# A server that is here only goes forward: not to an older release, to one it went back from, or to one that needs
# another before it. The release to install is in REL_TAG; with nothing to go to, why not is in $RUN/keep.
ins_newer() {
    local cur
    cur=$(bin_version)
    if [ -z "$cur" ]; then # damaged: the version it was, or else the newest
        cur=$(cat "$SHARE/VERSION" 2>/dev/null)
        rel_ask || { log "$REL_ERR"; return 1; }
        if grep -q "^$cur"$'\t' < <(rel_list dev); then REL_TAG=$cur
        else rel_look "" "${I_CHANNEL:-$(conf_or CHANNEL stable)}" 0 || { log "$REL_WHY"; return 1; }; fi
        log "the program of openfsd here is damaged: installing $REL_TAG over it"
        return 0
    fi
    rel_look "$cur" "${I_CHANNEL:-$(conf_or CHANNEL stable)}" 0
    case $? in
    0) ver_is_release "$cur" || REL_WHY="openfsd $cur was built from source, and stays. For a release in its place, add: --version $REL_TAG" ;;
    1) # not well: its own files once more
        if ! health && grep -q "^$cur"$'\t' < <(rel_list dev); then REL_TAG=$cur; else REL_TAG=''; fi ;;
    *) log "$REL_WHY"; return 1 ;;
    esac
    [ -z "$REL_WHY" ] || log "$REL_WHY"
    if [ -z "$REL_TAG" ] || ! ver_is_release "$cur"; then printf '%s\n' "$REL_WHY" >"$RUN/keep"; fi
}
ins_install() {
    local n
    update_lock 60 || { log "$UPDATE_BUSY"; return 1; }
    if [ -n "$(bin_version)" ]; then # (a damaged one is replaced now, whatever became of the update)
        update_settle
        [ $? != 1 ] || return 1
    fi
    root_fn legacy_settle || return 1
    legacy_scan
    # an older server in use here goes on starting at boot until it is replaced, also after legacy-rollback
    for ((n = 0; n < LG_N; n++)); do [ -n "${LG["$n|parts"]:-}" ] && ! systemctl is-active -q openfsd 2>/dev/null && NO_ENABLE=1; done
    # nor does a server without answers: the setup's last step sees to that (with --no-start, whoever installs it does)
    [ "${nostart:-0}" = 1 ] || is_set_up || NO_ENABLE=1
    bundle_install "$(cat "$RUN/bundle")" && update_repaired
}
# A server that runs well gets the new version as an update: with a backup first, and back to the old one if it fails.
ins_update() {
    local b d same=0
    update_lock 60 || { log "$UPDATE_BUSY"; return 1; }
    root_fn legacy_settle || return 1
    update_settle
    [ $? != 1 ] || return 1
    b=$(cat "$RUN/bundle")
    # the same version, but not the same program: damaged, or another build. The setup restarts the server with it
    d=$(bundle_unpack "$b") || return 1
    [ "$(bin_version "$d/openfsd")" = "$(bin_version)" ] && ! cmp -s "$d/openfsd" "$BIN" && same=1
    rm -rf "$(dirname "$d")"
    if [ $same = 1 ]; then bundle_install "$b" && update_repaired; return; fi
    UPDATE_FORCE=0 update_apply "$b"
}
# ins_elevate ARG...: the installer as a whole as root, so that sudo asks once and nothing is half readable. It may have
# come through a pipe, so what goes on is a copy of the functions in memory.
ins_elevate() {
    local d v keep=''
    [ "$(id -u)" = 0 ] && return 0
    have sudo || die "run this as root (sudo is not installed)"
    { [ -t 2 ] || sudo -n true 2>/dev/null; } || die "this needs root: use | sudo bash, or run it as root"
    d=$(mktemp -d /tmp/openfsd-installer.XXXXXX) || die "cannot write to /tmp"
    { echo 'shopt -s extglob'; declare -f; } >"$d/functions" || die "cannot write to /tmp"
    for v in OPENFSD_ADMIN_PASSWORD OPENFSD_NO_IP_LOOKUP OPENFSD_REPO OPENFSD_REF OPENFSD_BUILD_FALLBACK OPENFSD_TEST_AT PGPASSWORD; do
        [ -z "${!v:-}" ] || keep+=,$v
    done
    # shellcheck disable=SC2016 # for the other bash
    exec sudo ${keep:+"--preserve-env=${keep#,}"} -- bash -c 'd=$1; shift; . "$d/functions"; rm -rf "$d"; main install "$@"' bash "$d" "$@"
}
# What stops an installation, in words, and what to do. Nothing was changed by then.
ins_failed() {
    ui_stop
    setup_why
    installed || as_root rm -rf "$CACHE"
    die "$SETUP_WHY Nothing was changed.$([ -z "$I_BUNDLE$I_SOURCE$I_REF" ] && echo " Without a connection to GitHub, bring openfsd-linux-$ARCH.tar.gz of a release here and add: --bundle FILE") (Details: $RUN_LOG)"
}
ins_name() {
    local n=${I_NAME:-$(cat "$ETC/node-name" 2>/dev/null)}
    n=${n:-$(hostname -s)}
    printf '%s\n' "$n" | as_root tee "$ETC/node-name" >/dev/null
}

# This script may be newer than the release it downloaded (the one-line command takes it from a branch), and the two
# are made for each other: the release's own installer goes on, with the same options.
ins_hand_over() { # ARG...
    local b d v
    b=$(cat "$RUN/bundle" 2>/dev/null)
    [ -z "$I_BUNDLE$I_SOURCE$I_REF" ] && [ -n "$b" ] && [ -z "${OPENFSDCTL_HANDED_OVER:-}" ] || return 0
    d=$(mktemp -d /tmp/openfsd-installer.XXXXXX) || return 0
    if as_root tar -xzOf "$b" openfsd/install.sh >"$d/install.sh" && bash -n "$d/install.sh" 2>/dev/null; then
        v=$(sed -n 's/^    CTL_VERSION="\(.*\)".*/\1/p' "$d/install.sh")
        if [ "$v" != "$CTL_VERSION" ]; then
            ui_stop
            ins_fits "$d/install.sh" "${v:-this release}" "$@" || { rm -rf "$d"; die "nothing was changed"; }
            log "going on with the installer of openfsd ${v:-this release}"
            export OPENFSDCTL_HANDED_OVER=$d RUN_LOG
            run_clean
            exec bash "$d/install.sh" install "$@" --bundle "$b"
        fi
    fi
    rm -rf "$d"
}
# Can the installer in FILE, of release VERSION, do what is asked of it here? Says what it cannot.
ins_fits() { # FILE VERSION ARG...
    local f=$1 v=$2 a known
    shift 2
    known=$(sed -n '/^cmd_install() {/,/^}/p' "$f")
    for a in "$@"; do
        case $a in --*) ;; *) continue ;; esac
        grep -qE -- "^ *([a-z-]+ \| )*$a( \| [a-z-]+)*\)" <<<"$known" && continue
        log "openfsd $v does not have $a yet; it comes with a later release"
        return 1
    done
    # the first installers could lose an older server's accounts when something went wrong half-way
    grep -q '^legacy_settle()' "$f" && return 0
    legacy_scan
    [ "$LG_N" = 0 ] && [ -z "${W_MIGRATE_ARG:-}" ] && return 0
    log "an older openfsd server is on this machine (${LG["0|title"]:-$W_MIGRATE_ARG}), and openfsd $v, the newest release, cannot move it over safely yet. The next release can: run this command again when it is out"
    return 1
}
cmd_install() {
    local nostart=0 noconsole=0 nohttps=0 answers=0 host='' e was
    local -a given=("$@")
    # the copy we were started from is not needed any more: bash has read all of it
    case ${OPENFSDCTL_HANDED_OVER:-} in /tmp/openfsd-installer.*) rm -rf "$OPENFSDCTL_HANDED_OVER" ;; esac
    I_BUNDLE='' I_SOURCE='' I_REF='' I_VERSION='' I_NAME='' I_CHANNEL=''
    val() { need_val "$@"; e=$("$3" "$2") || { e=${e%.}; bad_use "$1 $2: ${e,}"; }; } # OPTION VALUE VALIDATOR
    # everything is checked before anything is changed
    while [ $# -gt 0 ]; do
        case $1 in --yes | -y | --bundle | --source | --from-source | --version | --channel | --name | --no-start | --no-console) ;; *) answers=1 ;; esac
        case $1 in
        --yes | -y) ASSUME_YES=1 ;;
        --bundle) need_val "$@"; I_BUNDLE=$2; shift ;;
        --source) need_val "$@"; if [ -d "$2" ]; then I_SOURCE=$2; else I_REF=$2; fi; shift ;;
        --from-source) I_REF=$REF ;;
        --version) need_val "$@"; I_VERSION=v${2#v}; ver_is_release "$I_VERSION" || bad_use "--version $2: a version such as v2.0.0"; shift ;;
        --channel) need_val "$@"; ch_valid "$2" || bad_use "--channel takes stable, beta or dev"; I_CHANNEL=$2; shift ;;
        --name) val "$1" "${2:-}" v_name; I_NAME=$2; shift ;;
        --host) val "$1" "${2:-}" v_host; host=$(norm_host "$2"); shift ;;
        --domain) val "$1" "${2:-}" v_domain; W_DOMAIN=$(norm_host "$2"); shift ;;
        --no-https) nohttps=1 ;;
        --web-port) val "$1" "${2:-}" v_port; W_WEB=:$((10#$2)); shift ;;
        --client-port) val "$1" "${2:-}" v_port; W_V2=0.0.0.0:$((10#$2)); shift ;;
        --server-name) val "$1" "${2:-}" v_name; W_NAME=$(trim "$2"); shift ;;
        --location) val "$1" "${2:-}" v_name; W_LOCATION=$(trim "$2"); shift ;;
        --legacy-fsd) W_LEGACY=1 ;;
        --no-legacy-fsd) W_LEGACY=0 ;;
        --demo) val "$1" "${2:-}" v_demo; W_DEMO=$((10#$2)); shift ;;
        --migrate) need_val "$@"; W_MIGRATE_ARG=$2; shift ;;
        --fresh) W_FRESH=1 ;;
        --no-firewall) W_FIREWALL=0 ;;
        --no-auto-update) W_AUTOUPD=0 ;;
        --no-backups) W_BACKUPS=0 ;;
        --no-start) nostart=1 ;;
        --no-console) noconsole=1 ;;
        -*) bad_use "unknown option: $1" ;;
        *) bad_use "unknown argument: $1" ;;
        esac
        shift
    done
    [ -z "$I_BUNDLE" ] || [ -f "$I_BUNDLE" ] || wrong "there is no file $I_BUNDLE; nothing was changed"
    [ -z "$I_SOURCE" ] || { [ -f "$I_SOURCE/Makefile" ] && [ -f "$I_SOURCE/install.sh" ]; } || wrong "$I_SOURCE does not have openfsd's source; nothing was changed"
    case $I_REF in /* | ./* | ../*) wrong "there is no folder $I_REF; nothing was changed" ;; esac
    [ "${W_FRESH:-0}" = 0 ] || [ -z "${W_MIGRATE_ARG:-}" ] || bad_use "--fresh and --migrate do not go together"
    if [ -n "${W_DOMAIN:-}" ]; then W_HOST=${host:-$W_DOMAIN} W_HTTPS=caddy; elif [ -n "$host" ]; then W_HOST=$host; fi
    [ $nohttps = 0 ] || W_HTTPS=none
    W_ADMIN_PW=${W_ADMIN_PW:-${OPENFSD_ADMIN_PASSWORD:-}}
    e=$(v_pw_opt "$W_ADMIN_PW") || die "OPENFSD_ADMIN_PASSWORD: ${e%.}; nothing was changed"
    if [ "$OS" != Linux ]; then
        cat <<MSG
This installer sets up Linux servers. On $OS:
  - Docker:      docker compose up -d   (in a checkout of $REPO)
  - From source: make && ./openfsd       (see docs/install.md)
  - The openfsd client: https://github.com/$REPO/releases
MSG
        return 1
    fi
    [ "$HAS_SYSTEMD" = 1 ] || log "warning: no systemd: openfsd is installed but not run as a service"
    ins_elevate "${given[@]}"
    ui_open || true
    [ "$noconsole" = 1 ] && UI_TTY=0
    run_dir
    RUN_LOG=${RUN_LOG:-$(mktemp /tmp/openfsd-install.XXXXXX)}
    STOP_NOTE="Stopped. Nothing was changed."
    [ "$UI_TTY" = 1 ] && ui_start

    if installed && [ -z "$I_BUNDLE$I_SOURCE$I_REF$I_VERSION" ] && [ "$nostart$answers" = 00 ] && [ "$UI_TTY" = 1 ] && ! went_back; then
        menu_reset
        was=$(bin_version)
        [ -n "$was" ] || menu_add repair "Install openfsd again" "The accounts and the settings stay."
        menu_add console "Open the console" "Manage this server."
        [ -z "$was" ] || menu_add update "Update openfsd" "Look for a newer release and install it. If the server does not run well with it, the version before comes back."
        menu_add setup "Run the setup again" "Name, address, HTTPS and more, starting from how it is set up now."
        menu_add quit "Quit"
        ui_menu "openfsd is already installed" "$([ -n "$was" ] && echo "This machine runs openfsd $was." || echo "Its program is damaged: it does not start.")" "$([ -n "$was" ] && echo console || echo repair)" || { ui_stop; return 0; }
        case $REPLY_KEY in
        repair) ;;
        console) ui_stop; console; return ;;
        update) ui_stop; cmd_update; return ;;
        setup) cmd_setup; return ;;
        *) ui_stop; return 0 ;;
        esac
    fi

    steps_reset
    step_add "Install the tools it needs (curl, jq)" ins_tools
    if [ -n "$I_SOURCE$I_REF" ]; then step_add "Build openfsd from source (${I_SOURCE:-$I_REF})" ins_get_bundle
    elif [ -n "$I_BUNDLE" ]; then step_add "Check the bundle $(basename "$I_BUNDLE")" ins_get_bundle
    elif [ -z "$I_VERSION" ] && installed && [ -z "$(bin_version)" ]; then step_add "Download openfsd again: the program here is damaged" ins_get_bundle
    elif [ -z "$I_VERSION" ] && installed; then step_add "Look for a newer openfsd than $(bin_version)" ins_get_bundle
    else step_add "Download openfsd ${I_VERSION:-(latest release)} for $ARCH and check it" ins_get_bundle; fi
    if ! steps_run "Installing openfsd" "On $OS_NAME ($ARCH)."; then
        [ "$(cat "$RUN/why" 2>/dev/null)" = none ] && ! installed || ins_failed
        # there is no release for this kind of processor: it can be built here
        if [ "$UI_TTY" = 1 ]; then
            ui_confirm "No release to download" "There is no openfsd release for this kind of machine (linux-$ARCH) yet. It can be built from source here: that needs a C compiler (installed if it is missing) and takes a few minutes." yes "Build from source" "Quit" || { ui_stop; echo "Nothing was changed."; return 1; }
        else
            [ "${OPENFSD_BUILD_FALLBACK:-1}" = 1 ] || ins_failed
        fi
        I_REF=$REF
        steps_reset
        step_add "Build openfsd from source ($REF)" ins_get_bundle
        steps_run "Installing openfsd" "Building from source." || ins_failed
    fi
    ins_hand_over "${given[@]}"
    steps_reset
    if [ -e "$RUN/keep" ]; then
        [ "$UI_TTY" = 1 ] || log "$(cat "$RUN/keep")"
        STOP_NOTE="Stopped. Nothing was changed."
    elif installed && [ "$nostart" = 0 ] && was=$(bin_version) && [ -n "$was" ] && health; then
        step_add "Back up and put the new version in place" ins_update
        STOP_NOTE="Stopped. Nothing was changed." STOP_WAS=$was
    else
        step_add "Install the server and its service" ins_install
        STOP_NOTE="Stopped in the middle of the installation. Run it again to finish it."
    fi
    step_add "Name this machine" ins_name
    INS_OPEN=1
    steps_run "Installing openfsd" "On $OS_NAME ($ARCH)." || { ui_stop; setup_why; die "the installation did not work out. $SETUP_WHY Run it again when the cause is fixed. (Details: $RUN_LOG)"; }
    INS_OPEN=0 STOP_WAS=''
    if [ "$nostart" = 1 ]; then ui_stop; [ -e "$RUN/keep" ] || log "installed (not started)"; return 0; fi

    if [ "$UI_TTY" = 1 ]; then
        if is_set_up; then STOP_NOTE="Stopped. The settings were not changed."; else STOP_NOTE="Stopped. openfsd is installed, but not set up yet. To go on: sudo openfsdctl setup"; fi
        setup_run welcome
        case $? in
        0) ui_stop; setup_summary_text ;;
        1)
            ui_stop
            # the older one may be a service of our name: running, it is still not ours
            if [ "$LG_N" != 0 ] && { unit_taken || ! systemctl is-active -q openfsd 2>/dev/null; }; then echo "The older server was not touched."; fi
            if is_set_up; then echo "Nothing was changed in the settings."; else echo "openfsd is installed, but not started. To go on: sudo openfsdctl setup"; fi
            ;;
        *) ui_stop; setup_failed_text; return 1 ;;
        esac
    else
        W_PUB=$(public_ip) W_LAN=$(primary_ip)
        setup_read
        legacy_choose
        wiz_defaults "$W_PUB"
        setup_apply || { setup_failed_text >&2; exit 1; }
        setup_summary_text
    fi
}
v_demo() { validate OPENFSD_DEMO_PILOTS "$1"; }

# Without questions (--yes): the one older server on this machine is replaced, unless --fresh says not to or this
# server has accounts of its own already.
legacy_choose() {
    local n found=()
    W_MIGRATE=''
    [ "${W_FRESH:-0}" = 1 ] && return 0
    legacy_scan
    if [ -n "${W_MIGRATE_ARG:-}" ]; then
        legacy_pick "$W_MIGRATE_ARG" || die "nothing was changed"
        W_MIGRATE=$REPLY
    else
        own_db_exists && ! went_back && return 0
        for ((n = 0; n < LG_N; n++)); do
            [ "${LG["$n|src"]}" = none ] && continue
            if [ -n "${LG["$n|parts"]:-}" ]; then found+=("$n"); else log "an older server's database is at ${LG["$n|db"]}; to use it: --migrate ${LG["$n|db"]}"; fi
        done
        if [ ${#found[@]} -gt 1 ]; then
            for n in "${found[@]}"; do log "  ${LG["$n|title"]}: ${LG["$n|db"]:-${LG["$n|src"]}}"; done
            die "more than one older openfsd server is on this machine. Say which to replace with --migrate DATABASE, or none with --fresh; nothing was changed"
        fi
        [ ${#found[@]} = 1 ] || return 0
        W_MIGRATE=${found[0]}
    fi
    legacy_look "$W_MIGRATE" || die "cannot read the data of ${LG["$W_MIGRATE|title"]} (see $RUN_LOG); nothing was changed"
    log "moving over from ${LG["$W_MIGRATE|title"]}: ${LG["$W_MIGRATE|accounts"]} accounts"
}

# migrate-legacy [DATABASE]: replace this server's accounts and settings with an older server's
cmd_migrate_legacy() { # [DATABASE]
    local n i k
    case ${1:-} in -*) bad_use "unknown option: $1" ;; esac
    [ $# -le 1 ] || bad_use "one DATABASE, please"
    need_root
    installed || die "install the new server first: openfsdctl install (it finds the older one by itself)"
    run_dir
    log_start
    update_lock 60 || die "$UPDATE_BUSY"
    root_fn legacy_settle || die "see above; nothing new was started"
    legacy_scan
    if [ -n "${1:-}" ]; then
        legacy_pick "$1" || die "nothing was changed"
        n=$REPLY
    else
        n=''
        for ((i = 0; i < LG_N; i++)); do
            [ "${LG["$i|src"]}" = none ] && continue
            [ -z "$n" ] || die "more than one older server is here: give the path of the database to bring over"
            n=$i
        done
        [ -n "$n" ] || die "no older openfsd server found; give the path of its database"
    fi
    legacy_look "$n" || die "cannot read it (see $RUN_LOG); nothing was changed"
    # name, address and everything else come from the old server or stay as they are here
    W_MIGRATE=$n W_HTTPS=keep W_DOMAIN='' W_WEB=$(http_addr)
    W_NAME=${LG["$n|ident"]:-} W_LOCATION=${LG["$n|location"]:-}
    W_HOST=$(env_or OPENFSD_V2_PUBLIC_HOST "${LG["$n|host"]:-}")
    if env_get OPENFSD_FSD_LEGACY >/dev/null 2>&1; then W_FSD=$(env_get OPENFSD_FSD_LEGACY); else W_FSD=${LG["$n|fsd"]:-0.0.0.0:6809}; fi
    W_LEGACY=1
    [ "$W_FSD" = off ] && W_LEGACY=0
    rm -f "$RUN/old-stopped"
    trap 'exit 130' PIPE
    steps_reset
    step_add "Try it with a copy" sa_old_try "$n"
    step_add "Check that the ports are free" ports_free "$n"
    step_add "Stop this server and the old one" root_fn legacy_stop "$n"
    step_add "Bring over ${LG["$n|accounts"]} accounts and the settings" sa_old_import "$n"
    step_add "Start openfsd" cml_start
    step_add "Check that it answers" sa_answers
    step_add "Keep the old server from starting again" sa_old_retire
    if steps_run "Moving over" "From ${LG["$n|title"]}"; then
        k=$(old_port_note)
        [ -z "$k" ] || log "$k"
        return 0
    fi
    move_failed
    return 1
}
cml_start() {
    root_fn keep_files "$ENVF" "$CONF" || return 1
    env_get OPENFSD_FSD_LEGACY >/dev/null 2>&1 || cfg_set OPENFSD_FSD_LEGACY "$W_FSD" || return 1
    cmd_firewall
    sa_start
}

# legacy-rollback: the older server runs again, this one stops
cmd_legacy_rollback() { # [--yes]
    local a
    for a in "$@"; do case $a in --yes | -y) ASSUME_YES=1 ;; *) bad_use "unknown argument: $a" ;; esac; done
    need_root
    run_dir
    as_root test -f "$OLDD/parts" || die "no older server was replaced on this machine (or it is back already)"
    if [ "${ASSUME_YES:-0}" != 1 ] && { exec 4<>/dev/tty; } 2>/dev/null; then
        printf 'Stop the new openfsd and start the old one again (%s)?\nEveryone online is disconnected. Accounts and passwords changed since the move stay with the new server. [y/N] ' "$(as_root cat "$OLDD/title")" >&4
        read -r a <&4
        exec 4>&-
        case $a in y* | Y*) ;; *) echo "Nothing was changed."; return 1 ;; esac
    fi
    update_lock 60 || die "$UPDATE_BUSY"
    if root_fn legacy_unfinished; then root_fn legacy_settle; return; fi
    root_fn legacy_back || return 1
    log "the new server is stopped; its accounts and settings stay in $DATA. To move again: sudo openfsdctl install"
}

cmd_auto_update_config() { # what automatic updates do; with arguments, changes it (all of them are looked at first)
    local why k v
    local -a sets=()
    while [ $# -gt 0 ]; do
        case $1 in
        on | off) sets+=("AUTO_UPDATE=$1") ;;
        --channel) need_val "$@"; why=$(v_channel "$2") || bad_use "--channel takes $why"; sets+=("CHANNEL=$2"); shift ;;
        --window) need_val "$@"; why=$(v_window "$2") || bad_use "--window takes $why"; sets+=("WINDOW=$2"); shift ;;
        --soak) need_val "$@"; why=$(v_soak "$2") || bad_use "--soak takes $why"; sets+=("SOAK_HOURS=$2"); shift ;;
        --stagger) need_val "$@"; why=$(v_stagger "$2") || bad_use "--stagger takes $why"; sets+=("STAGGER_MIN=$2"); shift ;;
        *) bad_use "unknown argument: $1" ;;
        esac
        shift
    done
    for v in "${sets[@]}"; do upd_conf "${v%%=*}" "${v#*=}" || return 1; done
    [ ${#sets[@]} = 0 ] || cmd_auto_update_units
    update_settings
    if [ ! -t 1 ]; then # one line for scripts
        printf 'auto_update=%s channel=%s window=%s soak_hours=%s stagger_min=%s\n' "$(conf_or AUTO_UPDATE on)" "$U_CHANNEL" "$U_WINDOW" "$U_SOAK" "$U_STAGGER"
        return
    fi
    if [ "$(conf_or AUTO_UPDATE on)" = on ]; then
        printf '%sAutomatic updates are on.%s\n\n' "$C_B" "$C_0"
    else
        printf '%sAutomatic updates are off.%s\nThis server only looks for releases, every hour.\nTo turn them on: sudo openfsdctl auto-update on\n\n' "$C_B" "$C_0"
    fi
    case $U_CHANNEL in stable) v="releases only" ;; beta) v="release candidates too" ;; *) v="every development build too" ;; esac
    st_row Channel "$U_CHANNEL: $v"
    st_row When "$([ "$U_WINDOW" = any ] && echo "at any time" || echo "between these hours: $U_WINDOW, this machine's time")"
    st_row Waits "$U_SOAK h after a release is published$([ "$(fleet_count)" -gt 1 ] && echo ", and $U_STAGGER min between the servers of the network")"
    v=$(epoch "$(conf_or LAST_CHECK "")") && st_row "Last look" "$(when "$v")"
    v=$(conf_or UPDATE_STATUS "")
    k=$(upd_undone)
    [ -z "$v" ] || [ "$v" = "$k" ] || st_row Result "$v"
    [ -z "$k" ] || st_row Undone "$k" "$C_WARN"
    [ -z "$U_NOTE" ] || st_row Note "${U_NOTE#. }"
    printf '\nTo change it: openfsdctl help auto-update\n'
}

fleet_known() { # NAME: a server of the network, or the end
    [ -n "$1" ] || bad_use "which server? openfsdctl fleet list shows them"
    [ -z "$(fleet_field "$1" 1)" ] || return 0
    fleet_need
    wrong "there is no server $1 in the network. There are: $(fleet_names | paste -sd, - | sed 's/,/, /g')"
}
fleet_need() { # a network to manage
    [ "$(fleet_count)" = 0 ] || return 0
    installed && die "no servers were added to this one yet. How to add one: openfsdctl help fleet"
    die "this machine knows no network yet. Get its list of servers from any of them: openfsdctl fleet connect root@SERVER"
}
fleet_table() { # list|status
    local n w kind
    if [ "$1" = list ]; then
        fleet_nodes | awk -F'\t' 'BEGIN{f="%-16s %-26s %-8s %-24s %-6s %s\n"; printf f,"NAME","SSH","ROLE","ADDRESS","NUMBER","MEMBER"} {printf f,$1,$2,$3,$4,$5,$7=="-"?"-":$7" ("$8")"}'
        return
    fi
    fleet_refresh
    printf '%-16s %-8s %-16s %-8s %s\n' NAME ROLE VERSION CLIENTS STATUS
    for n in $(fleet_names); do
        fleet_state "$n"
        case $NS_KIND in ok) kind=$C_OK ;; warn) kind=$C_WARN ;; *) kind=$C_ERR ;; esac
        printf '%-16s %-8s %-16s %-8s %s\n' "$n" "$(fleet_field "$n" 3)" "$(fleet_fact "$n" version)" "$NS_CLIENTS" "$kind$NS_WORD$C_0"
    done
    w=$(fleet_problems)
    [ -z "$w" ] || printf '\n%s\n' "$w"
    [ -z "$w" ]
}
fleet_json() { # one object for each server
    local n
    fleet_refresh
    for n in $(fleet_names); do
        fleet_state "$n"
        jq -n --arg name "$n" --arg ssh "$(fleet_field "$n" 2)" --arg role "$(fleet_field "$n" 3)" --arg host "$(fleet_field "$n" 4)" \
            --arg number "$(fleet_field "$n" 5)" --arg region "$(fleet_field "$n" 6)" --arg member "$(fleet_field "$n" 7)" \
            --arg away "$(fleet_fact "$n" unreachable)" --arg kind "$NS_KIND" --arg word "$NS_WORD" --arg why "$NS_WHY" \
            --arg version "$(fleet_fact "$n" version)" --arg clients "$NS_CLIENTS" --arg leader "$(fleet_fact "$n" cluster_leader)" --arg seen "$(fleet_fact "$n" seen)" '
            def num: if . == "" then null else (tonumber? // null) end; def text: if . == "" then null else . end;
            {name: $name, ssh: $ssh, role: $role, address: ($host | text), number: ($number | num), region: ($region | text), member: ($member | num),
             reachable: ($away != "1"), healthy: ($kind == "ok"), status: $word, problem: ($why | text), version: ($version | text), clients: ($clients | num),
             leads: ($member != "" and $leader == $member and $away != "1"), last_answer: ($seen | num)}'
    done | jq -s .
}
# What needs somebody's attention, a line for each: servers that are not well, two with the same number, two lists.
fleet_ghosts() { # "ID IP:PORT CONNECTED" of members of the core that the list does not have, as the one that leads sees them
    local n l id addr up
    for n in $(fleet_members); do
        l=$(fleet_fact "$n" cluster_leader)
        [ "$(fleet_fact "$n" unreachable)" != 1 ] && [ -n "$l" ] && [ "$l" = "$(fleet_field "$n" 7)" ] || continue
        while IFS='=' read -r id addr up; do
            [ -z "$id" ] || [ -n "$(fleet_nodes | awk -F'\t' -v i="$id" '$7==i')" ] || printf '%s %s %s\n' "$id" "${addr:--}" "$up"
        done < <(fleet_fact "$n" cluster_members | tr ',' '\n'; echo)
        return
    done
}
ghost_text() { # ID IP:PORT CONNECTED
    printf 'The core counts a member %s at %s that is not in the list of servers: adding it was cut short. ' "$1" "$2"
    if [ "$3" = true ]; then printf 'Add it again, which finishes it: openfsdctl fleet add USER@%s --role voter\n' "${2%:*}"; else printf 'It does not run. To take it out: openfsdctl fleet sync\n'; fi
}
fleet_problems() {
    local n num other
    for n in $(fleet_names); do
        fleet_state "$n"
        case $NS_KIND in ok | '') ;; *) printf '%s: %s\n' "$n" "${NS_WHY:-$NS_WORD}" ;; esac
    done
    while IFS=$'\t' read -r num n other; do
        printf '%s and %s have the same edge number, %s: the core lets only one of them in. Repair it with: openfsdctl fleet sync\n' "$other" "$n" "$num"
    done < <(fleet_clashes)
    while read -r n num other; do ghost_text "$n" "$num" "$other"; done < <(fleet_ghosts)
    for n in $(fleet_names); do
        [ "$(fleet_fact "$n" cluster_cut)" != 1 ] || printf 'Making the core redundant was cut short on %s. Finish it there: openfsdctl fleet make-group. Or go back to one server: openfsdctl fleet make-group --cancel\n' "$n"
    done
    fleet_same_list || printf 'The servers do not have the same list of the network. Repair it with: openfsdctl fleet sync\n'
}
fleet_same_list() {
    local n s sum
    s=$(fleet_serial) sum=$(fleet_sum)
    for n in $(fleet_names); do
        [ "$(fleet_fact "$n" unreachable)" = 1 ] || [ -z "$(fleet_fact "$n" fleet_sum)" ] && continue
        [ "$(fleet_fact "$n" fleet_serial) $(fleet_fact "$n" fleet_sum)" = "$s $sum" ] || return 1
    done
}

# target_look TARGET: log in, and find out what is there (TF). On the command line; the console does it beside the screen.
target_look() {
    fs_connect "$1" || return 1
    log "looking at $1"
    target_ask "$1" >"$RUN/look" 2>"$RUN/look.err" </dev/null
    facts_target <"$RUN/look" || { log "cannot look at $1: $(tail -n 1 "$RUN/look.err")"; return 1; }
}
# The address clients use for the machine in TF: what is used for SSH, unless that is a private address or a nickname.
target_host() { # TARGET
    local h=${1#*@}
    case $h in *:*:*) ;; *:*) h=${h%:*} ;; esac
    if is_ip "$h" && ! is_private_ip "$h"; then printf '%s' "$h"; return; fi
    case $h in *.*[A-Za-z]) printf '%s' "$h"; return ;; esac
    # a network inside a private one: its core has a private address as well
    if [ -n "${TF[primary_ip]:-}" ] && is_private_ip "$(fleet_nodes | awk -F'\t' '$3=="all" || $3=="core"{print $4; exit}')"; then printf '%s' "${TF[primary_ip]}"; return; fi
    if [ -n "${TF[public_ip]:-}" ] && ! is_private_ip "${TF[public_ip]}"; then printf '%s' "${TF[public_ip]}"; else printf '%s' "${TF[primary_ip]:-$h}"; fi
}
# IP:PORT where the other core members reach the machine in TF: its private address when the core has private ones too.
target_caddr() {
    local ip=${TF[primary_ip]:-} other
    other=$(fleet_nodes | awk -F'\t' '$9!="-" && $9!=""{print $9; exit}')
    if is_private_ip "$ip" && ! is_private_ip "${other:-$(primary_ip)}" && [ -n "${TF[public_ip]:-}" ]; then ip=${TF[public_ip]}; fi
    printf '%s:%s' "$ip" "$CLUSTER_PORT"
}
cmd_fleet_add() { # USER@HOST [--name N] [--role R] [--host ADDRESS] [--region G] [--cluster-addr IP:PORT] [--replace] [--yes]
    local t='' name='' role=edge host='' region='' caddr='' why replace=0 force=0
    while [ $# -gt 0 ]; do
        case $1 in
        --name) need_val "$@"; name=$2; shift ;;
        --role) need_val "$@"; role=$2; shift ;;
        --host) need_val "$@"; host=$2; shift ;;
        --region) need_val "$@"; region=$2; shift ;;
        --cluster-addr) need_val "$@"; caddr=$2; shift ;;
        --replace) replace=1 ;;
        --force) force=1 ;;
        --yes | -y) ASSUME_YES=1 ;;
        -*) bad_use "unknown option: $1" ;;
        *) [ -z "$t" ] || bad_use "unknown argument: $1"; t=$1 ;;
        esac
        shift
    done
    [ -n "$t" ] || bad_use "which server? USER@HOST, as you would give it to ssh"
    why=$(v_ssh "$t") || bad_use "$t is not a server to log in to: it takes $why"
    case $role in
    edge | relay) [ -z "$caddr" ] || bad_use "--cluster-addr is for members of the core (voter, witness, spare), not for a $role" ;;
    voter | witness | spare)
        [ -z "$region" ] || bad_use "--region is for edges and relays, not for a $role"
        [ -z "$caddr" ] || why=$(v_caddr "$caddr") || bad_use "--cluster-addr takes $why"
        fleet_has_cluster || die "the core is one server, so it has no members yet. Make it redundant first: openfsdctl fleet make-group"
        ;;
    *) bad_use "--role takes edge, relay, voter, witness or spare" ;;
    esac
    [ -z "$region" ] || why=$(v_region "$region") || bad_use "--region takes $why"
    [ -z "$host" ] || why=$(validate OPENFSD_V2_PUBLIC_HOST "$host") || bad_use "--host takes $why"
    [ -z "$name" ] || why=$(v_node "$name") || bad_use "--name takes $why"
    [ -z "$name" ] || [ -z "$(fleet_field "$name" 1)" ] || wrong "there is a server $name in the network already"
    installed || fleet_need
    run_dir
    fleet_ensure_self
    fleet_newest || return 1
    target_look "$t" || return 1
    name=${name:-$(free_name)}
    fleet_vet "$name" "$role" || die "$VET_NO"
    if [ -n "$VET_ASK" ] && [ $replace = 0 ]; then
        echo "$VET_ASK" >&2
        # --yes alone does not mean this
        [ "${ASSUME_YES:-0}" = 0 ] && [ -t 0 ] && [ -t 2 ] || die "nothing was changed. To take that machine all the same: --replace"
        ask_first "Take that machine all the same?"
    fi
    host=${host:-$(target_host "$t")}
    case $role in voter | witness | spare) caddr=${caddr:-$(target_caddr)} ;; esac
    fleet_add_ask "$role"
    CORE_FORCE=''
    if [ -n "$FLEET_ASK" ]; then
        if [ $force = 0 ]; then
            echo "$FLEET_ASK" >&2
            [ "${ASSUME_YES:-0}" = 0 ] && [ -t 0 ] && [ -t 2 ] || die "nothing was changed. To do it all the same: --force"
            ask_first "Add it all the same?"
        fi
        CORE_FORCE=1
    fi
    log "$name: $role at $host${region:+, region $region}${caddr:+, for the other core servers $caddr}"
    fleet_add "$t" "$name" "$role" "$host" "$region" "$caddr" || return 1
    echo "$ROLL_SAID"
}
v_region() { case $1 in *[!A-Za-z0-9._-]*) echo "a short word such as eu or us-east"; return 1 ;; esac; [ ${#1} -le 31 ] || { echo "31 characters at most"; return 1; }; }
cmd_fleet_group() { # [--id ID] [--addr IP:PORT] SSH2 NAME2 IP2:PORT HOST2 SSH3 NAME3 IP3:PORT HOST3 [voter|witness], or SSH2 SSH3 [voter|witness]
    local id='' addr='' a t2 n2 a2 h2 t3 n3 a3 h3 r3 mark replace=0 cancel=0
    local -a rest=()
    while [ $# -gt 0 ]; do
        case $1 in
        --id) need_val "$@"; id=$2; shift ;;
        --addr) need_val "$@"; addr=$2; shift ;;
        --replace) replace=1 ;;
        --cancel) cancel=1 ;;
        --yes | -y) ASSUME_YES=1 ;;
        -*) bad_use "unknown option: $1" ;;
        *) rest+=("$1") ;;
        esac
        shift
    done
    set -- "${rest[@]}"
    if [ $cancel = 1 ]; then
        no_args "$@"
        group_cut || die "there is nothing to cancel: no try to make the core redundant was cut short on this server"
        run_dir
        ask_first "$(group_back_text) Go back to one server?" if-asked
        fleet_group_cancel || return 1
        echo "$ROLL_SAID"
        return
    fi
    if group_cut && group_works; then
        for a in "${1:-}" "$(if [ $# -gt 3 ]; then printf '%s' "$5"; else printf '%s' "${2:-}"; fi)"; do
            [ -z "$a" ] || [ "$a" = "${GP[2]}" ] || [ "$a" = "${GP[6]}" ] || die "the last try was cut short, but its group with ${GP[3]} (${GP[2]}) and ${GP[7]} (${GP[6]}) works. To keep it: openfsdctl fleet make-group, without any servers. To go back to one server: openfsdctl fleet make-group --cancel"
        done
        ask_first "The last try was cut short, but the group with ${GP[3]} and ${GP[7]} works. Keep it, and do what is left?$(edges_text)" if-asked
        fleet_group_finish || return 1
        echo "$ROLL_SAID"
        return
    fi
    # cut short before the group worked: the same servers once more
    if [ $# = 0 ] && group_cut && { run_dir; group_plan_read; }; then set -- "${GP[@]:2:9}"; replace=1; fi # (whether to take them was asked then)
    case $# in
    2 | 3) t2=$1 n2='' a2='' h2='' t3=$2 n3='' a3='' h3='' r3=${3:-voter} ;;
    8 | 9) t2=$1 n2=$2 a2=$3 h2=$4 t3=$5 n3=$6 a3=$7 h3=$8 r3=${9:-voter} ;;
    *) bad_use "make-group takes USER@HOST of two more servers. With names and addresses of your own: SSH NAME IP:PORT HOST for the second server, and the same for the third" ;;
    esac
    for a in "$addr" "$a2" "$a3"; do [ -z "$a" ] || v_caddr "$a" >/dev/null || bad_use "make-group: \"$a\" is not an address and port such as 10.0.0.5:$CLUSTER_PORT"; done
    case $r3 in voter | witness) ;; *) bad_use "the third server is a voter or a witness, not \"$r3\"" ;; esac
    [ -z "$id" ] || a=$(v_node "$id") || bad_use "--id takes $a"
    fleet_group_may || die "$FLEET_NO"
    run_dir
    fleet_ensure_self
    fleet_newest || return 1
    addr=${addr:-$(primary_ip):$CLUSTER_PORT}
    target_look "$t2" || return 1
    n2=${n2:-${TF[hostname]%%.*}} a2=${a2:-$(target_caddr)} h2=${h2:-$(target_host "$t2")} mark=${TF[mark]:-}
    fleet_vet "$n2" voter || die "$t2: $VET_NO"
    [ -z "$VET_ASK" ] || [ $replace = 1 ] || die "$t2: $VET_ASK To take it all the same: --replace"
    target_look "$t3" || return 1
    n3=${n3:-${TF[hostname]%%.*}} a3=${a3:-$(target_caddr)} h3=${h3:-$(target_host "$t3")}
    [ "$mark" != "${TF[mark]:-}" ] || die "$t2 and $t3 are the same machine: a group needs three"
    [ "$n2" != "$n3" ] || [ $# -gt 3 ] || n3=$n3-2 # cloud images: every machine is called debian
    [ "$n2" != "$n3" ] || die "both servers are called $n2: give them different names"
    fleet_vet "$n3" "$r3" || die "$t3: $VET_NO"
    [ -z "$VET_ASK" ] || [ $replace = 1 ] || die "$t3: $VET_ASK To take it all the same: --replace"
    id=${id:-$(group_id)}
    printf 'Group %s: %s (%s), %s (%s) and %s (%s, %s).\n' "$id" "$(fleet_self)" "$addr" "$n2" "$a2" "$n3" "$a3" "$r3" >&2
    ask_first "Make the core redundant with them? This server restarts once; its clients resume.$(edges_text)" if-asked
    fleet_make_group "$id" "$addr" "$t2" "$n2" "$a2" "$h2" "$t3" "$n3" "$a3" "$h3" "$r3" || return 1
    echo "$ROLL_SAID"
}
group_id() { local i; i=$(conf_or SERVER_NAME openfsd | tr 'A-Z ' 'a-z-' | tr -cd 'a-z0-9.-' | cut -c1-40); printf '%s' "${i:-openfsd}"; }
cmd_fleet_set() { # NAME=VALUE... [SERVER...] [--stdin] [--yes]
    local kv why k
    local -a pairs=() given=()
    FLEET_ONLY=()
    [ $# -gt 0 ] || bad_use "nothing to set"
    for kv in "$@"; do
        case $kv in
        --yes | -y) ASSUME_YES=1 ;;
        --stdin) while IFS= read -r k; do [ -z "$k" ] || given+=("$k"); done ;;
        -*) bad_use "unknown option: $kv" ;;
        *=*) given+=("$kv") ;;
        *) [ -n "$(fleet_field "$kv" 1)" ] || bad_use "expected NAME=VALUE, got: $kv"; FLEET_ONLY+=("$kv") ;;
        esac
    done
    for kv in "${given[@]}"; do
        case $kv in *=*) ;; *) bad_use "expected NAME=VALUE in each line" ;; esac
        setting "${kv%%=*}"
        why=$(validate "$REPLY" "${kv#*=}") || wrong "$REPLY: expected $why"
        pairs+=("$REPLY=${kv#*=}")
    done
    [ ${#pairs[@]} -gt 0 ] || bad_use "nothing to set"
    for kv in "${pairs[@]}"; do
        k=${kv%%=*}
        setting_shared "$k" || [ ${#FLEET_ONLY[@]} = 1 ] || wrong "${k#OPENFSD_} belongs to each server alone (it is not the same on two). Name the one: openfsdctl fleet set $kv SERVER"
        case $k:$(fleet_field "${FLEET_ONLY[0]:-/}" 3) in
        OPENFSD_DEMO_PILOTS:edge | OPENFSD_DEMO_PILOTS:relay | OPENFSD_DEMO_PILOTS:witness | OPENFSD_DEMO_PILOTS:core)
            [ "${kv#*=}" = 0 ] || [ -z "${kv#*=}" ] || wrong "${FLEET_ONLY[0]} has the role $(fleet_field "${FLEET_ONLY[0]}" 3), and demo traffic flies only on a core server that takes clients: $(fleet_nodes | awk -F'\t' '$3=="all"{print $1}' | paste -sd, - | sed 's/,/, /g')" ;;
        OPENFSD_SWEATBOX:edge | OPENFSD_SWEATBOX:relay | OPENFSD_SWEATBOX:witness | OPENFSD_SWEATBOX:core)
            [ "${kv#*=}" != on ] || wrong "${FLEET_ONLY[0]} has the role $(fleet_field "${FLEET_ONLY[0]}" 3), and the sweatbox runs only on a core server that takes clients: $(fleet_nodes | awk -F'\t' '$3=="all"{print $1}' | paste -sd, - | sed 's/,/, /g')" ;;
        esac
    done
    fleet_newest || return 1
    for k in "${FLEET_ONLY[@]}"; do fleet_known "$k"; done
    ask_first "Change this on ${FLEET_ONLY[*]:-every server of the network}? They restart one at a time; clients resume." if-asked
    fleet_set_all "${pairs[@]}"
    fleet_say $?
}
# Settings that make sense with the same value on every server; not addresses, files and what openfsdctl manages.
setting_shared() { # KEY
    case $1 in
    OPENFSD_V2_PUBLIC_HOST | OPENFSD_V2_LISTEN | OPENFSD_HTTP_ADDR | OPENFSD_FSD_LEGACY | OPENFSD_FSD_ADDR | OPENFSD_TRUSTED_PROXY | \
        OPENFSD_DB | OPENFSD_STORE | OPENFSD_V2_KEY | OPENFSD_LOG_FILE | OPENFSD_BACKUP_DIR | OPENFSD_FSD_WRITE_THREADS) return 1 ;;
    OPENFSD_DEMO_PILOTS | OPENFSD_DEMO_CENTER | OPENFSD_SWEATBOX) return 1 ;; # each flies its own, and an edge does not start with it
    esac
    [ "$(cat_field "$1" 2)" != - ]
}
cmd_fleet_edit() { # NAME [--ssh USER@HOST] [--host ADDRESS] [--region G] [--name NEW]
    local n='' ssh='' host='' region='' new='' why
    while [ $# -gt 0 ]; do
        case $1 in
        --ssh) need_val "$@"; ssh=$2; shift ;;
        --host) need_val "$@"; host=$2; shift ;;
        --region) [ $# -ge 2 ] || bad_use "--region needs a value ('' for none)"; region=${2:--}; shift ;;
        --name) need_val "$@"; new=$2; shift ;;
        --yes | -y) ASSUME_YES=1 ;;
        -*) bad_use "unknown option: $1" ;;
        *) [ -z "$n" ] || bad_use "unknown argument: $1"; n=$1 ;;
        esac
        shift
    done
    fleet_known "$n"
    [ -n "$ssh$host$region$new" ] || bad_use "what to change? --ssh, --host, --region or --name"
    [ -z "$ssh" ] || why=$(v_ssh "$ssh") || bad_use "--ssh takes $why"
    [ -z "$host" ] || why=$(validate OPENFSD_V2_PUBLIC_HOST "$host") || bad_use "--host takes $why"
    [ -z "$region" ] || [ "$region" = - ] || why=$(v_region "$region") || bad_use "--region takes $why"
    [ -z "$new" ] || why=$(v_node "$new") || bad_use "--name takes $why"
    [ -z "$new" ] || [ "$new" = "$n" ] || [ -z "$(fleet_field "$new" 1)" ] || wrong "there is a server $new in the network already"
    run_dir
    fleet_newest || return 1
    fleet_known "$n"
    fleet_edit "$n" "$ssh" "$host" "$region" "$new" || return 1
    echo "$ROLL_SAID"
}
cmd_fleet_connect() { # USER@HOST: this machine manages the network that server is in
    local t=$1 n key old
    [ $# = 1 ] || bad_use "which server? USER@HOST, as you would give it to ssh"
    v_ssh "$t" >/dev/null || bad_use "$t is not a server to log in to: it takes $(v_ssh "$t")"
    installed && die "this machine is a server itself, with a list of its own. Servers are added to it with: openfsdctl fleet add"
    run_dir
    fs_connect "$t" || return 1
    ssh_to "$t" "test -x $BIN && test -x $CTL" </dev/null 2>/dev/null || die "openfsd is not installed on ${t#*@}, or not with openfsdctl"
    ssh_to "$t" "grep -q '^node' $ETC/fleet.conf 2>/dev/null || OPENFSD_CTL_CALLER=1 $CTL fleet init $(printf '%q' "$t")" </dev/null >&2 || return 1
    ssh_to "$t" "cat $ETC/fleet.conf" >"$RUN/their-list" 2>/dev/null </dev/null
    grep -q '^node' "$RUN/their-list" || die "${t#*@} has no list of servers"
    old=$(fleet_network)
    if [ "$(fleet_count)" -gt 0 ] && [ "$(awk -F'\t' '$1=="network"{print $2}' "$RUN/their-list")" != "$old" ]; then
        ask_first "This machine manages the network $old. Forget its list here and take this one?"
    fi
    fleet_put <"$RUN/their-list" || return 1
    fleet_refresh
    # the address in the list may be one that only the servers can use among themselves
    key=$(ssh_to "$t" "OPENFSD_CTL_CALLER=1 $CTL key" 2>/dev/null </dev/null)
    n=$(fleet_nodes | awk -F'\t' -v k="$key" 'k!="" && $10==k{print $1; exit}')
    if [ -n "$n" ] && [ "$(fleet_fact "$n" unreachable)" = 1 ]; then
        fleet_ssh_here "$n" "$t" || return 1
        log "$n is $(fleet_field "$n" 2) in the list of servers, which does not answer from here: this computer uses $t for it"
        fleet_refresh "$n"
    fi
    printf 'This machine manages the network %s now, without openfsd running on it. Its servers:\n\n' "$(fleet_network)"
    fleet_table status
    for n in $(fleet_names); do
        [ "$(fleet_fact "$n" unreachable)" != 1 ] || { printf 'When a server has another address for this computer: openfsdctl fleet connect USER@HOST with that one\n'; break; }
    done
    return 0
}
fleet_say() { # STATUS: how a rolling operation ended
    [ -z "${ROLL_SAID:-}" ] || echo "$ROLL_SAID"
    return "$1"
}
fleet_newer() { # VERSION: servers that run a newer one than that
    local n v
    for n in $(fleet_names); do
        [ ${#FLEET_ONLY[@]} = 0 ] || case " ${FLEET_ONLY[*]} " in *" $n "*) ;; *) continue ;; esac
        v=$(fleet_fact "$n" version)
        if ver_is_release "$1" && ver_is_release "$v" && ver_lt "$1" "$v"; then printf '%s (%s)\n' "$n" "$v"; fi
    done | paste -sd, - | sed 's/,/, /g'
}
# The version for "update every server": the newest release the network can move to, else the one that runs here already.
# FLEET_V, and FLEET_V_WHY when there is something to say about it.
fleet_top() { # the newest version that runs in the network: after an update that stopped on the way, that is not ours
    local n v best
    best=$(fleet_version)
    for n in $(fleet_names); do
        v=$(fleet_fact "$n" version)
        ! ver_is_release "$v" || ! ver_is_release "$best" || ! ver_lt "$best" "$v" || best=$v
    done
    printf '%s\n' "$best"
}
fleet_choose() {
    local cur
    update_settings
    cur=$(fleet_top)
    installed || U_CHANNEL=$(fleet_fact "$(fleet_nodes | awk -F'\t' '$3!="witness"{print $1; exit}')" channel)
    rel_look "$cur" "${U_CHANNEL:-stable}" 0
    FLEET_V=${REL_TAG:-$cur} FLEET_V_WHY=$REL_WHY
}
cmd_fleet_update() { # [VERSION] [SERVER...]
    local v='' a
    FLEET_ONLY=()
    for a in "$@"; do
        if [ -n "$(fleet_field "$a" 1)" ]; then FLEET_ONLY+=("$a"); continue; fi
        case $a in [0-9]*) a=v$a ;; esac
        [ -z "$v" ] || bad_use "update takes one VERSION, and names of servers"
        [ "$a" = "$(fleet_version)" ] || ver_is_release "$a" || { fleet_need; bad_use "$a is neither a version such as v2.1.0 nor a server of this network"; }
        v=$a
    done
    fleet_need
    fleet_newest || return 1
    for a in "${FLEET_ONLY[@]}"; do fleet_known "$a"; done # the newest list may not have it any more
    if [ -z "$v" ]; then
        fleet_choose
        v=$FLEET_V
        [ -n "$v" ] || die "no server of the network says which version it runs"
        [ -z "$FLEET_V_WHY" ] || log "$FLEET_V_WHY"
    fi
    a=$(fleet_newer "$v")
    [ -z "$a" ] || die "$v is older than what runs on $a, and may not be able to read the data there. To go back on one server: openfsdctl rollback, on that server"
    ask_first "Bring ${FLEET_ONLY[*]:-every server of the network} to openfsd $v, one at a time? Clients of a server that restarts resume on it or move to another.$(net_logins)" if-asked
    fleet_update "$v"
    fleet_say $?
}
cmd_fleet() {
    local sub=${1:-help} a force=0 json=0 from=''
    local -a rest=()
    [ $# = 0 ] || shift
    case $sub in help) cli_help fleet; return ;; esac
    run_dir
    ROLL_SAID='' FLEET_ONLY=()
    case $sub in
    add) cmd_fleet_add "$@"; return ;;
    make-group) cmd_fleet_group "$@"; return ;;
    set) [ $# = 0 ] || fleet_need; cmd_fleet_set "$@"; return ;;
    edit) cmd_fleet_edit "$@"; return ;;
    init) fleet_ensure_self "${1:-}"; return ;;
    esac
    while [ $# -gt 0 ]; do
        case $sub:$1 in
        remove:--force) force=1 ;;
        status:--json | list:--json) json=1 ;;
        sync:--from) need_val "$@"; from=$2; shift ;;
        update:--version) need_val "$@"; rest+=("$2"); shift ;;
        *:--yes | *:-y) ASSUME_YES=1 ;;
        *:-*) bad_use "unknown option: $1" ;;
        *) rest+=("$1") ;;
        esac
        shift
    done
    set -- "${rest[@]}"
    case $sub in
    connect) cmd_fleet_connect "$@"; return ;;
    list | status | sync | push) no_args "$@" ;;
    remove) [ $# -le 1 ] || bad_use "one server at a time" ;;
    update) cmd_fleet_update "$@"; return ;;
    restart) for a in "$@"; do fleet_known "$a"; done ;;
    *)
        a=$(cli_words fleet | nearest "$sub") && a=" Did you mean: openfsdctl fleet $a"
        bad_use "there is no command fleet $sub.$a"
        ;;
    esac
    case $sub in
    list | status)
        if [ $json = 1 ]; then
            a=$(fleet_json) || return 1
            printf '%s\n' "$a"
            [ "$sub" = list ] || jq -e 'all(.[]; .healthy)' >/dev/null <<<"$a"
            return
        fi
        if [ "$(fleet_count)" = 0 ] && installed; then echo "This server works alone: no others were added yet. To add one: openfsdctl help fleet"; return; fi
        fleet_need
        fleet_table "$sub"
        return
        ;;
    remove) ;;
    *) fleet_need ;;
    esac
    case $sub in
    sync)
        [ -z "$from" ] || [ "$from" = here ] || fleet_known "$from"
        fleet_sync "$from"
        a=$?
        if [ $a = 2 ]; then
            printf '%s and %s have different lists of the servers: two people changed it at the same time.\n' "${SYNC_CLASH[0]/#here/This machine}" "${SYNC_CLASH[1]}" >&2
            fleet_differences "${SYNC_CLASH[@]}" | sed 's/^/  /' >&2
            printf 'Say which one is right: openfsdctl fleet sync --from %s, or --from %s\n' "${SYNC_CLASH[@]}" >&2
            return 1
        fi
        fleet_say $a
        ;;
    push) fleet_refresh; fleet_push || return 1 ;;
    restart)
        fleet_newest || return 1
        for a in "$@"; do fleet_known "$a"; done
        FLEET_ONLY=("$@")
        ask_first "Restart ${*:-every server of the network}, one at a time? Clients resume within seconds.$(net_logins ${1:+"$1"})" if-asked
        fleet_restart
        fleet_say $?
        ;;
    remove)
        fleet_known "${1:-}"
        fleet_newest || return 1
        fleet_known "$1" # the newest list may not have it any more
        fleet_remove_look "$1" || die "$FLEET_NO"
        if [ "$(fleet_fact "$1" unreachable)" = 1 ] && [ $force = 0 ]; then
            die "$1 does not answer$(seen_text "$1"). $(fleet_fact "$1" why) To take it off the list anyway: openfsdctl fleet remove $1 --force"
        fi
        echo "$FLEET_ASK" >&2
        ask_first "Take $1 out of the network?" if-asked
        fleet_remove_node "$1" "$([ $force = 0 ] || echo force)" || return 1
        echo "$ROLL_SAID"
        ;;
    esac
}

# Commands about the server on this machine need one here; the rest say themselves what they can do without. A managing
# openfsdctl reads what it always read.
cli_installed() { # COMMAND
    case $1 in
    console) [ "$(fleet_count)" = 0 ] || return 0 ;;
    status | fleet | completion | install | migrate-legacy | legacy-rollback | uninstall) return 0 ;;
    esac
    installed || [ -n "${OPENFSD_CTL_CALLER:-}" ]
}

main() {
    # what other programs have to read (Caddy, systemd) must not depend on who runs this; what is secret is given its
    # own mode where it is written
    umask 022
    ctl_consts
    sys_detect
    ui_locale
    ui_glyphs
    ui_colors
    [ -t 2 ] || { C_0='' C_B='' C_D='' C_ACC='' C_ACC2='' C_OK='' C_WARN='' C_ERR='' C_SEL=''; }
    shopt -s extglob
    W_MOVER=$$
    unset RUN NO_ROOT # ours, whatever the environment says: it is deleted at the end
    # a move from an older server that is cut short (Ctrl-C, a lost connection) brings that server back
    trap 'ui_stop; log_clean; ins_clean; backup_clean; setup_undo; legacy_undo; run_clean' EXIT
    trap 'ui_stop; stop_note; exit 130' INT TERM HUP
    local cmd=${1:-} a
    CLI_CMD=''
    case $cmd in
    help | -h | --help)
        [ -z "${2:-}" ] && { usage; return; }
        cli_help "$2" && return
        a=$(cli_commands | nearest "$2") && wrong "there is no command $2. Did you mean: openfsdctl help $a"
        wrong "there is no command $2. All of them: openfsdctl help"
        ;;
    --version | -V)
        [ $# -gt 1 ] || { printf 'openfsdctl %s\nopenfsd %s\n' "$CTL_VERSION" "$(installed && bin_version || echo "(not installed)")"; return; }
        ;; # with a value it is the installer's
    esac
    if [ -n "$cmd" ] && grep -qxF -- "$cmd" < <(cli_commands); then
        CLI_CMD=$cmd
        if [ "$cmd" != cluster ]; then for a in "${@:2}"; do case $a in -h | --help) cli_help "$cmd"; return ;; esac; done; fi
        cli_installed "$cmd" || die "openfsd is not installed on this machine. To install it: sudo openfsdctl install"
    fi
    case $cmd in version | completion | install | -*) ;; *) cli_elevate "$@" ;; esac # install: ins_elevate
    [ $# -gt 0 ] && shift
    case $cmd in
    -y) CLI_CMD=install; cmd_install --yes "$@" ;;
    --*) # curl ... | sudo bash -s -- OPTIONS: the installer's
        a=$(self_file)
        if [ "$a" = "$CTL" ] || ! grep -qxF -- "$cmd" < <(cli_options install); then bad_use "unknown option: $cmd"; fi
        CLI_CMD=install
        cmd_install "$cmd" "$@"
        ;;
    "")
        if ! installed && [ "$(fleet_count)" -gt 0 ]; then # it only manages servers
            ui_open || die "no terminal: see openfsdctl help fleet"
            net_console
        elif installed; then
            need_root
            ui_open || die "no terminal: see openfsdctl help"
            if is_set_up || [ "$(fleet_count)" -gt 0 ]; then console; else cmd_setup; fi
        else
            cmd_install "$@"
        fi
        ;;
    install) cmd_install "$@" ;;
    setup) no_args "$@"; need_root; ui_open || die "$NEEDS_TERMINAL"; cmd_setup ;;
    console)
        no_args "$@"
        installed && need_root
        ui_open || die "the console needs a terminal"
        if installed; then console; elif [ "$(fleet_count)" -gt 0 ]; then net_console; else fleet_need; fi
        ;;
    status) cmd_status "$@" ;;
    settings) cmd_settings "$@" ;;
    completion) cmd_completion "$@" ;;
    facts) cmd_facts ;;
    health) no_args "$@"; if health; then echo healthy; else echo "$HEALTH"; return 1; fi ;;
    version) no_args "$@"; bin_version ;;
    link) no_args "$@"; join_link || die "no join link: the server is not running. sudo openfsdctl status says more" ;;
    key)
        no_args "$@"
        if [ -z "${NO_ROOT:-}" ]; then v2_pubkey; return; fi
        [[ $(join_link) =~ \#([A-Za-z0-9_-]{43}) ]] || die "only root can read the server's key file: sudo openfsdctl key"
        printf '%s\n' "${BASH_REMATCH[1]}"
        ;;
    cluster-key) cluster_pubkey ;;
    get) cmd_get "$@" ;;
    set) held cmd_set "$@" || return; terrain_chosen ;;
    unset) held cmd_unset "$@" || return; terrain_chosen ;;
    list-add) held cmd_list_edit add "$@" ;;
    list-del) held cmd_list_edit del "$@" ;;
    start) cmd_start "$@" ;;
    stop) cmd_stop "$@" ;;
    stop-disable) as_root systemctl disable --now openfsd ;;
    group-off) cmd_group_off "$@" ;;
    group-on) cmd_group_on "$@" ;;
    restart) cmd_restart "$@" ;;
    logs) cmd_logs "$@" ;;
    backup) cmd_backup "$@" ;;
    backups) no_args "$@"; cmd_backups ;;
    restore)
        local -a rest=()
        for a in "$@"; do case $a in --yes | -y) ASSUME_YES=1 ;; -*) bad_use "unknown option: $a" ;; *) rest+=("$a") ;; esac; done
        [ ${#rest[@]} = 1 ] || bad_use "which backup? 'openfsdctl backups' lists them"
        cmd_restore "${rest[0]}"
        ;;
    update) cmd_update "$@" ;;
    rollback) cmd_rollback "$@" ;;
    auto-update) if [ $# = 0 ] && by_timer; then cmd_auto_update; else cmd_auto_update_config "$@"; fi ;;
    auto-update-config) cmd_auto_update_config "$@" ;;
    terrain) cmd_terrain "$@" ;;
    firewall) cmd_firewall "$@" ;;
    firewall-allow) fw_open "$1" "${2:-}" ;;
    cluster) cmd_cluster "$@" ;;
    cluster-caught-up) if cluster_caught_up; then echo yes; else echo "$CLUSTER_WHY"; return 1; fi ;;
    migrate-legacy) cmd_migrate_legacy "$@" ;;
    legacy-rollback) cmd_legacy_rollback "$@" ;;
    bundle) cmd_bundle "$@" ;;
    fleet-receive) cmd_fleet_receive ;;
    fleet) cmd_fleet "$@" ;;
    uninstall) need_root; cmd_uninstall "$@" ;;
    *)
        a=$(cli_commands | nearest "$cmd") && a=" Did you mean: openfsdctl $a"
        bad_use "there is no command $cmd.$a"
        ;;
    esac
}

# OPENFSDCTL_SOURCE_ONLY=1 loads the functions without running anything
# (tests/ctl/check.sh).
if [ -z "${OPENFSDCTL_SOURCE_ONLY:-}" ]; then main "$@"; fi
