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

    if [ -w /etc ] || [ -d "$ETC" ] || [ "$(id -u)" = 0 ]; then
        FLEET=$ETC/fleet.conf
    else
        FLEET=${XDG_CONFIG_HOME:-$HOME/.config}/openfsdctl/fleet.conf
    fi
    LANG_CONF=${FLEET%/*}/openfsdctl.conf # $CONF, or the user's own where openfsdctl only manages other servers
    lang_pick
    lang_use "$R"
}

# ----------------------------------------------------------------------------
# Texts
# ----------------------------------------------------------------------------

# What people read is in locale/en.toml under [ctl...], and at the end of this file (`make text` puts it there): the
# text users.title is $T_users_title. One with placeholders is a format: tf T_users_made "$name" "$cid" prints it, and
# tf_ leaves it in R, without a subshell. One with forms for numbers: tn T_servers "$n" "$n" (locale/README.md).
text_load() { # [LANGUAGE]: English first, so that a text without a translation is there
    texts_list
    texts_en
    case " $TEXT_LANGS " in *" ${1:-en} "*) [ "${1:-en}" = en ] || "texts_${1//-/_}" ;; esac
}
# lang_find TAG -> R: the language offered for it, as the server finds it (text_lang_find): "de_AT.UTF-8" finds "de", "pt"
# finds "pt-BR". Status 1 when there is none.
lang_find() {
    local t=${1%%[.@]*} l p
    t=${t//_/-} t=${t,,} R=''
    case $t in c | posix) t=en ;; esac
    p=$t
    while [ -n "$p" ]; do
        for l in $TEXT_LANGS; do [ "${l,,}" != "$p" ] || { R=$l; return 0; }; done
        case $p in *-*) p=${p%-*} ;; *) p='' ;; esac
    done
    [ -n "$t" ] || return 1
    for l in $TEXT_LANGS; do case ${l,,} in "${t%%-*}" | "${t%%-*}"-*) R=$l; return 0 ;; esac; done
    return 1
}
lang_terminal() { lang_find "${LC_ALL:-${LC_MESSAGES:-${LANG:-}}}" || R=en; } # -> R
# The first of these: OPENFSDCTL_LANG (for one run, and how it goes to the other servers), the one chosen in the console,
# the terminal's.
lang_pick() { # -> R
    texts_list
    lang_find "${OPENFSDCTL_LANG:-}" || lang_find "$(kv_get "$LANG_CONF" LANGUAGE)" || lang_terminal
}
lang_use() { # LANGUAGE, one of TEXT_LANGS: from now on
    CTL_LANG=$1
    text_load "$1"
    # said in more than one place
    UPDATE_TELL=$T_common_update_tell
    NEEDS_TERMINAL=$T_common_needs_terminal
    APPLIES_LATER=$T_common_applies_later
    UPDATE_BUSY=$T_common_update_busy
}
# in_lang COMMAND...: openfsd's words in the same language
in_lang() { env "LC_ALL=$CTL_LANG" "$@"; }
tf_() { # NAME ARG... -> R
    local f=${!1} o=$1_o i
    shift
    if [ -n "${!o:-}" ]; then # a translation with its arguments in another order
        local -a a=()
        for i in ${!o}; do a+=("${@:i:1}"); done
        set -- "${a[@]}"
    fi
    # shellcheck disable=SC2059 # the texts are the formats
    printf -v R -- "$f" "$@"
}
tf() { local R; tf_ "$@"; printf '%s' "$R"; }
tn_() { # NAME NUMBER ARG... -> R: in the form for NUMBER
    local n=$1 form=other
    case $TEXT_PLURAL in one_other) [ "$2" != 1 ] || form=one ;; esac
    shift 2
    tf_ "${n}_$form" "$@"
}
tn() { local R; tn_ "$@"; printf '%s' "$R"; }

# ----------------------------------------------------------------------------
# Small utilities
# ----------------------------------------------------------------------------

have() { command -v "$1" >/dev/null 2>&1; }

now() { date +%s; }
span() { # SECONDS in words: 90 s, 5 min, 3 h, 2 days
    local s=$1
    if [ "$s" -lt 100 ]; then tf T_common_seconds "$s"; elif [ "$s" -lt 6000 ]; then tf T_common_minutes $((s / 60)); elif [ "$s" -lt 172800 ]; then tf T_common_hours $((s / 3600)); else tn T_common_days $((s / 86400)) $((s / 86400)); fi
}
when() { # SECONDS SINCE 1970: this machine's time, "25 Dec 15:26" (with the year when it is another one)
    local d m y t f='%-d %-m %Y %H:%M'
    local -a months
    IFS=' ' read -r d m y t < <(LC_ALL=C date -d "@$1" "+$f" 2>/dev/null || LC_ALL=C date -r "$1" "+$f" 2>/dev/null) || return 1 # GNU, or macOS
    IFS=' ' read -ra months <<<"$T_common_months"
    m=${months[m - 1]}
    if [ "$y" = "$(date +%Y)" ]; then tf T_common_when "$d" "$m" "$t"; else tf T_common_when_year "$d" "$m" "$y" "$t"; fi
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
    RUN=$(mktemp -d "/tmp/openfsdctl-run.$$.XXXXXX") || die "$T_common_no_tmp"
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
    log "$(tf T_common_no_program_folder "$PROG_TMP")"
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
            trap 'trap "" INT; printf "\n%s\n" "$T_common_one_moment" >>"$TTY_DEV"' INT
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
    local R
    tf_ T_common_error "${C_ERR:-}" "${C_0:-}" "$*"
    printf '%s\n' "$R" >&2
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
        printf '%s\n' "$T_common_needs_rights"
        sudo -v
        ui_resume
        sudo -n "$@"
    else
        sudo "$@"
    fi
}

need_root() {
    [ "$(id -u)" = 0 ] && return 0
    have sudo || die "$T_common_no_sudo"
    # sudo -v asks for a password also where none is needed
    if [ "${UI_ACTIVE:-0}" != 1 ]; then sudo -n true 2>/dev/null || sudo -v || die "$T_common_no_rights"; fi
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
    printf '%s\n' "$(tf T_common_not_saved "$2")" >&2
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
        K_UD=$T_common_key_arrows K_EN=$T_common_key_enter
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
    [ $W -gt "${UI_MAXW:-100}" ] && W=${UI_MAXW:-100}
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
    UI_ACTIVE=1 UI_RESIZED=1 # before anything is changed: a signal from here on puts it back
    stty -echo -icanon min 1 time 0 susp undef <&3 # ctrl-z would leave the shell on our screen
    printf '\e[?1049h\e[?25l\e[?7l' >&3            # ?7l: a line that is too long is cut, it cannot scroll the screen
    trap 'UI_RESIZED=1' WINCH
    ui_size
}

ui_stop() {
    [ "${UI_ACTIVE:-0}" = 1 ] || return 0
    printf '\e[?7h\e[?25h\e[?1049l' >&3
    [ -n "${UI_STTY:-}" ] && stty "$UI_STTY" <&3
    UI_ACTIVE=0
}
# At the very end, and only in the EXIT trap. A signal (Ctrl-C, a lost connection) mostly comes while a key is waited for. Bash
# then puts back what the terminal was like when that `read` began, which is without echo, and does so after the signal's own
# trap: the shell would show nothing of what is typed. Here that is over. Another Ctrl-C must not end stty.
ui_end() {
    ui_stop
    [ -z "${UI_STTY:-}" ] || (trap '' INT TERM HUP; stty "$UI_STTY" <&3) 2>/dev/null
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
        tf_ T_ui_window_small "$COLS" "$ROWS"
        printf '\e[H\e[2J%s' "$R" >&3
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
            tf_ T_common_hint_move "$K_UD"; UI_HINT=$R
            if [ "$M_CHECKMODE" = 1 ]; then tf_ T_common_hint_continue "$K_EN"; UI_HINT+="  $T_common_hint_tick  $R"
            else tf_ T_common_hint_select "$K_EN"; UI_HINT+="  $R"; fi
            if [ "${M_TOP:-0}" = 1 ]; then UI_HINT+="  $T_common_hint_quit"; else UI_HINT+="  $T_common_hint_back"; fi
            [ $n -gt $avail ] && UI_HINT+="  $T_common_hint_find"
            [ -n "$M_REFRESH" ] && UI_HINT+="  $T_common_hint_refresh"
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
        tf_ T_common_hint_find_now "$K_EN"
        UI_HINT="/${__v}_   $R  $T_common_hint_cancel"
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
            tf_ T_common_hint_continue "$K_EN"
            UI_HINT="$R  $T_common_hint_back  $T_common_hint_clear"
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
    menu_add yes "${4:-$T_common_yes}"
    menu_add no "${5:-$T_common_no}"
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
        UI_TITLE=$1 UI_BODY=("${VIEW_LINES[@]}") UI_HINT=$T_common_hint_any_key
        [ "${4:-}" = keep ] && { tf_ T_common_hint_have_it "$K_EN"; UI_HINT="$R  $T_common_hint_print"; }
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
            UI_HINT="${VIEW_HINT:+$VIEW_HINT  }$T_common_hint_back  $T_common_hint_print"
            [ "${4:-}" = keep ] && { tf_ T_common_hint_have_it "$K_EN"; UI_HINT="$R  $T_common_hint_print"; }
            [ $n -gt $avail ] && { tf_ T_common_hint_scroll "$K_UD"; UI_HINT="$R  $T_common_hint_find  $UI_HINT"; }
            [ -n "$refresh" ] && UI_HINT+="  $T_common_hint_refresh"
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
    printf '\n%s ' "$T_ui_print_back" >&3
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
        S_NOTE=$T_ui_putting_back$G_ELL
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
        [ -n "$t" ] && if [ $t -ge 60 ]; then tf_ T_common_minutes_seconds $((t / 60)) $((t % 60)); t=$R; elif [ $t -ge 3 ]; then tf_ T_common_seconds "$t"; t=$R; else t=''; fi
        case ${S_STATE[i]} in run) UI_BODY+=("  $mark $C_B${S_LABELS[i]}$C_0  $C_D$t$C_0") ;; todo) UI_BODY+=("  $mark $C_D${S_LABELS[i]}$C_0") ;; *) UI_BODY+=("  $mark ${S_LABELS[i]}") ;; esac
    done
    if [ "$cur" -ge 0 ] && last=$(tail -c 400 "$RUN_LOG" 2>/dev/null); then
        clean_ "${last##*$'\n'}"
        fit_ "$R" $((W - 6))
        UI_BODY+=("" "    $C_D$R$C_0")
    fi
    UI_HINT=${S_NOTE:-$T_ui_working$G_ELL}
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
    trap 'S_STOP=int S_NOTE=$T_ui_stops_after' INT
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
        if [ "${S_STATE[i]}" = fail ]; then S_SAID=$(step_said); else S_SAID=$(tf T_ui_stopped_before "${S_LABELS[i]}"); fi
        steps_after "$title" "$intro" "$i"
    fi
    eval "${old:-trap - INT HUP TERM}"
    S_NOTE='' S_RUNNING=''
    # (after the last step there is nothing left to stop: that was the whole of it)
    if [ "$S_STOP" = hup ] && [ $i -lt ${#S_LABELS[@]} ]; then log "$(tf T_ui_terminal_gone "$last")"; exit 130; fi
    if [ $i -lt ${#S_LABELS[@]} ]; then
        if [ "${S_STATE[i]}" = fail ]; then k=$(tf T_ui_step_failed "${S_LABELS[i]}"); else k=$S_SAID; fi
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
    VIEW_LINES+=("" "$(tf T_ui_log_file "$RUN_LOG")")
    ui_view "$C_ERR$G_NO $1$C_0" "" "" end
}
step_said() { # the last thing the last step said, as a sentence
    local l R
    l=$(awk '/^== /{l=""; next} NF{l=$0} END{print l}' "$RUN_LOG" | sed -E $'s/\e\\[[0-9;]*m//g; s/^[0-9]{4}-[0-9-]+T[0-9:]+ //')
    tf_ T_common_error '' '' '' # "error: " (die), or the name of the program that says it
    if [ -n "$R" ] && [ "${l#"$R"}" != "$l" ]; then l=${l#"$R"}; elif [[ $l =~ ^openfsd\ [a-z]+:\  ]]; then l=${l#"${BASH_REMATCH[0]}"}; fi
    [ -n "$l" ] || return 0
    case " openfsd $(fleet_names | paste -sd' ' -) " in *" ${l%% *} "*) ;; *) l=${l^} ;; esac # its name and a server's are as they are
    case $l in *[.!?]) ;; *) l+=. ;; esac
    printf '%s' "$l"
}
steps_run_plain() { # without a screen: one line for each step
    local i rc keep=${LOG_KEEP:-0} old
    log_start
    LOG_KEEP=1
    S_STOP='' old=$(trap -p INT HUP TERM PIPE)
    if [ -n "$S_AFTER" ]; then
        trap 'S_STOP=int; printf "%s\n" "$T_ui_stopping" >&2' INT TERM
        trap 'S_STOP=hup; exec >>"$RUN_LOG" 2>&1' HUP PIPE # nobody reads what we say any more
    fi
    for ((i = 0; i < ${#S_LABELS[@]}; i++)); do
        [ -z "$S_STOP" ] || { log "$(tf T_ui_stopped_before_line "${S_LABELS[i]}")"; break; }
        printf '%s %s%s%s\n' "${C_ACC}${G_ARROW}${C_0}" "$C_B" "${S_LABELS[i]}" "$C_0" >&2
        printf '\n== %s\n' "${S_LABELS[i]}" >>"$RUN_LOG"
        # what log says goes there anyway
        ([ -z "$S_AFTER" ] || { trap '' INT HUP TERM PIPE; IN_STEP=1; }; QUIET=1; eval "${S_CMDS[i]}") >>"$RUN_LOG" 2>&1 </dev/null
        rc=$?
        case $rc in 0) S_STATE[i]=ok; continue ;; 3) S_STATE[i]=skip; continue ;; esac
        S_STATE[i]=fail
        S_SAID=$(step_said)
        log "$(tf T_ui_step_failed_line "${S_LABELS[i]}" "$rc")"
        printf '%s %s\n' "${C_ERR}${G_NO}${C_0}" "$(tf T_ui_step_failed_log "${S_LABELS[i]}" "$RUN_LOG")" >&2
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
    log "$(tf T_machine_installing "${names[*]}")"
    case $PKG in
    apt-get)
        as_root env DEBIAN_FRONTEND=noninteractive apt-get install -y -q "${names[@]}" ||
            { as_root apt-get update -q && as_root env DEBIAN_FRONTEND=noninteractive apt-get install -y -q "${names[@]}"; }
        ;;
    dnf | yum) as_root "$PKG" install -y -q "${names[@]}" ;;
    zypper) as_root zypper -n -q install "${names[@]}" ;;
    pacman) as_root pacman -S --noconfirm --needed "${names[@]}" ;;
    apk) as_root apk add -q "${names[@]}" ;;
    *) log "$(tf T_machine_no_package_manager "${names[*]}")"; return 1 ;;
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
    [ -z "$ip" ] && ip=$(ip -6 route get 2606:4700:4700::1111 2>/dev/null | sed -n 's/.* src \([0-9a-f:]*\).*/\1/p' | head -n1)
    [ -z "$ip" ] && ip=$(hostname -I 2>/dev/null | awk '{print $1}')
    printf '%s' "$ip"
}

# This machine's public address as the internet sees it: IPv4, or IPv6 when it
# has no other. Asks a public "what is my IP" service (api.ipify.org, then
# icanhazip.com); set OPENFSD_NO_IP_LOOKUP=1 to never ask.
public_ip() {
    local ip
    if [ -z "${OPENFSD_NO_IP_LOOKUP:-}" ]; then
        ip=$(curl -4 -fsS -m 4 https://api.ipify.org 2>/dev/null || curl -4 -fsS -m 4 https://icanhazip.com 2>/dev/null)
        ip=$(trim "$ip")
        is_ip4 "$ip" || ip=$(primary_ip)
        if ! is_ip4 "$ip"; then
            ip=$(curl -6 -fsS -m 4 https://api6.ipify.org 2>/dev/null || curl -6 -fsS -m 4 https://icanhazip.com 2>/dev/null)
            ip=$(trim "$ip")
        fi
        is_ip "$ip" || ip=
    fi
    [ -z "$ip" ] && ip=$(primary_ip)
    printf '%s' "$ip"
}

is_private_ip() {
    case $1 in
    10.* | 192.168.* | 127.* | 169.254.* | 172.1[6-9].* | 172.2[0-9].* | 172.3[01].* | 100.6[4-9].* | 100.[7-9][0-9].* | 100.1[01][0-9].* | 100.12[0-7].*) return 0 ;;
    ::1 | [fF][cCdD]*:* | [fF][eE][89abAB]*:*) return 0 ;;
    esac
    return 1
}

resolve_host() { # an address of a name: the first IPv4 one, or else the first of IPv6
    local ip
    ip=$(getent ahostsv4 "$1" 2>/dev/null | awk 'NR==1{print $1}')
    [ -n "$ip" ] || ip=$(getent ahostsv6 "$1" 2>/dev/null | awk '$1 !~ /^::ffff:/{print $1; exit}')
    printf '%s' "$ip"
}
# Is it an address of this machine, or of the router in front of it? (W_PUB and W_LAN)
own_ip() {
    case $1 in
    "") return 1 ;;
    "${W_PUB:-}" | "${W_LAN:-}" | 127.* | ::1) return 0 ;; # 127, ::1: only this machine's own list of names says so
    *:*) grep -qF " $1/" < <(ip -6 -o addr show 2>/dev/null) ;;
    *) return 1 ;;
    esac
}
in_url() { case $1 in \[*) printf '%s' "$1" ;; *:*) printf '[%s]' "$1" ;; *) printf '%s' "$1" ;; esac; } # a host as it stands before :PORT
no_brackets() { local h=${1#[}; printf '%s' "${h%]}"; } # and as it is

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
    local h out rc code reset R
    REL_ERR='' REL_KIND=''
    [ -n "${REL_JSON_CACHE:-}" ] && [ $(($(now) - ${REL_JSON_AT:-$(now)})) -lt 300 ] && return 0
    REL_JSON_CACHE='' REL_KIND=offline
    h=$(mktemp) || { REL_ERR=$T_release_no_tmp; return 1; }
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
        REL_ERR=$T_release_no_list
        ;;
    0:403 | 0:429)
        REL_KIND=limit
        if [ -n "$reset" ]; then tf_ T_release_limit_until "$(when "$reset")"; REL_ERR=$R; else REL_ERR=$T_release_limit; fi
        ;;
    0:404) tf_ T_release_no_repository "$REPO"; REL_ERR=$R ;;
    0:*) tf_ T_release_github_down "$code"; REL_ERR=$R ;;
    6:*) REL_ERR=$T_release_no_dns ;;
    *) tf_ T_release_no_connection "$rc"; REL_ERR=$R ;;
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
#   REL_OUT   the release that REL_WHY says is held back, or empty
# Status 0: there is one; 1: nothing to move to; 2: GitHub could not be asked, so nobody knows.
# "The newest release" is said only when GitHub answered.
rel_look() {
    local cur=$1 ch=${2:-stable} soak=${3:-0} tag pub min kind bad newest='' top='' t_pub='' t_min='' t_kind='' R
    REL_TAG='' REL_WHY='' REL_PUB='' REL_OUT=''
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
        refused) tf_ T_release_refused "$top" "$top" ;;
        held) tf_ T_release_held "$top" "$(when "$t_pub")" "$soak" "$(when $((t_pub + soak * 3600)))" ;;
        first) if [ -n "$REL_TAG" ]; then tf_ T_release_after_another "$top" "$REL_TAG"; else tf_ T_release_needs_another "$top" "$cur" "$t_min" "$ch"; fi ;;
        esac
        # shellcheck disable=SC2034 # for the callers
        REL_WHY=$R REL_OUT=$top
    fi
    if [ -n "$REL_TAG" ]; then REL_KIND=new; return 0; fi
    if [ -n "$top" ]; then REL_KIND=$t_kind; return 1; fi
    if [ -z "$newest" ]; then
        REL_KIND=none
        if [ -z "$cur" ]; then tf_ T_release_none "$ch" "$ARCH"; else tf_ T_release_none_stays "$ch" "$ARCH" "$cur"; fi
    elif [ "$(ver_cmp "$cur" "$newest")" = 0 ]; then
        REL_KIND=newest
        if [ "$ch" = stable ]; then tf_ T_release_newest "$cur"; else tf_ T_release_newest_on_channel "$cur" "$ch"; fi
    else
        REL_KIND=ahead
        tf_ T_release_ahead "$cur" "$ch" "$newest"
    fi
    REL_WHY=$R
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
        22 | 8) log "$(tf T_release_not_there "$tag" "$2")"; return 1 ;; # curl, wget: the address has nothing
        23 | 3) log "$(tf T_release_no_room "$tag" "$dir")"; return 1 ;;
        *) log "$(tf T_release_broke_off "$tag")"; return 1 ;;
        esac
    done
    want=$(awk -v a="$asset" '$2 == a || $2 == "*" a {print $1}' "$dir/SHA256SUMS")
    got=$(sha256_of "$dir/$asset")
    if [ -z "$want" ] || [ "$want" != "$got" ]; then
        if [ -n "$want" ]; then log "$(tf T_release_damaged "$tag" "$got" "$want")"; else log "$(tf T_release_damaged_unknown "$tag" "$got")"; fi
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
        log "$(tf T_release_building "$src")"
        (cd "$src" && tar -cf - --exclude=./build --exclude=./.git .) | (cd "$tmp" && tar -xf -) || return 1
        ver=$(cd "$src" && git describe --tags --always --dirty 2>/dev/null || echo source)
    else
        log "$(tf T_release_downloading_source "$REPO@$ref")"
        fetch "https://codeload.github.com/$REPO/tar.gz/$ref" "$tmp/src.tgz" || { log "$(tf T_release_no_source "$ref")"; return 1; }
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
        log "$(tf T_node_no_bundle "$b")"
        return 1
    fi
    d=$d/openfsd
    v=$("$d/openfsd" --version 2>/dev/null) || { log "$(tf T_node_does_not_run "$b")"; return 1; }
    log "$(tf T_node_bundle "$v")"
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
        bundle_tools "$d"
        ctl_install_file "$d/install.sh" || return 1
        env_file_init
        rm -rf "$(dirname "$d")"
        log "$(tf T_node_waits "$v")"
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
    bundle_tools "$d"
    [ -f "$d/release.json" ] && as_root install -m 0644 "$d/release.json" "$SHARE/release.json"
    version_note
    env_file_init
    if [ "$HAS_SYSTEMD" = 1 ]; then
        write_units "$d/openfsd.service" || return 1
    fi
    rm -rf "$(dirname "$d")"
    log "$(tf T_node_installed "$v")"
}

bundle_tools() { # DIR: the programs of the bundle in it that are not the server
    local f
    for f in legacy-export.sh dns-route53; do
        [ ! -f "$1/$f" ] || as_root install -m 0755 "$1/$f" "$SHARE/$f"
    done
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
            log "$(tf T_node_ctl_kept "$CTL" "$theirs" "$ours")"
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
    [ -n "$id" ] || { log "$T_service_no_cluster"; return 1; }
    as_svc env "LC_ALL=$CTL_LANG" "$BIN" cluster "$@" --cluster-id "$id" --node-id "$node" --peers "$peers" --cluster-dir "$dir"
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
# srv_why_: why the server does not start, in one line, in R: the last error of its last try, and who has the port it
# wants. WHY_KIND is port (a program, WHY_BY, has that port), ends (nothing is known but that it ends), or empty.
# shellcheck disable=SC2034 # WHY_BY: for the console
srv_why_() {
    local e port proto who listen='cannot listen on [^ ]*:([0-9]+)'
    WHY_KIND='' WHY_BY=''
    # an error from before a start that worked has nothing to do with it
    e=$(srv_log 120 | awk '/ starting$/{if(ok)p="";else if(e!="")p=e; e="";ok=0} /^Started /{ok=1} / ERROR /{sub(/^[^ ]* +ERROR +/,"");e=$0} /^openfsd: cannot /{sub(/^openfsd: /,"");e=$0} END{if(e=="" && !ok)e=p; print e}')
    if [ -z "$e" ]; then
        case ${U_RESULT:-} in
        oom-kill) e=$T_service_why_memory ;;
        watchdog) e=$T_service_why_hung ;;
        timeout) e=$T_service_why_slow ;;
        signal | core-dump) e=$T_service_why_crashed ;;
        *) e=$T_service_why_unknown WHY_KIND=ends ;;
        esac
    elif [[ $e =~ $listen ]]; then
        port=${BASH_REMATCH[1]} proto=tcp
        case $e in v2:* | relay:* | cluster:*) proto=udp ;; esac
        who=$(port_holder $proto "$port")
        if [ "${who##* }" = 0 ]; then tf_ T_service_why_port_unknown "$port"; e=$R WHY_KIND=port WHY_BY=${who% *}
        elif [ -n "$who" ] && [ "${who%% *}" != openfsd ]; then tf_ T_service_why_port "$port" "${who%% *}"; e=$R WHY_KIND=port WHY_BY=${who%% *}
        elif [ "$port" -lt 1024 ]; then tf_ T_service_why_low_port "$e"; e=$R; fi
    fi
    R=$e
}

# A relay says in its log whether the core knows it. What counts is the last word since it was started; when the log
# does not go back that far, it has been running for a long time without losing the core.
relay_health() {
    local last
    last=$(srv_log 2000 | awk '/ starting$/{r="new"} / registered with the core/{r="ok"} / lost the core/{r="lost"} END{print r}')
    case $last in
    new) health_is others "$T_service_not_registered" ;;
    lost) health_is others "$T_service_core_lost" ;;
    *) return 0 ;;
    esac
    return 1
}

# health: 0 when this node serves; HEALTH says why not, and for the script HEALTH_KIND: start (it does not start),
# stopped, starting, others (it waits for the others of its network), or empty. HEALTH_WHY is HEALTH without the words
# "it does not start". A manager on another machine looks for those words (target_runs), and for the end of
# "it stops right after it starts": it gets both as they are here, in every language.
health_is() { HEALTH_KIND=$1 HEALTH=$2 HEALTH_WHY=${3:-$2}; } # KIND TEXT [WHY]
health_start() { # it does not start
    local R why
    srv_why_
    why=$R
    tf_ T_service_does_not_start "$why"
    if [ -n "${OPENFSD_CTL_CALLER:-}" ]; then
        R="it does not start: $why"
        [ "$WHY_KIND" != ends ] || R="it does not start: it stops right after it starts"
    fi
    health_is start "$R" "$why"
}
health() {
    local R
    health_is '' ''
    if [ "$HAS_SYSTEMD" = 1 ] && ! systemctl is-active --quiet openfsd; then
        srv_unit
        if [ "$U_ACTIVE" = failed ] || [ "$U_SUB" = auto-restart ] || { [ "$U_ACTIVE" = activating ] && [ "$U_TRIES" -gt 0 ]; }; then health_start
        elif [ "$U_ACTIVE" = inactive ]; then
            R=$T_service_stopped
            [ -z "$U_STOPPED" ] || tf_ T_service_stopped_since "$(when "$U_STOPPED")"
            health_is stopped "$R"
        elif [ "$U_ACTIVE" = activating ]; then health_is starting "$T_service_starting"
        else tf_ T_service_other_state "$U_ACTIVE"; health_is '' "$R"; fi
        return 1
    fi
    if is_witness; then
        local l
        l=$(ocluster status 2>/dev/null | jq -r '.leader // 0' 2>/dev/null)
        case $l in
        '') health_is '' "$T_service_cluster_silent" ;;
        0) health_is others "$T_service_no_core_leads" ;;
        *) return 0 ;;
        esac
        return 1
    fi
    if [ "$(node_role)" = relay ]; then relay_health; return; fi # it has no web server to ask
    local j
    if j=$(env_get OPENFSD_HTTP_ADDR) && [ -z "$j" ]; then
        health_is '' "$T_service_no_website"
        return 1
    fi
    j=$(readyz) || {
        j=$(http_base 2>/dev/null)/readyz
        if [ -z "${NO_ROOT:-}" ]; then tf_ T_service_no_answer "$j"; else tf_ T_service_no_answer_rights "$j"; fi
        health_is '' "$R"
        return 1
    }
    if [ "$(printf '%s' "$j" | jq -r '.ready' 2>/dev/null)" = true ]; then
        if [ "$(node_role)" = edge ] && [ "$(printf '%s' "$j" | jq -r '.roles.registered')" = false ]; then
            health_is others "$T_service_not_registered"
            return 1
        fi
        return 0
    fi
    R=$(printf '%s' "$j" | jq -r '(.reasons // []) | join("; ")' 2>/dev/null)
    health_is '' "${R:-$T_service_not_ready}"
    return 1
}

# srv_state: how this server is. ST_KIND: ok, warn or err. ST_WORD: one of the words below, the same in every language
# (a manager reads it as `state`). ST_WHY: what is wrong, for people, a sentence without a full stop, or empty.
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
            if [ "${HEALTH_KIND:-}" = starting ]; then ST_KIND=warn ST_WORD=starting ST_SINCE=''
            else ST_KIND=err ST_WORD="does not start" ST_WHY=${HEALTH_WHY:-$HEALTH} ST_SINCE=''; fi
            ;;
        esac
        return 0
    fi
    ST_HEALTHY=1
    free=$(df -Pm "$DATA" 2>/dev/null | awk 'NR==2{print $4}')
    if [ -n "$free" ] && [ "$free" -lt $DISK_LOW_MB ]; then
        ST_KIND=warn ST_WORD="running, disk nearly full" ST_WHY=$(tf T_service_disk_low "$free" "$DATA")
    fi
    return 0
}

sys_stopping() { [ "${HAS_SYSTEMD:-0}" = 1 ] && [ "$(systemctl is-system-running 2>/dev/null)" = stopping ]; }
wait_healthy() { # [SECONDS]
    local deadline=$(($(now) + ${1:-90})) i=0
    while [ "$(now)" -lt "$deadline" ]; do
        health && return 0
        i=$((i + 1))
        [ $i != 5 ] || log "$(tf T_service_waiting "$(span "${1:-90}")" "$HEALTH")"
        if sys_stopping; then health_is '' "$T_service_shutting_down"; return 1; fi
        # it gave up, or stops again each time it is started: waiting does not help
        if [ "$HAS_SYSTEMD" = 1 ] && ! systemctl is-active --quiet openfsd; then
            srv_unit
            if [ "$U_ACTIVE" = failed ] || { [ "$U_ACTIVE" != active ] && [ "$U_TRIES" -ge 2 ]; }; then
                health_start
                log "$(tf T_service_not_starting "$HEALTH_WHY")"
                return 1
            fi
        fi
        sleep 1
    done
    log "$(tf T_service_unhealthy_after "${1:-90}" "$HEALTH")"
    return 1
}

svc() { # start|stop|restart
    # systemd refuses even a good start for two minutes after ten failed ones: forget those first
    if [ "$HAS_SYSTEMD" = 1 ]; then
        [ "$1" = stop ] || as_root systemctl reset-failed openfsd 2>/dev/null
        as_root systemctl "$1" openfsd
    else
        case $1 in start) log "$T_service_no_systemd_start" ;; stop) log "$T_service_no_systemd_stop" ;; *) log "$T_service_no_systemd_restart" ;; esac
        return 1
    fi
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
        log "$(tf T_service_no_copy "$ETC/history")"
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
    log "$T_service_not_written"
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
        log "$T_service_applied"
        return 0
    fi
    log "$(tf T_service_unhealthy_new "$HEALTH")"
    CFG_WHY=${HEALTH_WHY:-$HEALTH}
    if ! cfg_undo; then log "$(tf T_service_no_way_back "$ETC/history")"
    else
        svc restart || true
        if wait_healthy 60; then log "$(tf T_service_undone "$CFG_WHY")"; else log "$(tf T_service_unhealthy_still "$HEALTH")"; fi
    fi
    return 1
}

# The join link of this server. The website shows it only to people who are signed in. The server writes it to its log
# each time it starts; where the log does not go back that far, the link is made here as the server makes it.
join_link() {
    local l='' f id host port k
    f=$(env_or OPENFSD_LOG_FILE "")
    if [ -n "$f" ]; then l=$(as_root cat "$f" 2>/dev/null | logged_link | tail -n1)
    elif [ "$HAS_SYSTEMD" = 1 ]; then
        id=$(systemctl show openfsd -p InvocationID --value 2>/dev/null)
        # the first lines of this start: a long log need not be read to its end
        [ -z "$id" ] || l=$(as_root journalctl -q --no-pager -o cat "_SYSTEMD_INVOCATION_ID=$id" 2>/dev/null | head -n 2000 | logged_link | head -n1)
    fi
    if [ -z "$l" ]; then
        case $(node_role) in all | core | edge) ;; *) return 1 ;; esac
        host=$(no_brackets "$(env_or OPENFSD_V2_PUBLIC_HOST "")") port=$(env_or OPENFSD_V2_LISTEN :6810) k=$(v2_key_path)
        [ -n "$host" ] && [ "$port" != off ] && as_root test -f "$k" || return 1
        port=${port##*:}
        # an address has no SRV record that could say the port
        if [ "$(env_or OPENFSD_V2_LINK_PORT on)" = off ] && { [ "$port" = 6810 ] || ! is_ip "$host"; }; then port=''; fi
        k=$(v2_pubkey 2>/dev/null)
        [[ $k =~ ^[A-Za-z0-9_-]{43}$ ]] || return 1
        l="openfsd://$(in_url "$host")${port:+:$port}#$k"
    fi
    printf '%s\n' "$l"
}
# From the server's own line only: names and messages of other people are in the log too.
logged_link() { sed -n 's/^[0-9TZ:.-]*  *[A-Z]*  *v2 join link: \(openfsd:[^ ]*\)$/\1/p'; }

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
ROOT_FACTS() { echo 'node_name|role|edge_id|region|http_base|v2_listen|v2_host|join_link|http|fsd_legacy|cluster_id|cluster_node|cluster_key|cluster_peers|cluster_members|cluster_cut|witness|v2_key|auto_update|channel|last_check|last_update|update_[a-z]*|fleet_[a-z]*'; }
cmd_facts() {
    if [ -n "${NO_ROOT:-}" ] && [ -z "${1:-}" ]; then cmd_facts all | grep -vE "^($(ROOT_FACTS))="; return; fi
    local j v active since
    printf 'ctl_proto=%s\nctl_version=%s\nctl_can=set-stdin perf-feed\n' "$CTL_PROTO" "$CTL_VERSION"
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
    printf 'v2_listen=%s\nv2_host=%s\nhttp=%s\nfsd_legacy=%s\n' "$(env_or OPENFSD_V2_LISTEN :6810)" \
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
    from=$(no_brackets "$from")
    rule="rule family=$(case $from in *:*) echo ipv6 ;; *) echo ipv4 ;; esac) source address=$from port port=$port protocol=$proto accept"
    case $(fw_kind) in
    ufw)
        if [ -n "$from" ]; then
            as_root ufw allow proto "$proto" from "$from" to any port "$port" comment openfsd >/dev/null
        else
            grep -qE "^ufw allow $pp( |\$)" < <(as_root ufw show added 2>/dev/null) && { log "$(tf T_firewall_already_open "$pp")"; return 0; }
            fw_note "$pp" || return 1
            as_root ufw allow "$pp" comment openfsd >/dev/null || return 1
        fi
        ;;
    firewalld)
        if [ -n "$from" ]; then
            as_root firewall-cmd -q --permanent --add-rich-rule="$rule"
        else
            as_root firewall-cmd -q --permanent --query-port="$pp" && { log "$(tf T_firewall_already_open "$pp")"; return 0; }
            fw_note "$pp" || return 1
            as_root firewall-cmd -q --permanent --add-port="$pp" || return 1
        fi
        as_root firewall-cmd -q --reload
        KV_MODE=0640 as_root_kv set "$CONF" FIREWALL_PORTS "$(list_add "$(conf_or FIREWALL_PORTS "")" "$pp${from:+@$from}")"
        ;;
    *) return 0 ;;
    esac
    if [ -n "$from" ]; then log "$(tf T_firewall_opened_from "$pp" "$from")"; else log "$(tf T_firewall_opened "$pp")"; fi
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
    log "$(tf T_firewall_closed "$1")"
}

# The ports this node's settings need open.
fw_ports() {
    local v2 h f
    v2=$(env_or OPENFSD_V2_LISTEN :6810)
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
    if [ "$(fw_kind)" = none ]; then printf '%s\n' "$T_firewall_none_here"
    else printf '%s\n' "$(tf T_firewall_lets_in "$(fw_kind)")"; fi
    printf '%s\n' "$T_firewall_elsewhere"
    fw_ports | while read -r p; do
        case $p in
        */udp) printf '  %-9s %s\n' "$p" "$T_firewall_for_client" ;;
        80/tcp | 443/tcp) printf '  %-9s %s\n' "$p" "$T_firewall_for_https" ;;
        *) if list_has "$(fsd_public_ports | paste -sd, -)" "${p%/*}"; then printf '  %-9s %s\n' "$p" "$(tf T_firewall_for_unsupported "${p%/*}")"; else printf '  %-9s %s\n' "$p" "$T_firewall_for_website"; fi ;;
        esac
    done
    if in_cluster; then printf '  %-9s %s\n' "$CLUSTER_PORT/udp" "$T_firewall_for_cluster"; fi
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
    caddy_install || { HTTPS_WHY=$T_firewall_caddy_not_installed; return 1; }
    [ $had = 1 ] || KV_MODE=0640 as_root_kv set "$CONF" CADDY ours
    ! systemctl is-active -q caddy 2>/dev/null || ran=1
    as_root install -d -m 0755 "$CADDY_DIR"
    was=$(mktemp -d "${RUN:-/tmp}/caddy.XXXXXX") || { HTTPS_WHY=$T_firewall_caddy_no_room; return 1; }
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
        HTTPS_WHY=$(tf T_firewall_caddy_refuses "$cf" "${out#Error: }")
        return 1
    fi
    as_root systemctl reload-or-restart caddy || { HTTPS_WHY=$(tf T_firewall_caddy_does_not_start "$cf"); return 1; }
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
#   title   for people (legacy_title makes it from who: "ENGINE NAME", "unit NAME", "process PID NAME", one per line)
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
        | (map(if .kind == "container" then (if .eng == "docker" then "Docker" else "Podman" end) + " " + .name
               elif .kind == "unit" then "unit " + (.id | sub("\\.service$"; "")) else "process " + .id + " " + .name end) | join("\n")) as $who
        | {who: $who, parts: (map(.kind + " " + .id) | unique | join("\n")), src: ($d.src // "none"), db: ($d.db // ""), cp: ($d.cp // ""),
           dsn: ($d.dsn // ""), via: ($d.via // ""), fsd: (map(.fsd[]) | addrs), web: (map(.web[]) | addrs | split(",")[0] // ""),
           idle: (map(.env.CONNECTION_TIMEOUT_SECONDS // empty)[0] // ""), host: (map(.env.FSD_DOMAIN_NAME // .env.DOMAIN_NAME // empty)[0] // ""),
           url: (map(select(.role == "v0.1" and ((.env.TLS_ENABLED // "") | test("^(1|t|true)$"; "i"))) | .env.HTTP_DOMAIN_NAME // .env.DOMAIN_NAME // empty | "https://" + .)[0] // ""),
           tls: (map(select(.role == "v0.1" and (.env.TLS_CERT_FILE // "") != "") | .env.HTTP_DOMAIN_NAME // .env.DOMAIN_NAME // empty)[0] // ""),
           motd: (map(select(.role == "v0.1") | .env.MOTD // empty)[0] // ""),
           active: (if any(.[]; .active) then "1" else "0" end)}
        | to_entries[] | [$n, .key, .value] | @tsv'
}

legacy_title() { # N: what people read of server N, from its field who
    local kind a b count=0 engine='' all='' R
    while read -r kind a b; do
        case $kind in
        unit) tf_ T_legacy_service "$a" ;;
        process) tf_ T_legacy_program "$b" "$a" ;;
        *) engine=$kind R=$a ;;
        esac
        [ -z "$all" ] || tf_ T_legacy_and "$all" "$R"
        all=$R count=$((count + 1))
    done <<<"${LG["$1|who"]}"
    [ -z "$engine" ] || { tn_ T_legacy_containers "$count" "$engine" "$all"; all=$R; }
    LG["$1|title"]=$all
}
legacy_scan() {
    local n k v f
    declare -gA LG=()
    LG_N=0
    run_dir
    while IFS=$'\t' read -r n k v; do
        printf -v v '%b' "$v"
        LG["$n|$k"]=$v
        [ "$k" != who ] || legacy_title "$n"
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
        LG["$n|title"]=$T_legacy_postgres LG["$n|src"]=postgres LG["$n|dsn"]=$1 LG["$n|active"]=0
        # a password in the address would stay in the shell's history: it can be left out
        if ! grep -q '^PGPASSWORD=' <<<"$(dsn_pg_env "$1")"; then
            LG["$n|pw"]=${PGPASSWORD:-}
            if [ -z "${LG["$n|pw"]}" ] && [ "${UI_ACTIVE:-0}" = 0 ] && [ -t 0 ]; then
                read -rsp "$T_legacy_ask_password " f && echo >&2
                LG["$n|pw"]=$f
            fi
        fi
        return 0
        ;;
    esac
    f=$(as_root readlink -f "$1" 2>/dev/null)
    as_root test -f "$f" || { log "$(tf T_legacy_no_file "$1")"; return 1; }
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
            [ -f "${LG["$n|db"]}" ] || { log "$(tf T_legacy_no_database "${LG["$n|db"]}")"; return 1; }
            printf '%s\n' "${LG["$n|db"]}"
            return 0
        fi
        read -r eng name path <<<"${LG["$n|cp"]}"
        out=$(mktemp -d "$RUN/old.XXXXXX") || return 1
        $eng cp "$name:$path" "$out/openfsd.db" >/dev/null || { log "$(tf T_legacy_no_copy_out "$path" "$name")"; return 1; }
        $eng cp "$name:$path-wal" "$out/openfsd.db-wal" >/dev/null 2>&1
        printf '%s\n' "$out/openfsd.db"
        ;;
    postgres | mysql)
        out=$(mktemp "$RUN/export.XXXXXX") || return 1
        legacy_export "$n" "$out" || return 1
        printf '%s\n' "$out"
        ;;
    *) log "$T_legacy_nothing_there"; return 1 ;;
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
        dsn_pg_env "${LG["$n|dsn"]}" >"$ef" || { log "$T_legacy_bad_source"; return 1; }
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
    c=$(tail -n 2 "$err" | tr '\n' ' ')
    if [ "$src" = postgres ]; then src=PostgreSQL; else src=MySQL; fi # for people
    if [ -n "$host" ]; then log "$(tf T_legacy_unreadable_on "$src" "$host" "$c")"; else log "$(tf T_legacy_unreadable "$src" "$c")"; fi
    log "$(tf T_legacy_export_yourself "$SHARE/legacy-export.sh")"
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
    if [[ $l =~ \(\(\"([^\"]+)\",pid=([0-9]+) ]]; then printf '%s %s\n' "${BASH_REMATCH[1]}" "${BASH_REMATCH[2]}"; else printf '%s 0\n' "$T_legacy_another_program"; fi
}
# The ports the new server will listen on, "tcp 8000" lines, from the answers (W_*)
want_ports() {
    local a v=${W_V2:-$(env_or OPENFSD_V2_LISTEN :6810)}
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
        bad=1
        [ -z "${PORTS_QUIET:-}" ] || continue
        if [ "$PORT_PID" = 0 ]; then log "$(tf T_legacy_port_used_unknown "$port")"; else log "$(tf T_legacy_port_used "$port" "$PORT_NAME" "$PORT_PID")"; fi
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
        case $f in *$'\t'* | *$'\n'*) log "$(tf T_legacy_bad_name "$f")"; return 1 ;; esac
        l+=$'\t'$f
    done
    if { cat "$OLDD/parts" && printf '%s\n' "$l"; } >"$OLDD/parts.new" && sync "$OLDD/parts.new" &&
        [ "$(tail -n 1 "$OLDD/parts.new")" = "$l" ] && mv -f "$OLDD/parts.new" "$OLDD/parts" && sync "$OLDD"; then
        return 0
    fi
    rm -f "$OLDD/parts.new"
    log "$(tf T_legacy_cannot_write "$OLDD")"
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
        if exists "$2$s"; then log "$(tf T_legacy_in_the_way "$2$s")"; return 1; fi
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
        if exists "$1$s"; then log "$(tf T_legacy_both_there "$1$s" "$2$s")"; return 1; fi
        mv "$2$s" "$1$s" || return 1
    done
}
# Without such a record, one database takes the place of another so that at DB there is a whole one at every moment. After a
# power cut the server starts with the machine, before anything of ours, and would begin an empty one in an empty place.
#
# (root) db_replace DB FILE KEPT: a copy of FILE becomes the database; the one that was there is at KEPT
db_replace() {
    if ! db_ready "$2" "$1.restore"; then
        log "$(tf T_legacy_no_copy "$2" "$1.restore")"
        return 1
    fi
    if db_swap "$1" "$1.restore" "$3"; then return 0; fi
    rm -f "$1.restore"
    log "$(tf T_legacy_not_replaced "$2" "$1")"
    return 1
}
# (root) db_swap DB NEW KEPT: NEW, a file beside it, becomes the database; the one that was there is at KEPT
db_swap() {
    local s how="ln"
    db_twins "$1"
    if exists "$3" || exists "$3-wal"; then log "$(tf T_legacy_in_the_way "$3")"; return 1; fi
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
    log "$(tf T_common_cannot_write "$2")"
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
                readlink "/proc/$a/exe" >"$d/path" || { log "$(tf T_legacy_unknown_process "$a")"; return 1; }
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
    legacy_record "$n" || { log "$T_legacy_nothing_stopped"; return 1; }
    at recorded || return 1
    if grep -q $'^ours\t' "$OLDD/parts"; then systemctl stop openfsd.service || return 1; fi
    while read -r kind a b; do
        case $kind in
        container) $a stop "$b" >/dev/null || return 1; log "$(tf T_legacy_stopped_container "$b")" ;;
        unit) systemctl stop "$a" || return 1; log "$(tf T_legacy_stopped_service "$a")" ;;
        process)
            kill "$a" 2>/dev/null
            for ((i = 0; i < 100; i++)); do kill -0 "$a" 2>/dev/null || break; sleep 0.1; done
            kill -0 "$a" 2>/dev/null && kill -9 "$a"
            log "$(tf T_legacy_stopped_program "$(cat "$OLDD/process-$a/path")" "$a")"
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
        log "$T_legacy_starts_again"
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
    [ -f "$r" ] || { log "$T_legacy_nothing_to_undo"; return 1; }
    trap '' INT TERM HUP PIPE # not to be cut short in turn
    grep -qx 'done' "$r" && undo=0
    stamp=$(rec stamp) prev=$(rec before)
    if grep -qE $'^(container|unit|process)\t' "$r"; then log "$(tf T_legacy_back_server "$(cat "$OLDD/title" 2>/dev/null)")"; else log "$T_legacy_back_everything"; fi
    if [ "$HAS_SYSTEMD" = 1 ]; then
        if unit_is_ours "$UNIT"; then
            systemctl stop openfsd.service || { log "$T_legacy_does_not_stop"; return 1; }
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
            exists "$a.new-server.$stamp" && log "$(tf T_legacy_new_database_kept "$a.new-server.$stamp")"
            ;;
        owndb)
            [ $undo = 1 ] || continue
            if [ "$b" = - ]; then db_aside "$a" "$a.new-server.$stamp" || ok=0; else db_putback "$a" "$b" "$a.new-server.$stamp" || ok=0; fi
            exists "$a.new-server.$stamp" && log "$(tf T_legacy_made_database_kept "$a.new-server.$stamp")"
            ;;
        file)
            [ $undo = 1 ] || continue
            if [ "$b" = - ]; then rm -f "$a"; else put_file "$b" "$a" || ok=0; fi
            ;;
        owner) chown "$b" "$a" && chmod "$c" "$a" || ok=0 ;;
        esac
    done <"$r"
    if [ $ok = 0 ]; then
        log "$(tf T_legacy_back_failed "$r")"
        return 1
    fi
    at back-files || return 1
    if grep -q $'^place\t' "$r"; then
        # the new server's files make room again, and wait where setup finds them
        install -d -m 0755 "$SHARE/staged"
        if { bin_is_ours "$BIN" && ! put_file "$BIN" "$SHARE/staged/openfsd"; } ||
            { unit_is_ours "$UNIT" && ! put_file "$UNIT" "$SHARE/staged/openfsd.service"; }; then
            rm -rf "$SHARE/staged" # half of it is of no use
            log "$T_legacy_no_room_for_new"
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
    [ $ok = 1 ] || { log "$T_legacy_back_not_started"; return 1; }
    # it answers again
    line=$(cat "$OLDD/fsd" 2>/dev/null)
    line=${line%%,*}
    if [ -n "$line" ] && grep -qE $'^(container\t.*\ttrue(\t|$)|unit\t[^\t]*\tactive|process)' "$r"; then
        for ((i = 0; i < 60; i++)); do fsd_answers "$line" && break; sleep 0.5; done
        if fsd_answers "$line"; then
            log "$T_legacy_back_runs"
        else
            log "$(tf T_legacy_back_silent "$line")"
            up=0
        fi
    elif [ $up = 1 ]; then
        log "$T_legacy_back_as_before"
    elif [ -n "${HEALTH:-}" ]; then
        log "$(tf T_legacy_back_not_running "$HEALTH")"
    else
        log "$T_legacy_back_not_running_unknown"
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
        log "$(tf T_legacy_busy "$pid")"
        return 1
    fi
    log "$T_legacy_cut_short"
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
    log "$(tf T_legacy_started_again "$path" "$log")"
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
        log "$T_legacy_retired"
        grep -q $'^process\t' "$OLDD/parts" && log "$T_legacy_retired_program"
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
    legacy_unfinished || { log "$(tf T_legacy_no_record "$OLDD")"; return 1; }
    stamp=$(rec stamp)
    src=$(legacy_source "$n") || return 1
    db=$(env_or OPENFSD_STORE "$(env_or OPENFSD_DB "$DATA/openfsd.db")")
    case $db in
    postgres://* | postgresql://*) # it must be empty (migrate checks); the address has a password: not an argument
        OPENFSD_STORE=$db in_lang "$BIN" migrate "${sets[@]}" "$src"
        return
        ;;
    esac
    new=$db.incoming
    rm -f "$new" "$new-wal" "$new-shm" # an import that was cut short: never in use
    at import || return 1
    in_lang "$BIN" migrate --db "$new" "${sets[@]}" "$src" || return 1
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
        if [ $kind = olddb ]; then log "$(tf T_legacy_old_database_kept "$kept")"; else log "$(tf T_legacy_own_database_kept "$kept")"; fi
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
    printf '%s\n' "$T_legacy_move_failed"
    if legacy_undo; then
        printf '%s\n' "$(tf T_legacy_move_undone "$RUN_LOG")"
    else
        printf '%s\n' "$(tf T_legacy_move_half_undone "$RUN_LOG")" >&2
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
# spare may lag). CLUSTER_WHY says why not. A manager on another machine looks for "member ID " in it
# (cluster-caught-up), so it gets that as it is here, in every language.
cluster_caught_up() {
    local s id R
    CLUSTER_WHY=''
    s=$(cluster_status_leader) || { CLUSTER_WHY=$T_member_no_leader; return 1; }
    while read -r id; do
        tf_ T_member_behind "$id"
        [ -z "${OPENFSD_CTL_CALLER:-}" ] || R="member $id behind or away"
        CLUSTER_WHY+="${CLUSTER_WHY:+; }$R"
    done < <(printf '%s' "$s" | jq -r '
        .commit as $c | .members[] | select(.role != "spare")
        | select((.connected | not) or ((.match // $c) < $c) or ((.last_ack_ms // 0) > 3000)) | .id')
    [ -z "$CLUSTER_WHY" ]
}

# cluster_spare_me: can this member restart without the group losing its
# majority? The other voting members (voters and witnesses) that answer the
# leader must be a majority by themselves. CLUSTER_WHY says why not.
cluster_spare_me() {
    local s me l i id R count=0
    CLUSTER_WHY=''
    in_cluster || return 0
    if [ "$HAS_SYSTEMD" = 1 ] && ! systemctl is-active --quiet openfsd; then return 0; fi # it is down already
    me=$(env_or OPENFSD_CLUSTER_NODE_ID "")
    for i in 1 2 3 4 5; do
        s=$(ocluster status 2>/dev/null) && l=$(jq -r '.leader // 0' <<<"$s" 2>/dev/null) && [ -n "$l" ] || {
            CLUSTER_WHY=$(tf T_member_silent "$me")
            return 1
        }
        [ "$l" = 0 ] || break
        [ $i != 5 ] || return 0 # nobody leads, and this is no election (1 to 2 s): a restart cannot make it worse
        sleep 1
    done
    s=$(group_heard cluster_status_leader) && jq -e '.members | length > 0' >/dev/null 2>&1 <<<"$s" || {
        CLUSTER_WHY=$(tf T_member_leader_silent "$l" "$me")
        return 1
    }
    printf '%s' "$s" | jq -e --arg me "$me" '
        [.members[] | select(.raft == "voter" or .raft == "witness")] as $v
        | ([$v[] | select((.id|tostring) != $me and .connected and ((.last_ack_ms // 0) < 3000))] | length)
          >= (($v | length) / 2 | floor) + 1' >/dev/null && return 0
    l=''
    while read -r id; do
        tf_ T_member_name "$id"
        l+="${l:+, }$R" count=$((count + 1))
    done < <(printf '%s' "$s" | jq -r --arg me "$me" '.members[] | select((.raft == "voter" or .raft == "witness")
        and (.id|tostring) != $me and ((.connected | not) or ((.last_ack_ms // 0) >= 3000))) | .id')
    [ -z "$l" ] || { CLUSTER_WHY=$(tn T_member_no_majority "$count" "$l" "$me"); return 1; }
    # everyone is well, there are just too few of them: with two members this is the only way to ever restart one
    case $(jq '[.members[] | select(.raft == "voter" or .raft == "witness")] | length' <<<"$s") in
    1) log "$T_member_only_one" ;;
    *) log "$T_member_only_two" ;;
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
        s=$(group_heard cluster_status_leader) || die "$T_member_remove_no_leader"
        off=$(group_short "$s" "$id")
        s=$(group_names <<<"$off")
        [ -z "$off" ] || die "$(tn T_member_remove_others_away "$(grep -c '' <<<"$off")" "$s" "$id" "${off%% *}")"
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
    [ -n "$to" ] || { [ "$(jq '.members | length' <<<"$s")" = 1 ] || log "$T_member_nobody_to_lead"; return 0; }
    log "$(tf T_member_hands_over "$me" "$to")"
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
        [ "${1:-0}" = 0 ] || log "$T_update_lock_waits"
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
    tf T_update_undone "$v" "$(when "$(epoch "$at")")" "$why"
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
    update_lock || { UPDATE_WHY=$T_update_why_running; log "$(tf T_update_not "$UPDATE_WHY")"; return 1; }
    update_settle
    [ $? != 1 ] || { log "$(tf T_update_not "$UPDATE_WHY")"; return 1; }
    old=$(bin_version)
    d=$(bundle_unpack "$b") || { UPDATE_WHY=$(tf T_update_why_file "$b"); return 1; }
    new=$(bin_version "$d/openfsd")
    min=$(jq -r '.min_upgrade_from // empty' "$d/release.json" 2>/dev/null)
    rm -rf "$(dirname "$d")"
    if [ -n "$min" ] && [ "${UPDATE_FORCE:-0}" != 1 ] && [ "$new" != "$old" ] && ver_is_release "$old" && ver_lt "$old" "$min"; then
        UPDATE_WHY=$(tf T_update_why_too_old "$new" "$min" "$old")
        log "$(tf T_update_not_yet "$UPDATE_WHY" "$min")"
        return 1
    fi
    if [ "$new" = "$old" ]; then
        log "$(tf T_update_runs_already "$new")"
        ctl_install_from_bundle "$b"
        return 0
    fi
    if in_cluster && [ "${UPDATE_FORCE:-0}" != 1 ] && ! cluster_spare_me; then
        UPDATE_WHY=$CLUSTER_WHY
        log "$(tf T_update_not_cluster "$CLUSTER_WHY")"
        return 1
    fi
    if ! pre_update_backup "$old" && [ "${UPDATE_FORCE:-0}" != 1 ]; then
        UPDATE_WHY=$T_update_why_backup
        log "$T_update_not_backup"
        return 1
    fi
    log "$(tf T_update_starts "$old" "$new")"
    held update_swap "$b" "$old" "$new" || return
    update_unlock # the update is finished, whatever comes of the rest, and nobody has to wait for a download
    terrain_step || true
}
update_swap() { # BUNDLE OLD NEW (of update_apply): from the first change until the new version is checked, or the old one is back
    local b=$1 old=$2 new=$3 kind say
    if in_cluster; then
        cluster_caught_up || log "$(tf T_update_cluster_behind "$CLUSTER_WHY")"
        cluster_step_down
    fi
    if ! upd_begin "$old" "$new"; then
        UPDATE_WHY=$T_update_why_room
        log "$(tf T_update_not_installed "$new" "$UPDATE_WHY" "$old")"
        return 1
    fi
    kind=$(conf_or UPDATE_KIND "") say=$(conf_or UPDATE_STATUS "")
    upd_say unfinished "$(tf T_update_status_unfinished "$old" "$new" "$(when "$(now)")")"
    if ! { prev_aside && pre_update_named && upd_step STEP files && bundle_install "$b"; }; then
        UPDATE_WHY=$T_update_why_files
        as_root rm -f "$BIN.new" "$CTL.new"
        if [ "$(bin_version)" = "$old" ] || prog_put "$SHARE/openfsd.prev"; then
            if [ "$(upd_mark STEP)" = aside ]; then prev_return; else prev_back; fi
            version_note
            log "$(tf T_update_not_installed "$new" "$UPDATE_WHY" "$old")"
        else
            log "$(tf T_update_not_installed_lost "$new" "$UPDATE_WHY" "$old")"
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
    log "$(tf T_update_goes_back "$new" "$HEALTH" "$old")"
    rollback_binary
    update_undone $? "$old" "$new"
}
update_good() { # OLD NEW: the new version runs
    local i=0
    if in_cluster && ! is_witness; then
        while ! cluster_caught_up && [ $i -lt 60 ]; do
            [ $((i % 10)) != 1 ] || log "$(tf T_update_waits_core "$CLUSTER_WHY")"
            sleep 2; i=$((i + 1))
        done
    fi
    upd_conf LAST_UPDATE "$(date -u +%Y-%m-%dT%H:%M:%SZ) $1 -> $2"
    KV_MODE=0640 as_root_kv unset "$CONF" UPDATE_FAILED
    upd_good "$2"
    upd_say updated "$(tf T_update_status_updated "$1" "$2")"
    upd_end
    notice_settle "$2"
    log "$(tf T_update_updated "$2")"
}
update_later() { UPDATE_WHY=$T_update_why_shutdown; log "$T_update_later"; }
update_undone() { # STATUS OLD NEW: what is known when the way back is through (WHY in the record: what was wrong with NEW)
    if [ "$1" != 0 ] && sys_stopping; then update_later; return 1; fi
    UPDATE_WHY=$(upd_mark WHY)
    UPDATE_WHY=${UPDATE_WHY:-$T_update_why_cut}
    if [ "$1" = 0 ]; then log "$(tf T_update_runs_again "$2")"
    elif [ "$(bin_version)" = "$2" ]; then log "$(tf T_update_back_unwell "$2" "$HEALTH")"
    else log "$(tf T_update_back_failed "$2")"; fi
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
        upd_waits "$(tf T_update_waits_stopped "$(when "$(now)")" "$old" "$new")"
        return
    fi
    log "$(tf T_update_settles "$old" "$new")"
    as_root rm -f "$BIN.new" "$CTL.new"
    if [ "$cur" = "$old" ] && [ -z "$why" ]; then # the new program never got to its place
        srv_stopped || { srv_fresh; settle_wait || log "$(tf T_update_has_problem "$old" "$HEALTH")"; }
        if [ "$step" = aside ]; then prev_return; else prev_back; fi
        settle_held "$old" "$new"
        return 0
    fi
    if [ "$cur" != "$old" ]; then
        upd_ran "$new"; ran=$?
        HEALTH=''
        if [ -z "$cur" ]; then HEALTH=$T_update_why_damaged
        elif [ "$step" = check ] || [ $ran = 0 ] || srv_runs_it; then
            srv_fresh
            if settle_wait; then update_good "$old" "$new"; return 0; fi
            if sys_stopping; then update_later; return 1; fi
            if health_others; then
                if [ -x "$SHARE/openfsd.prev" ]; then upd_waits "$(tf T_update_waits_others_back "$new" "$new" "$old")"; else upd_waits "$(tf T_update_waits_others "$new")"; fi
                return
            fi
            upd_ran "$new"; ran=$?
        fi
        why=$HEALTH
        [ -n "$why" ] || if [ $ran = 1 ]; then why=$T_update_why_not_run; else why=$T_update_why_cut; fi
        if [ -z "$cur" ] && { [ $ran = 0 ] || [ ! -x "$SHARE/openfsd.prev" ]; }; then
            upd_waits "$T_update_waits_damaged"
            return
        elif [ "$(upd_mark UP)" = neither ]; then settle_neither "$old" "$new"; return
        elif [ $ran = 0 ]; then
            if [ -x "$SHARE/openfsd.prev" ]; then upd_waits "$(tf T_update_waits_problem_back "$new" "$(when "$(now)")" "$why" "$old")"; else upd_waits "$(tf T_update_waits_problem "$new" "$(when "$(now)")" "$why")"; fi
            return
        fi
        upd_step WHY "$why"
        if [ -n "$HEALTH" ]; then log "$(tf T_update_goes_back "$new" "$why" "$old")"
        elif [ $ran = 1 ]; then log "$(tf T_update_incomplete_never_ran "$new" "$old")"
        else log "$(tf T_update_incomplete "$new" "$old")"; fi
        ROLL_BAD=0 ROLL_DB=$ran rollback_binary || rc=1 up=1
        if [ "$(bin_version)" != "$old" ]; then
            upd_unstep WHY
            upd_waits "$(tf T_update_waits_back_failed "$new" "$why" "$old" "$LOGF")"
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
        [ $up = 0 ] || log "$(tf T_update_has_problem "$old" "$HEALTH")"
        prev_back
        settle_held "$old" "$new"
    fi
    return 0
}
settle_held() { # OLD NEW
    version_note
    upd_say held "$(tf T_update_status_cut "$1" "$2" "$1")"
    upd_end
    log "$(tf T_update_held "$2" "$1")"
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
    log "$(tf T_update_goes_forth "$old" "$HEALTH" "$new")"
    upd_step UP neither
    live_back
    ROLL_BAD=0 ROLL_DB=0 rollback_binary
    rc=$?
    upd_unstep WHY
    if [ $rc = 0 ]; then update_good "$old" "$new"; return 0; fi
    if sys_stopping; then update_later; return 1; fi
    settle_neither "$old" "$new"
}
settle_neither() { upd_waits "$(tf T_update_waits_neither "$2" "$(when "$(now)")" "$HEALTH" "$1" "$1")"; }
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
    [ "${HEALTH_KIND:-}" != others ] || return 0
    case $HEALTH in # what the server says in /readyz, in English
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
    log "$(tf T_update_db_restores "$(bin_version)")"
    svc_pause
    ! update_unfinished || upd_step ASIDE "$aside"
    root_fn db_replace "$db" "$f" "$aside" || { svc start 2>/dev/null; return 1; }
    ROLL_ASIDE=$aside
    log "$(tf T_update_db_restored "$f" "$aside")"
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
        log "$T_update_db_live"
        # the copy is still in the backups; only when somebody worked with this one, there is more in it
        if ! as_root test -s "$bad-wal" && as_root cmp -s "$bad" "$(cat "$SHARE/$PRE_UPDATE_FILE" 2>/dev/null)"; then as_root rm -f "$bad" "$bad-wal" "$bad-shm"
        else log "$(tf T_update_db_kept "$bad")"; fi
    else log "$(tf T_update_db_lost "$ROLL_ASIDE")"; fi
}
# back_tells OLD: what going back to OLD can do to the accounts, before anybody agrees to it. One sentence or nothing.
back_tells() {
    local f T R
    ! in_cluster && db_sqlite_path >/dev/null || return 0
    f=$(cat "$SHARE/$PRE_UPDATE_FILE" 2>/dev/null)
    [ -n "$f" ] && as_root test -f "$f" || return 0
    backup_words "$f" "$(as_root stat -c %Y "$f")"
    tf T_update_back_tells "$1" "$(when "$T")"
}

# Back to the version from before the last update (and forward again, when it is called twice). What it leaves is marked
# bad when it goes back, so that the next automatic update does not bring it again.
rollback_binary() {
    [ -x "$SHARE/openfsd.prev" ] || { log "$T_update_no_earlier"; return 1; }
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
            if [ -n "$old" ]; then log "$(tf T_update_back_level "$level" "$old" "$hi")"
            else log "$(tf T_update_back_level_unknown "$level" "$hi")"; fi
            return 1
        fi
    fi
    # what goes is kept, to go forward again: under a second name, which needs no room, or as a copy
    as_root rm -f "$gone"
    if [ -z "$cur" ]; then : # damaged: nothing to go forward to
    elif ! as_root ln "$BIN" "$gone" 2>/dev/null && ! as_root cp -p "$BIN" "$gone" 2>/dev/null; then
        as_root rm -f "$gone"
        if [ "${ROLL_SAFE:-0}" = 1 ]; then
            log "$(tf T_update_back_room "$cur")"
            return 1
        fi
        log "$(tf T_update_back_no_copy "$cur")"
    fi
    if ! prog_put "$SHARE/openfsd.prev"; then
        if [ -n "$old" ]; then log "$(tf T_update_back_not_placed "$old")"; else log "$T_update_back_not_placed_unknown"; fi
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
    upd_say updated "$(tf T_update_status_went "$cur" "$old")"
}
# rollback_try: rollback_binary, and back again when that version does not work and the one before did
rollback_try() { held rollback_swap; }
rollback_swap() {
    local cur old was=0 why first
    cur=$(bin_version)
    health && was=1
    ! update_unfinished || upd_step WHY "$T_update_why_somebody" # this is how that update ends
    ROLL_SAFE=$was rollback_binary && { upd_end; return 0; }
    why=$HEALTH
    if [ "$(bin_version)" = "$cur" ]; then ! update_unfinished || upd_unstep WHY; return 1; fi # it was refused, nothing has changed
    old=$(bin_version) first=$why
    if [ $was = 0 ] && [ -z "$ROLL_ASIDE" ]; then upd_end; log "$(tf T_update_back_neither "$old" "$why")"; return 1; fi
    log "$(tf T_update_goes_back "$old" "$why" "$cur")"
    # the copy from before the update did not help: with $cur comes the database that was live until now
    [ $was = 1 ] || ! update_unfinished || upd_step UP neither # and nothing goes back by itself any more
    live_back
    if rollback_binary; then log "$(tf T_update_back_undone "$old" "$why" "$cur")"
    elif [ $was = 1 ]; then log "$(tf T_update_back_lost "$old" "$why" "$cur" "$HEALTH")"
    elif [ "$HEALTH" = "$first" ]; then log "$(tf T_update_back_same "$old" "$cur" "$HEALTH" "$cur")"
    else log "$(tf T_update_back_both "$old" "$first" "$cur" "$HEALTH" "$cur")"; fi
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
    log "$(tf T_update_back_settled "$(bin_version)")"
    return 2
}
# rollback_same NOW BEFORE: (with the lock) the two versions are still those that somebody was asked about. An update can have
# begun or gone back while the question was open
rollback_same() {
    [ "$(bin_version)" = "$1" ] && { [ "$(cat "$SHARE/openfsd.prev.version" 2>/dev/null)" = "$2" ] || [ "$(bin_version "$SHARE/openfsd.prev")" = "$2" ]; } && return 0
    log "$(tf T_update_back_changed "$(bin_version)")"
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
    for a in "$@"; do case $a in --yes | -y) ASSUME_YES=1 ;; --force) force=1 ;; *) bad_use "$(tf T_update_bad_argument "$a")" ;; esac; done
    rollback_ready
    case $? in 1) return 1 ;; 2) health; return ;; esac
    [ -x "$SHARE/openfsd.prev" ] || die "$T_update_no_earlier"
    cur=$(bin_version)
    old=$(bin_version "$SHARE/openfsd.prev")
    if ver_lt "$old" "$cur"; then back="$(tf T_update_ask_back "$cur" "$old") $(back_tells "$old")"; else back=$(tf T_update_ask_forth "$old"); fi
    ask_first "$back $T_update_ask_restarts" if-asked
    update_lock || die "$T_update_running"
    rollback_go "$cur" "$old" $force || return 1
    log "$(tf T_update_runs_now "$old")"
    ver_lt "$old" "$cur" && log "$(tf T_update_not_again "$cur" "$cur")"
    return 0
}

# update_to VERSION: download and install it
update_to() {
    local b
    b=$(rel_fetch "$1" "$ARCH" "$CACHE/$1") || { UPDATE_WHY=$T_update_why_download; return 1; }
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
    [ $rc != 0 ] || say=$(tf T_update_is_out "$REL_TAG")${REL_WHY:+. $REL_WHY}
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
        v[0-9]* | [0-9]*) bad_use "$(tf T_update_bad_argument_version "$1")" ;;
        *) bad_use "$(tf T_update_bad_argument "$1")" ;;
        esac
        shift
    done
    installed || die "$T_update_none_here"
    if [ $check = 0 ] && update_unfinished; then
        update_lock 60 || die "$UPDATE_BUSY"
        update_settle
        [ $? != 1 ] || return 1
    fi
    cur=$(bin_version)
    if [ $check = 1 ]; then
        update_look
        case $? in
        0) printf '%s\n' "$(tf T_update_check_new "$REL_TAG" "$cur")"; [ -z "$REL_WHY" ] || printf '%s\n' "$REL_WHY" ;;
        1) printf '%s\n' "$REL_WHY" ;;
        *) die "$REL_WHY" ;;
        esac
        return 0
    fi
    [ -z "$bundle" ] || [ -f "$bundle" ] || wrong "$(tf T_update_no_file "$bundle")"
    UPDATE_FORCE=$force
    if [ $force = 0 ] && ! health; then
        die "$(tf T_update_not_unwell "$HEALTH")"
    fi
    if [ -n "$bundle" ]; then
        ask_first "$(tf T_update_ask_bundle "$(basename "$bundle")" "$cur") $UPDATE_TELL" if-asked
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
    [ "$version" != "$cur" ] || { log "$(tf T_update_runs_already "$cur")"; return 0; }
    ask_first "$(tf T_update_ask "$cur" "$version") $UPDATE_TELL" if-asked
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
    [ -n "$min" ] || die "$(tf T_update_no_version "$v" "linux-$ARCH" "https://github.com/$REPO/releases")"
    [ "${UPDATE_FORCE:-0}" = 0 ] || return 0
    min=${min% }
    if [ -n "$min" ] && ver_is_release "$cur" && ver_lt "$cur" "$min"; then die "$(tf T_update_too_old "$v" "$cur" "$min")"; fi
    if ver_is_release "$cur" && ver_lt "$v" "$cur"; then die "$(tf T_update_older "$v" "$cur" "$v" "$v")"; fi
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
v_channel() { ch_valid "$1" || { echo "$T_update_takes_channel"; return 1; }; }
v_window() { # HH-HH: from the first hour until the second one begins; or any
    [ "$1" = any ] && return 0
    [[ $1 =~ ^([0-9]{1,2})-([0-9]{1,2})$ ]] && [ $((10#${BASH_REMATCH[1]})) -le 23 ] && [ $((10#${BASH_REMATCH[2]})) -le 24 ] &&
        [ $((10#${BASH_REMATCH[1]} % 24)) != $((10#${BASH_REMATCH[2]} % 24)) ] && return 0
    [ "$1" = 0-24 ] || [ "$1" = 00-24 ] || { echo "$T_update_takes_window"; return 1; }
}
v_soak() { case $1 in "" | *[!0-9]* | ?????*) ;; *) [ $((10#$1)) -le 720 ] && return 0 ;; esac; echo "$T_update_takes_soak"; return 1; }
v_stagger() { case $1 in "" | *[!0-9]* | ?????*) ;; *) [ $((10#$1)) -le 720 ] && return 0 ;; esac; echo "$T_update_takes_stagger"; return 1; }
update_settings() {
    local k d fn note v
    U_NOTE=''
    while read -r k d fn note; do
        v=$(conf_or "$k" "$d")
        "$fn" "$v" >/dev/null || { U_NOTE+=". $(tf "$note" "$v" "$d")"; v=$d; }
        case $k in CHANNEL) U_CHANNEL=$v ;; WINDOW) U_WINDOW=$v ;; SOAK_HOURS) U_SOAK=$((10#$v)) ;; *) U_STAGGER=$((10#$v)) ;; esac
    done <<'LIST'
CHANNEL stable v_channel T_update_note_channel
WINDOW any v_window T_update_note_window
SOAK_HOURS 24 v_soak T_update_note_soak
STAGGER_MIN 30 v_stagger T_update_note_stagger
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
    update_lock || { log "$T_update_running"; return 0; }
    auto_say() { upd_say "$1" "$2$U_NOTE"; log "$(tf T_update_auto "$2$U_NOTE")"; }
    update_settle
    case $? in 0) ;; 2) return 0 ;; *) return 1 ;; esac
    cur=$(bin_version)
    update_look || { log "$(tf T_update_auto "$(conf_or UPDATE_STATUS "")")"; return 0; }
    if [ "$(conf_or AUTO_UPDATE on)" != on ]; then log "$(tf T_update_auto_off "$(conf_or UPDATE_STATUS "")")"; return 0; fi
    if ! ver_is_release "$cur"; then auto_say held "$(tf T_update_held_source "$cur" "$REL_TAG")"; return 0; fi
    # now only what has been out long enough
    rel_look "$cur" "$U_CHANNEL" "$U_SOAK" || { auto_say "$REL_KIND" "$REL_WHY"; return 0; }
    target=$REL_TAG
    if ! in_window "$(date +%H)" "$U_WINDOW"; then auto_say held "$(tf T_update_held_window "$target" "$U_WINDOW")"; return 0; fi
    at=$((REL_PUB + (U_SOAK * 60 + $(fleet_order_index) * U_STAGGER) * 60))
    if [ "$(now)" -lt $at ]; then auto_say held "$(tf T_update_held_turn "$target" "$(when $at)")"; return 0; fi
    if ! health; then auto_say held "$(tf T_update_held_problem "$target" "$HEALTH")"; return 0; fi
    if in_cluster && ! cluster_caught_up; then auto_say held "$(tf T_update_held_cluster "$target" "$CLUSTER_WHY")"; return 0; fi
    log "$(tf T_update_auto_installs "$target")"
    UPDATE_FORCE=0
    if update_to "$target"; then log "$(tf T_update_auto_updated "$target")"; return 0; fi
    case $(conf_or UPDATE_KIND "") in undone) log "$(tf T_update_auto "$(upd_undone)")" ;; *) auto_say held "$(tf T_update_held_failed "$target" "$UPDATE_WHY")" ;; esac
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
    no() { # WHY
        why=$(tf T_terrain_failed "$1" "sudo openfsdctl terrain")
        log "$why"
        [ ! -d "${RUN:-/nonexistent}" ] || printf '%s\n' "$why" >"$RUN/terrain-failed"
        exit 1
    }
    terrain_wanted && ! terrain_is "$T_AT" || exit 3
    install -d -m 0755 "$CACHE"
    exec 8>"$CACHE/terrain.lock"
    if have flock && ! flock -n 8; then log "$T_terrain_busy"; exit 4; fi
    clean() { rm -f "$CACHE/terrain.gz"; as_svc rm -f "$T_AT.part"; }
    clean # what an attempt that was killed has left takes room, too
    trap clean EXIT
    need=$((T_PACKED + T_SIZE / 1000000 + 200)) # and some room for the server
    for d in "$CACHE" "${T_AT%/*}"; do
        free=$(terrain_free_mb "$d")
        [ "${free:-$need}" -ge "$need" ] || no "$(tf T_terrain_no_space "$need" "$d" "$free")"
    done
    if [ -z "$gz" ]; then
        gz=$CACHE/terrain.gz
        log "$(tf T_terrain_fetching "$T_PACKED")"
        terrain_download "$gz" || no "$T_terrain_no_download"
    fi
    # written as the server's user: the folder is that user's. Never more than its size, whatever arrived
    gzip -dc "$gz" 2>/dev/null | head -c "$T_SIZE" | as_svc sh -c 'umask 077; cat >"$1"' sh "$T_AT.part"
    [ "${PIPESTATUS[2]}" = 0 ] || no "$(tf T_terrain_not_written "${T_AT%/*}")"
    terrain_is "$T_AT.part" || no "$T_terrain_damaged"
    as_svc mv -f "$T_AT.part" "$T_AT" || no "$T_terrain_not_placed"
    log "$(tf T_terrain_there "$T_AT")"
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
    log "$(tf T_terrain_cut_short "sudo openfsdctl terrain")"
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
# (root) At uninstall. By its contents: a file of the owner's own stays. The server's note that it has checked the file
# (find_terrain_note in src/main.c) goes with it, beside the database or, in a group, in the cluster directory.
terrain_remove() {
    terrain_wanted
    if terrain_is "$T_AT"; then rm -f "$T_AT"; fi
    rm -f "${T_AT%/*}/terrain.checked" "$(cluster_dir)/terrain.checked"
}
cmd_terrain() { # [need | take PACKED-FILE]
    local rc
    installed || die "$T_update_none_here"
    run_dir
    case ${1:-} in
    need) root_fn terrain_need; return ;;
    take) root_fn terrain_get "$2"; rc=$?; as_root rm -f "$2" ;;
    "") root_fn terrain_get; rc=$? ;;
    *) bad_use "$(tf T_nodecmd_unknown_argument "$1")" ;;
    esac
    terrain_ended $rc
    [ $rc != 4 ] || return 0
    [ $rc = 3 ] || return $rc
    log "$(tf T_terrain_nothing "OPENFSD_VOICE, OPENFSD_TERRAIN")"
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
    log "$(tf T_terrain_giving "$1")"
    gz=$(terrain_packed) && push_file "$(fleet_field "$1" 2)" "$gz" "$to" 0644 && node_ctl "$1" terrain take "$to" && return 0
    log "$(tf T_terrain_not_given "$1")"
    return 3
}
# After a change of the network that is finished: not one of its steps, for stopping one of those takes all of it back.
terrain_nodes() { # NAME...
    [ $# -gt 0 ] || return 0
    steps_reset
    step_add "$(tn T_terrain_step $# "$(printf '%s\n' "$@" | paste -sd, - | sed 's/,/, /g')")" fs_terrain "$@"
    steps_run "$T_terrain_step_title" "$T_terrain_step_intro" || true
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
    401:*CID*) echo "$T_api_wrong_password" ;;
    401:*) echo "$T_api_signed_out" ;;
    403:forbidden)
        if [ -z "$API_CID" ]; then echo "$T_api_forbidden"
        elif [ -z "$API_RATING" ]; then echo "$(tf T_api_forbidden_cid "$API_CID")"
        else echo "$(tf T_api_forbidden_rating "$API_CID" "$(rating_name "$API_RATING")")"; fi
        ;;
    403:*suspended*) echo "$T_api_suspended" ;;
    403:*"higher than your own"*) echo "$T_api_rating_too_high" ;;
    403:*"equal or higher"*) echo "$T_api_same_rating" ;;
    400:*"delete yourself"*) echo "$T_api_delete_self" ;;
    400:*"too long"*) echo "$T_api_too_long" ;;
    400:*"invalid JSON"*) echo "$T_api_bad_value" ;;
    400:*"not allowed"*) echo "$T_api_bad_character" ;;
    404:*allsign*) echo "$T_api_not_online" ;;
    404:*) echo "$T_api_gone" ;;
    429:*) echo "$T_api_too_many" ;;
    503:*) echo "$T_api_busy${e:+ ($e)}" ;;
    [1-9]*:?*) echo "$(tf T_api_other "$e")" ;;
    [1-9]*) echo "$(tf T_api_other_code "$API_CODE")" ;;
    *) echo "$T_api_no_answer" ;;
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
    need_api "$T_api_expired" || { API_CODE=401 API_BODY=''; return 1; }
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
    [ -n "$nodes" ] || [ "$(fleet_count)" = 0 ] || { log "$T_fleet_list_empty"; return 1; }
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
    log "$T_fleet_list_unwritten"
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
    *:*:*) ;;
    *@*:*) port=${t##*:}; t=${t%:*} ;;
    esac
    case $t in *@\[*\]) t=${t%%@*}@$(no_brackets "${t#*@}") ;; esac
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
        SSH_KIND=changed SSH_SHORT=$T_fleet_ssh_changed
        SSH_WHY=$(tf T_fleet_ssh_changed_why "$h")
        SSH_FIX=$T_fleet_ssh_changed_fix$'\n'"  ssh-keygen -R $(ssh_known_as "$1")"
        ;;
    *"Permission denied ("* | *"Too many authentication failures"* | *"no such identity"*)
        SSH_KIND=key SSH_SHORT=$T_fleet_ssh_key
        SSH_WHY=$(tf T_fleet_ssh_key_why "$h" "$user")
        SSH_FIX=$(ssh_key_fix "$1" "$user")
        ;;
    *"a password is required"* | *"a terminal is required"* | *"must have a tty"* | *"not in the sudoers"* | *"not allowed to execute"*)
        SSH_KIND=sudo SSH_SHORT=$T_fleet_ssh_sudo
        SSH_WHY=$(tf T_fleet_ssh_sudo_why "$h" "$user")
        SSH_FIX=$(tf T_fleet_ssh_sudo_fix "root@$h")$'\n'"  echo '$user ALL=(ALL) NOPASSWD: ALL' | sudo tee /etc/sudoers.d/openfsdctl"
        ;;
    *"sudo: not found"* | *"sudo: command not found"*)
        SSH_KIND=sudo SSH_SHORT=$T_fleet_ssh_no_sudo
        SSH_WHY=$(tf T_fleet_ssh_no_sudo_why "$user" "$h" "root@$h")
        ;;
    *"bash: not found"* | *"bash: command not found"*) SSH_KIND=other SSH_SHORT=$T_fleet_ssh_no_bash SSH_WHY=$(tf T_fleet_ssh_no_bash_why "$h") ;;
    *"Could not resolve hostname"* | *"ame or service not known"*) SSH_KIND=name SSH_SHORT=$T_fleet_ssh_name SSH_WHY=$(tf T_fleet_ssh_name_why "$h") ;;
    *"Connection refused"*) SSH_KIND=away SSH_SHORT=$T_fleet_ssh_refused SSH_WHY=$(tf T_fleet_ssh_refused_why "$h") ;;
    *"No route to host"* | *"Network is unreachable"*) SSH_KIND=away SSH_SHORT=$T_fleet_ssh_away SSH_WHY=$(tf T_fleet_ssh_no_route_why "$h") ;;
    '' | *"timed out"* | *"not responding"* | *"onnection closed"* | *"onnection reset"* | *"roken pipe"*)
        SSH_KIND=away SSH_SHORT=$T_fleet_ssh_away
        SSH_WHY=$(tf T_fleet_ssh_away_why "$h")
        ;;
    *"openfsdctl: No such file"* | *"openfsdctl: not found"*) SSH_KIND=other SSH_SHORT=$T_fleet_ssh_no_ctl SSH_WHY=$(tf T_fleet_ssh_no_ctl_why "$h") ;;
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
        printf '%s\n  ssh-keygen -t ed25519\n' "$T_fleet_ssh_key_make"
        return
    fi
    case $1 in *@*:*[0-9]) port=" -p ${1##*:}" ;; esac
    printf '%s\n  ssh-copy-id -i %s%s %s\n' "$T_fleet_ssh_key_copy" "$f" "$port" "$SSH_DEST"
    printf '%s\n  %s\n' "$(tf T_fleet_ssh_key_add "$home/.ssh/authorized_keys")" "$(cat "$f")"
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
    log "$(tf T_fleet_address_unwritten "$1")"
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
    [ -n "$t" ] || { log "$(tf T_fleet_no_address "$1")"; return 1; }
    ssh_to "$t" "$2"
}

# node_ctl NAME ARGS...: run `openfsdctl ARGS` on a node.
node_ctl() {
    local n=$1 q
    shift
    q=$(printf '%q ' "$@")
    node_ssh "$n" "OPENFSD_CTL_CALLER=1 OPENFSDCTL_LANG=$CTL_LANG $CTL $q"
}
target_ctl() { # TARGET ARGS... (a machine not in the inventory yet)
    local t=$1 q
    shift
    q=$(printf '%q ' "$@")
    ssh_to "$t" "OPENFSD_CTL_CALLER=1 OPENFSDCTL_LANG=$CTL_LANG $CTL $q"
}

# Copy a local file to TARGET as root (PATH there); checks its sha256.
push_file() { # TARGET LOCAL REMOTE MODE
    local want got
    want=$(sha256_of "$2")
    ssh_args "$1"
    own_group ssh "${SSH_ARGS[@]}" "$SSH_DEST" "$(ssh_sudo "$1")bash -c $(printf '%q' "cat > $3.part && chmod $4 $3.part && mv -f $3.part $3")" <"$2" || return 1
    got=$(ssh_to "$1" "sha256sum $3 | cut -d' ' -f1")
    [ "$want" = "$got" ] || { log "$(tf T_fleet_copy_damaged "$2" "$1")"; return 1; }
}

self_script() { self_file || { [ -f "$CTL" ] && echo "$CTL"; }; }

# Make sure TARGET has openfsdctl with our interface (or newer).
push_ctl() {
    local t=$1 theirs me
    me=$(self_script) || return 1
    theirs=$(ssh_to "$t" "sed -n 's/^    CTL_PROTO=\\([0-9]*\\).*/\\1/p' $CTL 2>/dev/null | head -n1")
    if [ -n "$theirs" ] && [ "$theirs" -gt "$CTL_PROTO" ]; then
        log "$(tf T_fleet_ctl_newer "$t" "$theirs" "$CTL_PROTO")"
        return 1
    fi
    [ "$theirs" = "$CTL_PROTO" ] && [ -z "${FORCE_PUSH:-}" ] && return 0
    ssh_to "$t" "install -d -m 0755 /usr/local/bin" && push_file "$t" "$me" "$CTL" 0755
}

# ---- bundles -------------------------------------------------------------------

# A bundle of what is installed here (binary, script, unit, tools).
bundle_make() { # OUT (bundle_for runs it as root on its own: it may use only the functions named there)
    local out=$1 d f rc
    d=$(mktemp -d) && mkdir "$d/openfsd" || return 1
    cp -p "$BIN" "$d/openfsd/openfsd"
    cp -p "$(self_script)" "$d/openfsd/install.sh"
    cp -p "$UNIT" "$d/openfsd/openfsd.service"
    for f in legacy-export.sh dns-route53; do [ ! -f "$SHARE/$f" ] || cp -p "$SHARE/$f" "$d/openfsd/"; done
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
        case $a in -*) bad_use "$(tf T_fleet_bundle_bad_option "$a")" ;; esac
        [ -z "$out" ] || bad_use "$T_fleet_bundle_one_file"
        out=$a
    done
    out=${out:-/tmp/openfsd-$(bin_version)-linux-$ARCH.tar.gz}
    [ -d "$(dirname -- "$out")" ] || wrong "$(tf T_fleet_bundle_no_folder "$(dirname -- "$out")")"
    [ ! -d "$out" ] || wrong "$(tf T_fleet_bundle_is_folder "$out")"
    bundle_make "$out" || die "$(tf T_fleet_bundle_unwritten "$out")"
    log "$(tf T_fleet_bundle_made "tar -xzf $(basename -- "$out") && sudo bash openfsd/install.sh install --bundle $(basename -- "$out")")"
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
    log "$(tf T_fleet_bundle_none "$ver" "$tarch")"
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
    local n i=0 R
    fleet_ask "$@"
    [ $# -gt 0 ] || FACTS=()
    while :; do
        fleet_heard
        [ "$ASK_OPEN" -gt 0 ] || return 0
        if [ "${UI_ACTIVE:-0}" = 1 ]; then
            i=$((i + 1))
            tf_ T_fleet_asking "$G_ELL"
            UI_BODY=("" "  $C_ACC${G_SPIN[i % ${#G_SPIN[@]}]}$C_0 $R")
            tf_ T_fleet_asking_hint "$(printf '%s, ' "${!ASK_PID[@]}" | sed 's/, $//')"
            UI_HINT=$R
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
    me=$(self_script) || { log "$T_fleet_no_script"; return 1; }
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
v_node() { case $1 in "" | [!A-Za-z0-9]* | *[!A-Za-z0-9._-]*) echo "$T_fleet_name_takes"; return 1 ;; esac; [ ${#1} -le 40 ] || { echo "$T_fleet_name_takes_length"; return 2; }; } # status 2: too long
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
    v_node "$1" >/dev/null
    why=$?
    if [ $why = 1 ]; then VET_NO=$(tf T_fleet_vet_name "$1")
    elif [ $why = 2 ]; then VET_NO=$(tf T_fleet_vet_name_length "$1")
    elif [ "${TF[systemd]:-0}" != 1 ]; then if [ -n "${TF[os]:-}" ]; then VET_NO=$(tf T_fleet_vet_system "${TF[os]}"); else VET_NO=$T_fleet_vet_system_unknown; fi
    elif installed && [ "${TF[mark]:-}" = "$(machine_mark)" ]; then VET_NO=$T_fleet_vet_self
    elif [ -n "$k" ] && n=$(fleet_nodes | awk -F'\t' -v k="$k" '$10==k{print $1}') && [ -n "$n" ]; then
        VET_NO=$(tf T_fleet_vet_member "$n" "$n" "$n")
    elif [ -n "$(fleet_field "$1" 1)" ]; then VET_NO=$(tf T_fleet_vet_name_taken "$1" "$(fleet_field "$1" 2)")
    fi
    [ -z "$VET_NO" ] || return 1
    [ "${TF[installed]:-0}" = 1 ] || return 0
    v=$(fleet_version)
    if ver_is_release "$v" && ver_is_release "${TF[version]:-}" && ver_lt "$v" "${TF[version]}"; then
        VET_NO=$(tf T_fleet_vet_newer "${TF[version]}" "$v")
        return 1
    fi
    if [ "${TF[active]:-}" = active ]; then
        k=${TF[cluster_id]:-}
        if [ -n "$k" ] && group_ours; then
            # an addition that did not finish: it has the network's own data
            case $2 in voter | witness | spare) return 0 ;; esac
            VET_GHOST=$(tr ',' '\n' <<<"${TF[cluster_members]:-}" | awk -F= -v i="${TF[cluster_node]:-}" '$1==i{print $2}')
            VET_ASK=$T_fleet_vet_unfinished
            return 0
        fi
        v=${TF[fsd_clients]:-0}
        case ${k:+group}${TF[role]:-all} in
        group*) if [ "$v" = 0 ]; then VET_ASK=$(tf T_fleet_vet_runs_group "$k"); else VET_ASK=$(tn T_fleet_vet_runs_group_clients "$v" "$k" "$v"); fi ;;
        edge) if [ "$v" = 0 ]; then VET_ASK=$T_fleet_vet_runs_edge; else VET_ASK=$(tn T_fleet_vet_runs_edge_clients "$v" "$v"); fi ;;
        relay) if [ "$v" = 0 ]; then VET_ASK=$T_fleet_vet_runs_relay; else VET_ASK=$(tn T_fleet_vet_runs_relay_clients "$v" "$v"); fi ;;
        *) if [ "$v" = 0 ]; then VET_ASK=$T_fleet_vet_runs_own; else VET_ASK=$(tn T_fleet_vet_runs_own_clients "$v" "$v"); fi ;;
        esac
    elif [ "${TF[own_data]:-}" = 1 ] && [ "${TF[role]:-all}" = all ]; then VET_ASK=$T_fleet_vet_stopped
    fi
    [ -n "$VET_ASK" ] || return 0
    if [ "${TF[active]:-}" != active ] || [ "${TF[fsd_clients]:-0}" = 0 ]; then VET_ASK+=" $T_fleet_vet_takes"; else VET_ASK+=" $T_fleet_vet_takes_clients"; fi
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
            [ -z "$host" ] || [ -z "$key" ] || l="openfsd://$(in_url "$host"):${port:+${port##*:}}#$key"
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
    [ -z "$newer" ] || { log "$(tf T_fleet_list_newer_there "${newer#, }")"; return 1; }
    [ ${#pids[@]} = 0 ] && return 0
    log "$(tn T_fleet_list_not_sent ${#pids[@]} "$(printf '%s, ' "${pids[@]}" | sed 's/, $//')")"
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
    fleet_take "$best" && log "$(tf T_fleet_list_taken "$best")"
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
    local n i=0 what ours theirs
    # the columns 3 to 10 of the list
    local -a texts=(T_fleet_differs_ssh T_fleet_differs_role T_fleet_differs_host T_fleet_differs_number T_fleet_differs_region T_fleet_differs_member T_fleet_differs_kind T_fleet_differs_cluster)
    [ "$1" != here ] || texts=(T_fleet_differs_here_ssh T_fleet_differs_here_role T_fleet_differs_here_host T_fleet_differs_here_number T_fleet_differs_here_region T_fleet_differs_here_member T_fleet_differs_here_kind T_fleet_differs_here_cluster)
    run_dir
    for n in "$1" "$2"; do
        i=$((i + 1))
        if [ "$n" = here ]; then cat "$FLEET"; else SSH_QUICK=1 node_ssh "$n" "cat $ETC/fleet.conf" </dev/null 2>/dev/null; fi | grep '^node' >"$RUN/list.$i"
    done
    awk -F'\t' '
        NR==FNR{one[$2]=$0; next}
        {if(!($2 in one)){print "second\t" $2; next}
         split(one[$2], o, "\t"); for(i=3;i<=NF;i++) if(o[i]!=$i && i<11) print i "\t" $2 "\t" o[i] "\t" $i; delete one[$2]}
        END{for(n in one) print "first\t" n}' "$RUN/list.1" "$RUN/list.2" |
        while IFS=$'\t' read -r what n ours theirs; do
            case $what:$1 in
            second:*) tf T_fleet_differs_only "$n" "$2" ;;
            first:here) tf T_fleet_differs_here_only "$n" ;;
            first:*) tf T_fleet_differs_only "$n" "$1" ;;
            *:here) tf "${texts[what - 3]}" "$n" "$ours" "$theirs" "$2" ;;
            *) tf "${texts[what - 3]}" "$n" "$ours" "$1" "$theirs" "$2" ;;
            esac
            echo
        done
}
# Before the list is changed: is it the newest one?
fleet_newest() {
    local n
    fleet_refresh
    if ! fleet_adopt; then
        if [ "${SYNC_CLASH[0]}" = here ]; then log "$(tf T_fleet_list_clash_here "${SYNC_CLASH[1]}")"; else log "$(tf T_fleet_list_clash "${SYNC_CLASH[@]}")"; fi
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
        cur=$(node_ctl "$n" get OPENFSD_EDGE_KEYS) || { log "$(tf T_fleet_settings_unread "$n")"; return 1; }
        want=$cur
        [ "$cur" = any ] || {
            for k in $(fleet_edge_keys | tr ',' ' '); do want=$(list_add "$want" "$k"); done
            for k in $(awk -F'\t' '$1=="gone"{print $2}' "$FLEET" | tr ',' ' '); do want=$(list_del "$want" "$k"); done
        }
        [ "$want" = "$cur" ] || { echo "$(tf T_fleet_mend_keys "$n")"; set+=(OPENFSD_EDGE_KEYS="$want"); }
        ;;
    edge | relay)
        cur=$(node_ctl "$n" get OPENFSD_CORE) || { log "$(tf T_fleet_settings_unread "$n")"; return 1; }
        want=$(fleet_core_links)
        [ "$(same_list "$cur")" = "$(same_list "$want")" ] || { echo "$(tf T_fleet_mend_core "$n")"; set+=(OPENFSD_CORE="$want"); }
        ;;
    esac
    if [ -n "$(fleet_field "$n" 7)" ]; then
        cur=$(node_ctl "$n" get OPENFSD_CLUSTER_PEERS) || { log "$(tf T_fleet_settings_unread "$n")"; return 1; }
        want=$(fleet_peers)
        # the group keeps its members itself: this is for the next start. Not from a list that has gaps
        case $want in *@-* | *'#-'* | "") want=$cur ;; esac
        [ "$(same_list "$cur")" = "$(same_list "$want")" ] || { echo "$(tf T_fleet_mend_members "$n")"; node_ctl "$n" set --no-restart OPENFSD_CLUSTER_PEERS="$want" || return 1; }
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
        { [ "$1" = here ] || fleet_take "$1"; } && fleet_nodes >"$RUN/keep" && fleet_write <"$RUN/keep" || { log "$(tf T_fleet_list_unread "$1")"; return 1; }
    else fleet_adopt || return 2; fi
    for n in $(fleet_names); do [ -n "$(fleet_fact "$n" seen)$(fleet_fact "$n" unreachable)" ] || fleet_refresh "$n"; done
    rm -f "$RUN"/{plan,done,failed,left,unsent,key-open,broken,alone,dropped}
    fleet_learn
    # the group is in the list: what was kept to undo it would only undo later settings
    ! fleet_has_cluster || ! installed || ! as_root test -e "$ENVF.before-group" || group_forget
    steps_reset
    S_AFTER="now_ $(printf '%q' "$T_fleet_sync_stopped")"
    while IFS=$'\t' read -r num n other; do
        i=$((i + 1))
        step_add "$(tf T_fleet_step_number "$n" "$other" "$num")" fs_roll "$n" fs_renumber "$n" "$(next_edge_id $i)"
    done < <(fleet_clashes)
    while read -r n num other; do
        [ "$other" = true ] || step_add "$(tf T_fleet_step_ghost "$n" "$num")" fs_ghost_drop "$num" "$num"
    done < <(fleet_ghosts)
    for n in $(fleet_names); do step_add "$(tf T_fleet_step_mend "$n")" fs_mend "$n"; done
    step_add "$T_fleet_step_copy_list" fleet_push
    steps_run "$T_fleet_sync_title" "$T_fleet_sync_intro" || return 1
    fleet_refresh
    ROLL_SAID=''
    for n in $(fleet_names); do
        fleet_state "$n"
        [ "$(fleet_fact "$n" unreachable)" = 1 ] || case $NS_KIND in ok | '') ;; *) ROLL_SAID+=" $(tf T_fleet_sync_unwell "$n" "${NS_WHY:-$NS_WORD}")"; ROLL_SAID=${ROLL_SAID%.}. ;; esac
    done
    while read -r n num other; do ROLL_SAID+=" $(ghost_text "$n" "$num" "$other")"; done < <(fleet_ghosts)
    [ -z "$ROLL_SAID" ] || { ROLL_SAID=$(tf T_fleet_sync_but "${ROLL_SAID# }"); return 1; }
    ROLL_SAID=$T_fleet_sync_done
    [ ! -s "$RUN/left" ] || { n=$(roll_names left) ROLL_SAID=$(tn T_fleet_sync_left "$(names_count "$n")" "$n"); return 1; }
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
    [ -n "$t" ] || { t=root@$(primary_ip); log "$(tf T_fleet_self_listed "$me" "$t" "$me")"; }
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
    e=$(mktemp) || { log "$T_fleet_no_tmp"; return 1; }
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
        SSH_KIND=noise SSH_SHORT=$T_fleet_ssh_noise
        SSH_WHY=$(tf T_fleet_ssh_noise_why "${SSH_DEST#*@}" "$(grep . <<<"$out" | head -n 1 | cut -c1-40)")
        SSH_FIX=$T_fleet_ssh_noise_fix$'\n'"  [ -t 1 ] || return"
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
    [ -n "$v" ] || { log "$T_fleet_version_unknown"; return 1; }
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
    log "$(tf T_fleet_aside_failed "$2")"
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
    if [ -z "$d" ]; then target_ctl "$1" stop-disable && now_ "$(tf T_fleet_release_stopped "$2")"; return; fi
    if ran=$(ssh_to "$1" "ETC=$ETC DATA=$DATA; $(declare -f aside_back_sh); aside_back_sh $d"); then
        if [ "$ran" != ran ]; then
            target_ctl "$1" stop-disable && ssh_to "$1" "rm -rf $d" && now_ "$(tf T_fleet_release_as_before "$2")" && return
            now_ "$(tf T_fleet_release_not_stopped "$2")"
            return 1
        fi
        ssh_to "$1" "systemctl enable -q openfsd; systemctl is-active -q openfsd" || target_ctl "$1" restart >/dev/null
        ran=$?
        ssh_to "$1" "rm -rf $d" || ran=1
        [ $ran != 0 ] || { now_ "$(tf T_fleet_release_runs "$2")"; return 0; }
        now_ "$(tf T_fleet_release_not_running "$2")"
        return 1
    fi
    now_ "$(tf T_fleet_release_failed "$2" "$d")"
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
    [ -z "$off" ] || FLEET_ASK=$(tn T_fleet_add_ask "$(names_count "${off#, }")" "${off#, }")
}
fs_cores_accept() { # KEY. CORE_FORCE=1: also while a server of the core is off (fleet_add_ask)
    local n got=''
    for n in $(fleet_cores); do
        node_there "$n" || { fs_left_out "$n" "$T_fleet_left_key"; continue; }
        log "$(tf T_fleet_key_accepts "$n")"
        node_ctl "$n" list-add OPENFSD_EDGE_KEYS "$1" ${CORE_FORCE:+--force} || return 1
        got=1
    done
    [ -n "$got" ] || { log "$T_fleet_core_away"; return 1; }
}
fs_cores_forget() { # KEY [now]: from the next restart of the core on. now: they restart, one at a time, when all of them are there
    local n now=${2:-}
    for n in $(fleet_members); do node_there "$n" || now=''; done
    [ -n "$now" ] || : >"$RUN/key-open"
    for n in $(fleet_cores); do
        node_there "$n" || { fs_left_out "$n" "$T_fleet_left_old_key"; continue; }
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
        if is_secret "$k" "$v" && ! takes_stdin "$2" /; then log "$(tf T_fleet_secret_not_copied "$k")"; echo "${k#OPENFSD_}" >>"$RUN/unsent"; continue; fi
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
        ! is_secret "${kv%%=*}" "${kv#*=}" || { log "$(tf T_fleet_secret_refused "${kv%%=*}" "$n" "$n")"; return 1; }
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
    case $TARGET_HEALTH in "it does not start"*) log "$(tf T_fleet_no_start "$2" "${TARGET_HEALTH#it does not start: }")"; return 1 ;; esac
    return 2
}
target_wait() { # TARGET NAME: until it is healthy, 20 s at most
    local i
    for i in $(seq 1 20); do
        target_runs "$1" "$2" && return 0
        [ $? = 2 ] || return 1
        sleep 1
    done
    log "$(tf T_fleet_not_healthy "$2" "$TARGET_HEALTH")"
    return 1
}
fs_start_edge() { # TARGET ROLE EDGE_ID REGION HOST NAME
    local links i port
    links=$(fleet_core_links)
    [ -n "$links" ] || { log "$T_fleet_no_link"; return 1; }
    shared_from "$(member_to_ask || fleet_cores | head -n1)" "$1" || { log "$T_fleet_core_unread"; return 1; }
    # the empty ones: settings of what it may have been before
    target_set "$1" "$6" OPENFSD_ROLE="$2" OPENFSD_CORE="$links" OPENFSD_EDGE_ID="$3" OPENFSD_REGION="$4" \
        OPENFSD_V2_PUBLIC_HOST="$5" OPENFSD_CLUSTER_ID= OPENFSD_CLUSTER_NODE_ID= \
        OPENFSD_CLUSTER_PEERS= OPENFSD_CLUSTER_LISTEN= OPENFSD_EDGE_KEYS= "${SHARED[@]}" || return 1
    for ((i = 0; i < ${EDGE_WAIT:-25}; i++)); do
        target_runs "$1" "$6" && return 0
        [ $? = 2 ] || return 1
        [ $i != 3 ] || log "$T_fleet_edge_waits"
        sleep 1
    done
    links=$(tr ',' '\n' <<<"$links" | sed 's|^openfsd://||;s|#.*||' | paste -sd, - | sed 's/,/, /g') port=${links##*:}
    case $links in *:[0-9]*) ;; *) port=6810 ;; esac # a link without one
    log "$(tf T_fleet_edge_outside "$6" "${EDGE_WAIT:-25}" "$TARGET_HEALTH" "$links")"
    log "$(tf T_fleet_edge_port "$port" "$(fleet_cores | paste -sd, - | sed 's/,/, /g')" "$6" "$(fleet_cores | head -n1)")"
    return 1
}

# Restart the edges and relays one at a time with new core links.
edges_pick() { if [ -z "$(fleet_edges)" ]; then printf '%s' "$1"; else printf '%s' "$2"; fi; } # TEXT TEXT-WHEN-EDGES-RESTART
edges_text() { [ -z "$(fleet_edges)" ] || printf ' %s' "$T_fleet_edges_restart"; }
fs_edges_relink() {
    local n links
    links=$(fleet_core_links)
    for n in $(fleet_edges); do
        node_there "$n" || { fs_left_out "$n" "$T_fleet_left_links"; continue; }
        log "$(tf T_fleet_edge_links "$n")"
        node_ctl "$n" set OPENFSD_CORE="$links" || return 1
    done
}

# fleet_add TARGET NAME ROLE HOST REGION [CLUSTER_ADDR]
# ROLE: edge, relay (a new edge), voter, witness or spare (a new member of the
# core group; the group must exist: see fleet_make_group). When a step fails,
# what was done is taken back, so that it can simply be tried again.
fleet_add() {
    local t=$1 n=$2 role=$3 host=$4 region=$5 caddr=${6:-} id='' num num2 start intro
    run_dir
    rm -f "$RUN"/{plan,done,failed,left,unsent,key-open,broken,alone,dropped}
    num=$(next_edge_id)
    steps_reset
    step_add "$(tf T_fleet_step_connect "$t")" fs_connect "$t"
    [ -z "${caddr:-${VET_GHOST:-}}" ] || step_add "$T_fleet_step_ghost_look" fs_ghost_drop "${caddr:-$VET_GHOST}" "$n"
    step_add "$(tf T_fleet_step_install_version "$(fleet_version)" "$n")" fs_install "$t" "$n"
    step_add "$T_fleet_step_keys" fs_key "$t" "$n"
    case $role in
    edge | relay)
        if [ "$role" = edge ]; then start=$(tf T_fleet_step_start_edge "$n" "$num") intro=$(tf T_fleet_add_intro_edge "$t")
        else start=$(tf T_fleet_step_start_relay "$n" "$num") intro=$(tf T_fleet_add_intro_relay "$t"); fi
        step_add "$(tf T_fleet_step_accept "$n")" fs_add_edge_accept "$n"
        step_add "$start" fs_start_edge "$t" "$role" "$num" "$region" "$host" "$n"
        step_add "$T_fleet_step_firewall" target_ctl "$t" firewall
        step_add "$(tf T_fleet_step_list "$n")" fs_record "$n" "$t" "$role" "$host" "$num" "$region" "" "" ""
        ;;
    voter | witness | spare)
        fleet_has_cluster || { log "$T_fleet_add_no_group"; return 1; }
        id=$(next_cluster_node) num2=$(member_to_ask) && num2=$(group_ids "$num2" | sort -n | tail -n 1 | cut -d' ' -f1)
        [ "${num2:-0}" -lt "$id" ] || id=$((num2 + 1))
        case $role in
        voter) start=$(tf T_fleet_step_start_voter "$n" "$id") intro=$(tf T_fleet_add_intro_voter "$t") ;;
        witness) start=$(tf T_fleet_step_start_witness "$n" "$id") intro=$(tf T_fleet_add_intro_witness "$t") ;;
        *) start=$(tf T_fleet_step_start_spare "$n" "$id") intro=$(tf T_fleet_add_intro_spare "$t") ;;
        esac
        step_add "$T_fleet_step_cluster_key" fs_cluster_key "$t" "$n"
        step_add "$T_fleet_step_member_ports" fs_cluster_firewall "$t" "$caddr"
        step_add "$(tf T_fleet_step_claim "$id")" fs_claim_member "$id"
        step_add "$start" fs_member_start "$t" "$n" "$id" "$role" "$caddr" "$host" "$num"
        step_add "$(tf T_fleet_step_join "$id")" fs_member_add "$n" "$id" "$role" "$caddr" "$t"
        [ "$role" = witness ] || step_add "$T_fleet_step_firewall" target_ctl "$t" firewall
        step_add "$(tf T_fleet_step_list "$n")" fs_record "$n" "$t" "$( [ "$role" = witness ] && echo witness || fleet_field "$(fleet_members | head -n1)" 3)" "$host" "$num" "" "$id" "$role" "$caddr"
        [ "$role" = voter ] && step_add "$(edges_pick "$T_fleet_step_tell_new" "$T_fleet_step_tell_new_restart")" fs_edges_relink
        ;;
    *) log "$(tf T_fleet_add_bad_role "$role")"; return 1 ;;
    esac
    step_add "$T_fleet_step_copy_list" fleet_push
    S_AFTER="fs_add_undo $(printf '%q ' "$t" "$n" "$role" "$id" "$caddr")"
    steps_run "$(tf T_fleet_add_title "$n")" "$intro" || return 1
    terrain_nodes "$n"
    ROLL_SAID=$(tf T_fleet_add_done "$n")
    said_missing
}
fs_add_undo() { # TARGET NAME ROLE MEMBER-ID CLUSTER_ADDR
    local m
    if [ -n "$(fleet_field "$2" 1)" ]; then now_ "$(tf T_fleet_add_undo_member "$2")"; return; fi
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
                now_ "$(tf T_fleet_add_undo_stays "$2" "$4")"
                return
            fi
            fs_peers_drop "$4"
        fi
        ;;
    esac
    if [ ! -e "$RUN/$2.installed" ]; then now_ "$(tf T_fleet_add_undo_nothing "$2")"; return; fi
    fs_uninstall "$1" "$2" || return
    if [ -e "$RUN/key-open" ]; then now_ "$(tf T_fleet_add_undone_key "$2")"; else now_ "$(tf T_fleet_add_undone "$2")"; fi
}
fs_add_edge_accept() { : >"$RUN/$1.accepted"; fs_cores_accept "$(cat "$RUN/$1.v2key")"; }
fs_record() { # NAME SSH ROLE HOST EDGE REGION CNODE CROLE CADDR
    local ck=''
    [ -f "$RUN/$1.ckey" ] && ck=$(cat "$RUN/$1.ckey")
    fleet_upsert "$1" "$2" "$3" "$4" "$5" "$6" "$7" "$8" "$9" "$(cat "$RUN/$1.v2key" 2>/dev/null)" "$ck"
}

fs_member_start() { # TARGET NAME ID ROLE CADDR HOST EDGE-NUMBER
    local t=$1 n=$2 id=$3 role=$4 caddr=$5 host=$6 num=$7 peers suffix first cid erole ekeys
    first=$(member_to_ask) || { log "$T_fleet_no_member"; return 1; }
    cid=$(node_ctl "$first" get OPENFSD_CLUSTER_ID) && [ -n "$cid" ] && erole=$(node_ctl "$first" get OPENFSD_ROLE) &&
        ekeys=$(node_ctl "$first" get OPENFSD_EDGE_KEYS) || { log "$(tf T_fleet_settings_unread "$first")"; return 1; }
    suffix=''
    [ "$role" != voter ] && suffix="/$role"
    peers=$(list_add "$(fleet_peers)" "$id@$caddr#$(cat "$RUN/$n.ckey")$suffix")
    shared_from "$first" "$t" || { log "$(tf T_fleet_settings_unread "$first")"; return 1; }
    target_set "$t" "$n" OPENFSD_CLUSTER_ID="$cid" OPENFSD_CLUSTER_NODE_ID="$id" OPENFSD_CLUSTER_PEERS="$peers" \
        OPENFSD_CLUSTER_DIR="$DATA/cluster" OPENFSD_CLUSTER_LISTEN="[::]:${caddr##*:}" \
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
    first=$(member_to_ask) || { log "$T_fleet_no_member"; return 1; }
    spec="$2@$4#$(cat "$RUN/$1.ckey")/$3"
    group_has "$first" "$2" # adding a number again would replace that member's address and key
    case $? in
    0) log "$(tf T_fleet_member_taken "$2")"; return 1 ;;
    2) log "$(tf T_fleet_member_unknown "$first")"; return 1 ;;
    esac
    : >"$RUN/$1.member"
    node_ctl "$first" cluster add "$spec" || return 1
    # every member keeps the full list for its next start
    for m in $(fleet_members); do
        node_there "$m" || { fs_left_out "$m" "$T_fleet_left_member"; continue; }
        node_ctl "$m" list-add OPENFSD_CLUSTER_PEERS "${spec%/voter}" --no-restart || return 1
    done
    log "$(tf T_fleet_member_waits "$2")"
    for i in $(seq 1 90); do
        if group_connected "$first" "$2"; then
            if why=$(node_ctl "$first" cluster-caught-up 2>/dev/null); then why=''; fi
            # members that were off before are not what we wait for
            case $why in "" | "member "*) case $why in *"member $2 "*) ;; *) target_wait "$5" "$1"; return ;; esac ;; esac
        elif [ "$i" -gt 20 ]; then
            # one that never reaches the group is stopped and started again by systemd: that is not the reason
            target_runs "$5" "$1" >/dev/null 2>&1
            case $TARGET_HEALTH in *"stops right after it starts") group_blocked "$1" "$4" ;; "it does not start"*) log "$(tf T_fleet_no_start "$1" "${TARGET_HEALTH#it does not start: }")" ;; *) group_blocked "$1" "$4" ;; esac
            return 1
        fi
        sleep 2
    done
    log "$(tf T_fleet_member_slow "$2")"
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
        said+=", ${n:-$(tf T_fleet_member_at "$id" "${addr%:*}")}"
    done
    printf '%s' "${said#, }"
}
group_no_text() { # NAME AWAY (a, b): why NAME stays, and what can be done
    local first=${2%%, *}
    if [ -z "$(fleet_field "$first" 1)" ]; then tn T_fleet_member_needed_sync "$(names_count "$2")" "$1" "$2" "$1" "$2" # no name: no list has it
    else tn T_fleet_member_needed "$(names_count "$2")" "$1" "$2" "$1" "$2" "$first"; fi
}
names_count() { local c=${1//[!,]/}; echo $((${#c} + 1)); } # NAMES (a, b)
group_blocked() { # NAME IP:PORT
    log "$(tf T_fleet_member_blocked "$1" "$2" "${2##*:}")"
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
    printf '%s%s' "$T_fleet_cancel_accounts" "$(! group_plan_read || echo " $(tf T_fleet_cancel_others "${GP[3]}" "${GP[7]}")")"
}
# Can this server's core become a group? FLEET_NO: why not.
fleet_group_may() {
    local core
    FLEET_NO=''
    core=$(fleet_cores | head -n1)
    if group_cut; then return 0; fi # fleet_make_group begins with the way back
    if in_cluster && ! fleet_has_cluster; then
        FLEET_NO=$(tf T_fleet_group_foreign "$(env_or OPENFSD_CLUSTER_NODE_ID "?")" "$(env_or OPENFSD_CLUSTER_ID "")")
        return 1
    fi
    if in_cluster || fleet_has_cluster; then FLEET_NO=$T_fleet_group_already
    elif ! installed; then if [ -n "$core" ]; then FLEET_NO=$(tf T_fleet_group_on_core "$core"); else FLEET_NO=$T_fleet_group_on_core_unnamed; fi
    else
        case $(node_role) in
        all | core) ;;
        *) if [ -n "$core" ]; then FLEET_NO=$(tf T_fleet_group_not_edge "$core"); else FLEET_NO=$T_fleet_group_not_edge_unnamed; fi ;;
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
    local cid=$1 a1=$2 t2=$3 n2=$4 a2=$5 h2=$6 t3=$7 n3=$8 a3=$9 h3=${10} r3=${11:-voter} me e2 e3 start
    run_dir
    rm -f "$RUN"/{plan,done,failed,left,unsent,key-open,broken,alone,dropped,stays}
    me=$(fleet_self)
    e2=$(next_edge_id) e3=$(next_edge_id 2)
    steps_reset
    if [ "$r3" = witness ]; then start=$(tf T_fleet_step_start_witness "$n3" 3); else start=$(tf T_fleet_step_start_voter "$n3" 3); fi
    ! group_cut || step_add "$T_fleet_step_giveup" fs_group_giveup
    step_add "$(tf T_fleet_step_connect_two "$t2" "$t3")" fs_connect2 "$t2" "$t3"
    step_add "$(tf T_fleet_step_install "$n2")" fs_install "$t2" "$n2"
    step_add "$(tf T_fleet_step_install "$n3")" fs_install "$t3" "$n3"
    step_add "$T_fleet_step_member_keys" fs_group_keys "$me" "$t2" "$n2" "$t3" "$n3"
    step_add "$T_fleet_step_member_ports" fs_group_firewall "$a1" "$t2" "$a2" "$t3" "$a3"
    step_add "$T_fleet_step_backup" cmd_backup
    step_add "$T_fleet_step_seed" fs_group_seed "$cid" "$me" "$a1" "$t2" "$n2" "$a2" "$h2" "$t3" "$n3" "$a3" "$h3" "$r3" "$e2" "$e3"
    step_add "$T_fleet_step_first" fs_group_start_first "$cid" "$a1"
    step_add "$(tf T_fleet_step_second "$n2")" fs_group_start_other "$t2" "$cid" 2 "$h2" "$a2" "$e2" "$n2"
    step_add "$start" fs_group_start_other "$t3" "$cid" 3 "$h3" "$a3" "$e3" "$n3"
    step_add "$T_fleet_step_group_wait" fs_group_wait "2=$n2=$a2" "3=$n3=$a3"
    step_add "$T_fleet_step_client_ports" fs_group_ports "$t2" "$t3" "$r3"
    step_add "$T_fleet_step_list_group" fs_group_record "$me" "$a1" "$t2" "$n2" "$a2" "$h2" "$t3" "$n3" "$a3" "$h3" "$r3" "$e2" "$e3"
    step_add "$(edges_pick "$T_fleet_step_tell_every" "$T_fleet_step_tell_every_restart")" fs_edges_relink
    step_add "$T_fleet_step_copy_list" fleet_push
    S_AFTER="fs_group_undo $(printf '%q ' "$t2" "$n2" "$t3" "$n3")"
    steps_run "$T_fleet_group_title" "$(tf T_fleet_group_intro "$cid")" || return 1
    terrain_nodes "$n2" "$n3"
    ROLL_SAID=$(tf T_fleet_group_done "$me" "$n2" "$n3")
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
        cfg_set OPENFSD_CLUSTER_DIR "$(cluster_dir)" && cfg_set OPENFSD_CLUSTER_LISTEN "[::]:$(port_of "$2")" &&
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
        OPENFSD_CLUSTER_LISTEN="[::]:${5##*:}" OPENFSD_ROLE="$role" ${ekeys:+OPENFSD_EDGE_KEYS="$ekeys"} \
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
    log "$(tf T_fleet_group_slow "$CLUSTER_WHY")"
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
    if [ -e "$RUN/recorded" ]; then now_ "$T_fleet_group_listed"; return; fi
    if [ -e "$RUN/seeded" ]; then
        fs_group_back undo
        [ $? != 2 ] || return 1 # the group stays, and said why
    fi
    fs_uninstall "$1" "$2"
    fs_uninstall "$3" "$4"
    if as_root test -e "$ENVF.before-group" && [ ! -e "$RUN/alone" ]; then
        [ ! -e "$RUN/stays" ] || return 1
        now_ "$T_fleet_group_not_undone"
        return 1
    fi
    group_forget
    now_ "$T_fleet_group_undone"
}
fleet_group_cancel() {
    run_dir
    rm -f "$RUN"/{plan,done,failed,left,unsent,key-open,alone,stays}
    steps_reset
    step_add "$T_fleet_step_back" fs_group_back
    if group_plan_read; then
        step_add "$(tf T_fleet_step_release "${GP[3]}")" fs_group_release "${GP[2]}" "${GP[3]}" "${GP[17]}"
        step_add "$(tf T_fleet_step_release "${GP[7]}")" fs_group_release "${GP[6]}" "${GP[7]}" "${GP[19]}"
    fi
    step_add "$T_fleet_step_forget" group_forget
    S_AFTER="group_back_stopped"
    steps_run "$T_fleet_cancel_title" "$T_fleet_cancel_intro" || return 1
    ROLL_SAID=$T_fleet_cancel_accounts
    [ ! -s "$RUN/left" ] || ROLL_SAID+=" $(tf T_fleet_cancel_left "$(roll_names left)")"
}
group_back_stopped() { [ -e "$RUN/stays" ] || now_ "$T_fleet_cancel_stopped"; }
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
    (SSH_QUICK=1; ssh_to "$1" true) </dev/null >/dev/null 2>&1 || { if [ -z "$3" ]; then fs_left_out "$2" "$T_fleet_left_running"; else fs_left_out "$2" "$(tf T_fleet_left_running_folder "$3")"; fi; return 3; }
    printf '%s\n' "$3" | grep . >"$RUN/$2.aside"
    if [ -z "$3" ] || ssh_to "$1" "test -d $3" </dev/null; then : >"$RUN/$2.installed"; fs_uninstall "$1" "$2"; rc=$?
    else now_ "$(tf T_fleet_release_already "$2")"; rc=0; fi # (in an earlier try: the folder goes last)
    rm -f "$RUN/$2.installed" "$RUN/$2.aside"
    return $rc
}
# fleet_group_finish: the group works; the rest of what fleet_make_group does after that.
fleet_group_finish() {
    run_dir
    rm -f "$RUN"/{plan,done,failed,left,unsent,key-open,recorded}
    group_plan_read || { log "$T_fleet_group_forgotten"; return 1; }
    steps_reset
    step_add "$(tf T_fleet_step_group_on "${GP[3]}" "${GP[7]}")" fs_group_on # (going back may have been tried)
    step_add "$T_fleet_step_client_ports" fs_group_ports "${GP[2]}" "${GP[6]}" "${GP[10]}"
    step_add "$T_fleet_step_list_group" fs_group_record "$(fleet_self)" "${GP[@]:1:12}"
    step_add "$(edges_pick "$T_fleet_step_tell_every" "$T_fleet_step_tell_every_restart")" fs_edges_relink
    step_add "$T_fleet_step_copy_list" fleet_push
    S_AFTER="fs_group_finish_stopped"
    cp "$RUN/${GP[0]}.ckey" "$RUN/$(fleet_self).ckey" 2>/dev/null # it may have another name by now
    steps_run "$T_fleet_group_title" "$T_fleet_group_finish_intro" || return 1
    terrain_nodes "${GP[3]}" "${GP[7]}"
    ROLL_SAID=$(tf T_fleet_group_done "$(fleet_self)" "${GP[3]}" "${GP[7]}")
    said_missing
}
fs_group_finish_stopped() {
    if [ -e "$RUN/recorded" ]; then now_ "$T_fleet_group_listed"
    else now_ "$T_fleet_group_unlisted"; fi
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
        health || { svc start; wait_healthy 60; } || { now_ "$(tf T_fleet_back_unwell "$HEALTH")"; return 1; }
        : >"$RUN/alone"
        now_ "$T_fleet_back_done"
        return 0
    fi
    group_plan_read || true
    if as_root test -d "$(cluster_dir)"; then # (not there: a try that was cut short got past all of this)
        db=$(db_sqlite_path) || db=''
        if [ -z "$db$undo" ] && [ "$(readyz | jq -r '.cluster.writable' 2>/dev/null)" = true ]; then
            log "$T_fleet_back_postgresql"
            return 2
        fi
        group_apart || { group_stays; return 2; }
        b=$DATA/backups/openfsd-cluster-$ts.db # named here: what cmd_backup says goes to the log
        cmd_backup "$b" || b=''
        [ -n "$b$undo" ] || { fs_group_on; log "$T_fleet_back_no_copy"; return 2; }
        svc stop
        # once more, now that nothing can be added to it
        [ -z "$b" ] || cmd_backup "$b" || log "$T_fleet_back_copy_older"
        if [ -n "$b" ] && [ -n "$db" ]; then
            kept=$db.before-group.$ts
            if ! root_fn db_replace "$db" "$b" "$kept"; then
                svc start
                fs_group_on
                now_ "$(tf T_fleet_back_not_placed "$b")"
                return 2
            fi
        fi
    fi
    svc stop
    ! as_root test -d "$(cluster_dir)" || as_root mv "$(cluster_dir)" "$old"
    root_fn group_env_back || { now_ "$T_fleet_back_settings"; return 1; }
    svc start
    wait_healthy 60 || { now_ "$(tf T_fleet_back_unwell "$HEALTH").${kept:+ $(tf T_fleet_back_unwell_kept "$kept")}"; return 1; }
    : >"$RUN/alone"
    if [ -n "$kept" ]; then said=$(tf T_fleet_back_done_kept "$kept")
    elif [ -n "$b" ]; then said=$(tf T_fleet_back_done_backup "$b")
    elif as_root test -e "$old/store.db"; then said=$(tf T_fleet_back_done_store "$old")
    else said=$T_fleet_back_done_all; fi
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
    [ ${#GP[@]} != 0 ] || { GROUP_WHY=$T_fleet_stays_why_forgotten; return 1; }
    for i in 2 6; do
        ! as_root test -e "$ETC/group-started" || as_root grep -qxF -- "${GP[i + 1]}" "$ETC/group-started" || never+=" $i"
    done
    [ "$never" != " 2 6" ] || return 0
    group_here >/dev/null || { svc start 2>/dev/null; for i in 1 2 3 4 5 6 7 8 9 10; do group_here >/dev/null && break; sleep 1; done; }
    if ! group_lead_here; then
        s=$(group_here)
        if [ -z "$s" ]; then GROUP_WHY=$T_fleet_stays_why_silent_here
        elif [ "$(jq -r '.leader // 0' <<<"$s")" != 0 ]; then GROUP_WHY=$T_fleet_stays_why_behind
        elif ! jq -e '.applied >= .last_index' >/dev/null <<<"$s"; then GROUP_WHY=$T_fleet_stays_why_open; fi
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
            if [ "${r#off }" -le "${s:-0}" ]; then known=1; else GROUP_WHY+="; $(tf T_fleet_stays_why_newer "$n")"; fi
            ;;
        newer) GROUP_WHY+="; $(tf T_fleet_stays_why_newer "$n")"; known=0; break ;; # the other two may work: leave them alone
        'off ?' | silent) GROUP_WHY+="; $(tf T_fleet_stays_why_silent "$n")" ;;
        on) GROUP_WHY+="; $(tf T_fleet_stays_why_runs "$n")" ;;
        other) GROUP_WHY+="; $(tf T_fleet_stays_why_left "$n")" ;;
        *) GROUP_WHY+="; $(tf T_fleet_stays_why_away "$n")" ;;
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
    local b=${GP[3]:-} c=${GP[7]:-} port said next
    : >"$RUN/stays"
    port=$(port_of "${GP[1]:-}")
    if [ -n "$b" ]; then said=$(tf T_fleet_stays "$b" "$c" "$GROUP_WHY") next=$(tf T_fleet_stays_next "$b" "$c" "$port" "$b" "$c")
    else said=$(tf T_fleet_stays_unnamed "$GROUP_WHY") next=$(tf T_fleet_stays_next_unnamed "$port"); fi
    [ "$(readyz | jq -r '.cluster.writable' 2>/dev/null)" = true ] || said+=" $T_fleet_stays_no_logins"
    now_ "$said $next"
    log "$GROUP_WHY" # the reason of the step
}
fs_group_on() { # [again]: openfsd runs on the other two, and starts with the machine. again: only where we stopped it
    local i rc=0
    [ ${#GP[@]} != 0 ] || return 0
    for i in 2 6; do
        (SSH_QUICK=1; ssh_to "${GP[i]}" true) </dev/null >/dev/null 2>&1 && target_ctl "${GP[i]}" group-on "${GP[13]}" "$@" </dev/null && continue
        [ -n "${1:-}" ] || log "$(tf T_fleet_group_on_away "${GP[i + 1]}")"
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
    local n=$1 role cnode clients others voters serving seen
    FLEET_NO='' FLEET_ASK=''
    role=$(fleet_field "$n" 3) cnode=$(fleet_field "$n" 7)
    if [ "$(fleet_count)" -lt 2 ]; then FLEET_NO=$(tf T_fleet_remove_only "$n"); return 1; fi
    case $role in all | core | witness)
        others=$(fleet_nodes | awk -F'\t' -v n="$n" '$1!=n && ($3=="all" || $3=="core") && $8!="spare"' | grep -c .)
        if [ "$others" = 0 ] && [ "$role" != witness ]; then
            FLEET_NO=$(tf T_fleet_remove_core "$n")
            return 1
        fi
        ;;
    esac
    clients=$(fleet_fact "$n" fsd_clients) serving=$(fleet_nodes | awk -F'\t' -v n="$n" '$1!=n && ($3=="all" || $3=="edge")' | grep -c .)
    if [ "$(fleet_fact "$n" unreachable)" = 1 ]; then
        seen=$(fleet_fact "$n" seen)
        [ -z "$seen" ] || seen=$(when "$seen")
        if [ -n "$seen" ] && [ -n "$cnode" ]; then FLEET_ASK=$(tf T_fleet_remove_away_seen_core "$n" "$seen")
        elif [ -n "$seen" ]; then FLEET_ASK=$(tf T_fleet_remove_away_seen "$n" "$seen")
        elif [ -n "$cnode" ]; then FLEET_ASK=$(tf T_fleet_remove_away_core "$n")
        else FLEET_ASK=$(tf T_fleet_remove_away "$n"); fi
        FLEET_ASK+=" $T_fleet_remove_away_returns"
        case $role in edge | relay)
            if fleet_has_cluster; then FLEET_ASK+=" $T_fleet_remove_key_restart"
            else FLEET_ASK+=" $(tf T_fleet_remove_key_open "$(fleet_cores | head -n 1)")"; fi
            ;;
        esac
    else
        FLEET_ASK=$(tf T_fleet_remove_stops "$n")
        case $role in all | edge)
            if [ "$serving" = 0 ]; then FLEET_ASK+=" $T_fleet_remove_last_for_clients"
            elif [ "${clients:-0}" -gt 0 ] 2>/dev/null; then FLEET_ASK+=" $(tn T_fleet_remove_clients "$clients" "$clients")"; fi
            ;;
        esac
        case $role in edge | relay) FLEET_ASK+=" $T_fleet_remove_key_later" ;; esac
    fi
    [ "$role" != relay ] || FLEET_ASK+=" $T_fleet_remove_relay"
    if [ -n "$cnode" ] && [ "$(fleet_field "$n" 8)" != spare ]; then
        # (the group itself is asked again before anything is done: group_drop)
        voters=$(fleet_nodes | awk -F'\t' '$8=="voter" || $8=="witness"' | grep -c .) others=$(member_off)
        if [ $((voters - $(grep -c . <<<"$others"))) -le $((voters / 2)) ]; then
            FLEET_NO=$(tn T_fleet_remove_no_majority "$(grep -c . <<<"$others")" "$(paste -sd, - <<<"$others" | sed 's/,/, /g')")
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
        3) FLEET_ASK+=" $T_fleet_remove_two_left" ;;
        2) FLEET_ASK+=" $T_fleet_remove_one_left" ;;
        esac
    fi
    [ -z "$cnode" ] || FLEET_ASK+=$(edges_text)
    [ "$n" != "$(fleet_self)" ] || FLEET_ASK+=" $T_fleet_remove_self"
}
# How NAME is, for people (after fleet_refresh). NS_KIND: ok, warn, err, or empty while nothing is known. NS_WORD: a few
# words. NS_WHY: what is wrong, a sentence, or empty. NS_CLIENTS: how many are connected to it.
fleet_state() { # NAME
    local n=$1 h R
    tf_ T_fleet_state_asking "$G_ELL"
    NS_KIND='' NS_WORD=$R NS_WHY='' NS_CLIENTS=''
    if [ "$(fleet_fact "$n" unreachable)" = 1 ]; then
        NS_KIND=err NS_WORD=$(fleet_fact "$n" short) NS_WHY=$(fleet_fact "$n" why)
        h=$(fleet_fact "$n" seen)
        [ -z "$h" ] || { tf_ T_fleet_state_last_seen "$NS_WORD" "$(when "$h")"; NS_WORD=$R; }
        return 0
    fi
    [ -n "$(fleet_fact "$n" ctl_proto)" ] || return 0
    [ -z "$(fleet_fact "$n" old)" ] || return 0
    if [ "$(fleet_fact "$n" installed)" = 0 ]; then NS_KIND=err NS_WORD=$T_fleet_state_not_installed; return 0; fi
    case $(fleet_field "$n" 3) in relay | witness) ;; *) NS_CLIENTS=$(fleet_fact "$n" fsd_clients) ;; esac
    h=$(fleet_fact "$n" health)
    if [ "$(fleet_fact "$n" healthy)" = 1 ]; then
        NS_KIND=ok NS_WORD=$T_fleet_state_healthy
        if [ "$(fleet_fact "$n" state_kind)" = warn ]; then NS_KIND=warn NS_WORD=$(fleet_fact "$n" state) NS_WHY=$(fleet_fact "$n" problem); fi
        return 0
    fi
    NS_CLIENTS=''
    NS_KIND=$(fleet_fact "$n" state_kind) # empty from an older openfsdctl
    [ -n "$NS_KIND" ] || { NS_KIND=warn; [ "$(fleet_fact "$n" active)" = active ] || NS_KIND=err; }
    NS_WORD=$(fleet_fact "$n" state) NS_WHY=$(fleet_fact "$n" problem)
    [ -n "$NS_WORD" ] || { NS_WORD=${h:-$T_fleet_state_not_healthy}; return 0; }
    [ -z "$NS_WHY" ] || NS_WORD="$NS_WORD: $NS_WHY"
    [ "$(fleet_fact "$n" state)" != stopped ] || NS_WORD=${h:-$(fleet_fact "$n" state)}
}

# fleet_edit NAME SSH HOST REGION NEW-NAME: change what is not empty ("-": no region).
fleet_edit() {
    local n=$1 ssh=$2 host=$3 region=$4 new=$5
    run_dir
    rm -f "$RUN"/{plan,done,failed,left,unsent,key-open,broken,alone,dropped}
    [ "$new" != "$n" ] || new=''
    steps_reset
    S_AFTER="now_ $(printf '%q' "$(tf T_fleet_edit_stopped "$n")")"
    [ -z "$ssh" ] || [ "$ssh" = "$(fleet_field "$n" 2)" ] || {
        [ "$n" = "$(fleet_self)" ] || step_add "$(tf T_fleet_step_edit_login "$ssh")" fs_same_server "$n" "$ssh"
        step_add "$T_fleet_step_edit_ssh" fs_note_ssh "$n" "$ssh"
    }
    [ -z "$region" ] || [ "${region#-}" = "$(fleet_field "$n" 6)" ] || {
        step_add "$T_fleet_step_edit_region" node_ctl "$n" set OPENFSD_REGION="${region#-}"
        step_add "$T_fleet_step_edit_region_list" fleet_set_field "$n" 6 "$region"
    }
    [ -z "$host" ] || [ "$host" = "$(fleet_field "$n" 4)" ] || {
        step_add "$T_fleet_step_edit_host" node_ctl "$n" set OPENFSD_V2_PUBLIC_HOST="$host"
        step_add "$T_fleet_step_edit_host_list" fleet_set_field "$n" 4 "$host"
        case $(fleet_field "$n" 3) in all | core) step_add "$T_fleet_step_tell_address" fs_edges_relink_fresh "$n" ;; esac
    }
    [ -z "$new" ] || {
        step_add "$(tf T_fleet_step_edit_name "$new")" node_ssh "$n" "printf '%s\\n' $(printf '%q' "$new") >$ETC/node-name"
        step_add "$(tf T_fleet_step_edit_name_list "$new")" fleet_set_field "$n" 1 "$new"
    }
    ROLL_SAID=$T_fleet_edit_nothing
    [ ${#S_LABELS[@]} -gt 0 ] || return 0
    step_add "$T_fleet_step_copy_list" fleet_push
    steps_run "$(tf T_fleet_edit_title "$n")" || return 1
    ROLL_SAID=$(tf T_fleet_edit_done "${new:-$n}")
}
fs_same_server() { # NAME TARGET
    fs_connect "$2" || return 1
    local k
    k=$(target_ctl "$2" key) || { echo "$T_fleet_edit_not_installed"; return 1; }
    [ -z "$(fleet_field "$1" 10)" ] || [ "$k" = "$(fleet_field "$1" 10)" ] || { echo "$(tf T_fleet_edit_other_server "${2#*@}" "$1")"; return 1; }
}
fs_edges_relink_fresh() { unset "FACTS[$1|join_link]"; fs_edges_relink; } # NAME: its link has just changed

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
seen_text() { local t; t=$(fleet_fact "$1" seen); [ -z "$t" ] || printf ' %s' "$(tf T_fleet_last_answer "$(when "$t")")"; }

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
        [ "${2:-}" = force ] || { log "$(tf T_fleet_remove_no_answer "$n")"; return 1; }
        away=1
    fi
    steps_reset
    S_AFTER="fs_remove_stopped $(printf '%q' "$n")"
    [ -z "$cnode" ] || step_add "$(tf T_fleet_step_member_out "$n")" fs_member_remove "$n" "$cnode"
    [ -n "$away" ] || [ "$n" = "$(fleet_self)" ] || step_add "$(tf T_fleet_step_stop "$n")" fs_leave "$n"
    case $role in
    edge | relay)
        # one that is off comes back with its key: it stays out only when the core has restarted
        if [ -n "$away" ] && fleet_has_cluster; then step_add "$T_fleet_step_key_restart" fs_cores_forget "$key" now
        else step_add "$T_fleet_step_key" fs_cores_forget "$key"; fi
        ;;
    esac
    step_add "$(tf T_fleet_step_unlist "$n")" fs_list_drop "$n" "$([ -n "$cnode" ] || echo "$key")"
    [ -z "$cnode" ] || step_add "$(edges_pick "$T_fleet_step_tell_left" "$T_fleet_step_tell_left_restart")" fs_edges_relink
    step_add "$T_fleet_step_copy_list" fleet_push
    [ -n "$away" ] || [ "$n" != "$(fleet_self)" ] || step_add "$(tf T_fleet_step_stop "$n")" fs_leave "$n" # we: at the very end
    steps_run "$(tf T_fleet_remove_title "$n")" || return 1
    ROLL_SAID=$(tf T_fleet_remove_done "$n")
    [ -z "$away" ] || ROLL_SAID+=" $T_fleet_remove_done_away"
    [ ! -e "$RUN/key-open" ] || ROLL_SAID+="${away:+.} $(tf T_fleet_remove_done_key "$(fleet_cores | paste -sd' ' -)")"
}
fs_remove_stopped() { # NAME
    if [ -n "$(fleet_field "$1" 7)" ] && [ "${S_STATE[0]:-}" = fail ] && [ ! -e "$RUN/dropped" ]; then now_ "$(tf T_fleet_remove_stopped_nothing "$1")"
    elif [ -n "$(fleet_field "$1" 1)" ]; then now_ "$(tf T_fleet_remove_stopped_part "$1" "$1")"
    else now_ "$(tf T_fleet_remove_stopped_out "$1")"; fi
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
    stay=$(member_to_ask "$n") || { log "$(tf T_fleet_member_last "$n")"; return 1; }
    group_drop "$stay" "$id" "$n" || return 1
    fs_peers_drop "$id" "$n"
    return 0
}
group_can_drop() { # MEMBER-THAT-STAYS ID NAME: are there enough others, now? Says why not
    local s off
    s=$(group_heard group_status "$1") || { log "$T_fleet_member_no_leader"; return 1; }
    off=$(group_short "$s" "$2")
    [ -z "$off" ] || { log "$T_fleet_nothing_changed $(group_no_text "$3" "$(group_names <<<"$off")")"; return 1; }
}
group_drop() { # MEMBER-THAT-STAYS ID NAME: 0 only when the group works without ID
    local stay=$1 id=$2 n=$3
    group_has "$stay" "$id"
    case $? in
    0)
        group_can_drop "$stay" "$id" "$n" || return 1
        if [ "$(group_leader "$(node_ctl "$stay" facts 2>/dev/null)")" = "$id" ]; then
            log "$(tf T_fleet_member_leads "$n" "$stay")"
            node_ctl "$stay" cluster transfer "$(fleet_field "$stay" 7)" || { log "$(tf T_fleet_member_not_led "$stay")"; return 1; }
            group_wait "$stay" "$id" || { log "$(tf T_fleet_member_not_led_yet "$stay")"; return 1; }
            group_can_drop "$stay" "$id" "$n" || return 1
        fi
        node_ctl "$stay" cluster remove "$id" || return 1
        : >"$RUN/dropped"
        ;;
    1) log "$(tf T_fleet_member_gone "$n")" ;;
    *) log "$(tf T_fleet_member_unknown_unchanged "$stay")"; return 1 ;;
    esac
    log "$(tf T_fleet_member_checks "$n")"
    group_wait "$stay" "$id" gone || { log "$(tf T_fleet_member_still_needed "$n" "$n")"; return 1; }
}
fs_peers_drop() { # ID [NAME]: no member (but NAME, which leaves) expects it at its next start
    local m cur new
    for m in $(fleet_members); do
        [ "$m" != "${2:-}" ] || continue
        node_there "$m" || { fs_left_out "$m" "$T_fleet_left_peers"; continue; }
        cur=$(node_ctl "$m" get OPENFSD_CLUSTER_PEERS) || { log "$(tf T_fleet_settings_unread "$m")"; return 1; }
        new=$(tr ',' '\n' <<<"$cur" | grep -v "^$1@" | paste -sd, -)
        [ "$new" = "$cur" ] || node_ctl "$m" set --no-restart OPENFSD_CLUSTER_PEERS="$new" || return 1
    done
}
# A member of the group that no list knows: an addition that was cut short (the machine that did it was switched off).
# CADDR: the one at this address, before it is added anew.
fs_ghost_drop() { # CADDR NAME
    local first id addr rc=3
    first=$(member_to_ask) || { log "$T_fleet_no_member"; return 1; }
    while read -r id addr _; do
        [ "$addr" = "$1" ] && [ -z "$(fleet_nodes | awk -F'\t' -v i="$id" '$7==i')" ] || continue
        log "$(tf T_fleet_member_ghost "$2" "$id")"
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
    echo "$(tf T_roll_left_out "$1")${2:+. $2}"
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
        log "$(tn T_roll_core_short "$(names_count "$s")" "$s" "$m" "$s" "${s%%, *}")"
        return 1
    done
}
core_ready_step() { ! fleet_has_cluster || step_add "$T_roll_step_core" fs_core_ready; }
roll_rest() { # planned, not done
    { sed 's/^/-/' "$RUN"/{done,left} 2>/dev/null; sed 's/^/+/' "$RUN/plan" 2>/dev/null; } | awk '{n=substr($0,2)} /^-/{gone[n]} /^[+]/ && !(n in gone)' | cut -c2-
}
roll_plan() { rm -f "$RUN"/{plan,done,failed,left,unsent,key-open,broken,alone,dropped}; fleet_rolling_order >"$RUN/plan"; }
# After a failure in the middle (S_AFTER): which servers are done, which are not, and how to go on.
fs_roll_stopped() { # NAME-OF-TEXT (which servers are done) COMMAND-TO-GO-ON
    local rest failed
    failed=$(roll_names failed)
    [ -s "$RUN/done" ] || [ -s "$RUN/left" ] || [ -n "$failed" ] || { now_ "$T_roll_stopped_untouched"; return; } # it did not even begin
    rest=$(roll_rest | grep -vxF -- "${failed:-/}" | paste -sd, - | sed 's/,/, /g')
    [ ! -s "$RUN/done" ] || now_ "$(tf "$1" "$(roll_names 'done')")"
    [ -z "$failed" ] || now_ "$(tf T_roll_stopped_failed "$failed")"
    [ -z "$rest" ] || now_ "$(tf T_roll_stopped_rest "$rest")"
    [ ! -s "$RUN/left" ] || now_ "$(tf T_roll_stopped_left "$(roll_names left)")"
    rest="openfsdctl ${2% } $(roll_rest | paste -sd' ' -)"
    if [ -s "$RUN/broken" ]; then now_ "$(tf T_roll_stopped_broken "$(cat "$RUN/broken")")"
    elif [ -n "$failed" ]; then now_ "$(tf T_roll_go_on_failed "$rest")"
    else now_ "$(tf T_roll_go_on "$rest")"; fi
}
# At the end: ROLL_SAID says how many servers were done; status 1 when one was left out.
roll_done() { # NAMES-OF-TEXTS (one server, all, some) [VERSION]
    local n all left one=$1 every=$2 some=$3
    shift 3
    n=$(grep -c . "$RUN/done" 2>/dev/null)
    left=$(roll_names left)
    if [ -z "$left" ] && [ "${n:-0}" = 1 ]; then ROLL_SAID=$(tf "$one" "$@" "$(roll_names 'done')"); return 0; fi
    if [ -z "$left" ]; then ROLL_SAID=$(tn "$every" "${n:-0}" "$@" "${n:-0}"); return 0; fi
    all=$(grep -c . "$RUN/plan" 2>/dev/null)
    ROLL_SAID="$(tn "$some" "${all:-0}" "$@" "${n:-0}" "$all") $(tn T_roll_done_left "$(names_count "$left")" "$left")"
    return 1
}

said_missing() { # what an addition did not reach
    local s
    [ ! -s "$RUN/unsent" ] || { s=$(sort -u "$RUN/unsent" | tr 'A-Z' 'a-z' | paste -sd, - | sed 's/,/, /g'); ROLL_SAID+=" $(tn T_fleet_add_unsent "$(names_count "$s")" "$s")"; }
    [ ! -s "$RUN/left" ] || { s=$(roll_names left); ROLL_SAID+=" $(tn T_fleet_add_left "$(names_count "$s")" "$s")"; }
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
    S_AFTER="fs_roll_stopped T_roll_stopped_updated 'fleet update $v'"
    step_add "$(tf T_roll_step_get "$v")" fs_can_take "$v"
    core_ready_step
    before_n=${#S_LABELS[@]}
    while IFS= read -r n; do
        [ "$(fleet_fact "$n" version)" = "$v" ] && { echo "$n" >>"$RUN/done"; continue; }
        [ -z "$before" ] || step_add "$(tf T_roll_step_watch "$before")" fs_settle "$before"
        step_add "$(tf T_roll_step_update "$n" "$v")" fs_roll "$n" fs_update_node "$n" "$v"
        before=$n news+=("$n")
    done <"$RUN/plan"
    if [ ${#S_LABELS[@]} = "$before_n" ]; then ROLL_SAID=$(tf T_roll_update_nothing "$v"); log "$ROLL_SAID"; return 0; fi
    steps_run "$(tf T_roll_update_title "$v")" "$T_roll_update_intro" || return 1
    terrain_nodes "${news[@]}"
    roll_done T_roll_updated_single T_roll_updated_all T_roll_updated_some "$v"
}
fs_can_take() { # VERSION: every server that is to be updated is new enough for it (min_upgrade_from of the release)
    local a b n min cur old=''
    for a in $(for n in $(cat "$RUN/plan"); do fleet_fact "$n" arch; echo; done | sort -u); do
        b=$(bundle_for "$1" "$a") || return 1
        min=$(tar -xzOf "$b" openfsd/release.json 2>/dev/null)
        if [ -n "$min" ]; then min=$(jq -r '.min_upgrade_from // empty' <<<"$min" 2>/dev/null)
        elif ver_is_release "$1"; then # the bundle does not say it: the release notes do
            if rel_ask; then min=$(rel_list dev | awk -F'\t' -v v="$1" '$1==v{print $3; exit}')
            elif [ -n "${REL_ERR:-}" ]; then log "$(tf T_roll_min_unknown "$1" "$REL_ERR")"
            else log "$(tf T_roll_min_unknown_github "$1")"; fi
        fi
        [ -n "$min" ] || continue
        while IFS= read -r n; do
            cur=$(fleet_fact "$n" version)
            [ "$(fleet_fact "$n" arch)" = "$a" ] && ver_is_release "$cur" && ver_lt "$cur" "$min" && old+=", $n ($cur)"
        done <"$RUN/plan"
    done
    [ -z "$old" ] || { log "$(tf T_roll_too_old "$1" "$min" "${old#, }" "$min")"; return 1; }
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
    [ "$(fleet_fact "$1" healthy)" = 1 ] || { force=--force; log "$(tf T_roll_update_unwell "$1")"; }
    if [ "$1" = "$(fleet_self)" ]; then
        UPDATE_FORCE=$([ -n "$force" ] && echo 1 || echo 0) update_apply "$b"
    else
        push_file "$t" "$b" "$CACHE/from-manager.tar.gz" 0644 && node_ctl "$1" update --bundle "$CACHE/from-manager.tar.gz" $force
    fi && return 0
    # the last line is what the user reads: not only that the version from before runs again, but why
    a=$(node_ctl "$1" facts 2>/dev/null </dev/null)
    b=$(sed -n 's/^update_undone=//p' <<<"$a")
    case "$b " in *" $2"[!0-9-]*)
        echo "openfsd $2" >"$RUN/broken"
        if grep -qx healthy=1 <<<"$a"; then log "$(tf T_roll_undone "$1" "$b" "$(sed -n 's/^version=//p' <<<"$a")")"
        else log "$(tf T_roll_undone_unwell "$1" "$b" "$(sed -n 's/^version=//p' <<<"$a")")"; fi
        ;;
    esac
    return 1
}
fs_settle() { # NAME: a version that crashes after some seconds must not reach the next server
    local i why
    grep -qxF -- "$1" "$RUN/left" 2>/dev/null && return 3
    echo "$(tf T_roll_settles "$1" "${SETTLE_SECONDS:-20}")"
    for ((i = ${SETTLE_SECONDS:-20}; i > 0; i -= 5)); do sleep $((i < 5 ? i : 5)); done
    why=$(node_ctl "$1" health) || { echo "$(tf T_roll_settle_failed "$1" "$why")"; echo "$1" >"$RUN/failed"; return 1; }
}

fleet_restart() {
    local n
    run_dir
    roll_plan
    steps_reset
    S_AFTER="fs_roll_stopped T_roll_stopped_restarted 'fleet restart'"
    core_ready_step
    while IFS= read -r n; do step_add "$(tf T_roll_step_restart "$n")" fs_roll "$n" node_ctl "$n" restart; done <"$RUN/plan"
    steps_run "$T_roll_restart_title" "$T_roll_restart_intro" || return 1
    roll_done T_roll_restarted_single T_roll_restarted_all T_roll_restarted_some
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
            [ "$(fleet_fact "$n" unreachable)" = 1 ] || [ "$n" = "$(fleet_self)" ] || [ -n "$(fleet_fact "$n" ctl_can)" ] || { log "$(tf T_roll_secret_refused "${kv%%=*}" "$n" "$n")"; return 1; }
        done <"$RUN/plan"
    done
    steps_reset
    for kv in "$@"; do if is_secret "${kv%%=*}" "${kv#*=}"; then said+=("${kv%%=*}=..."); else said+=("$kv"); fi; done
    S_AFTER="fs_roll_stopped T_roll_stopped_changed $(printf '%q' "fleet set $(printf '%q ' "${said[@]}")")"
    core_ready_step
    while IFS= read -r n; do step_add "$n: $(printf '%s ' "${@%%=*}" | sed 's/OPENFSD_//g;s/ $//' | tr 'A-Z' 'a-z')" fs_roll "$n" node_set "$n" "$@"; done <"$RUN/plan"
    steps_run "$T_roll_set_title" "$T_roll_set_intro" || return 1
    roll_done T_roll_changed_single T_roll_changed_all T_roll_changed_some
}

# ----------------------------------------------------------------------------
# X-Plane's airports for the sweatbox
#
# The server fetches them by itself (src/app/airports.c), but not before somebody accepted their licence: an
# administrator on the website, or here whoever has the server's settings (OPENFSD_AIRPORTS=accept-gpl-2.0). Here it
# is asked by the setup and by the settings, with the licence to read. Nothing is accepted unless it is chosen.
# ----------------------------------------------------------------------------

AIRPORTS_MB=102 # to fetch: the size in src/app/airports.c (make ctl-check compares them)
airports_licence() { "$BIN" --airports-licence 2>/dev/null </dev/null; }
# Has this server a use for them? Not an older program, and not a server without a sweatbox.
airports_here() {
    [ "$(node_role)" = all ] && ! is_witness && [ "$(env_or OPENFSD_V2_LISTEN on)" != off ] || return 1
    [ "$(env_or OPENFSD_SWEATBOX auto)" != off ] && [ -n "$(airports_licence)" ]
}
airports_ask() { # TITLE VALUE [SAY]: the question, with the licence to read -> REPLY, another value or the same. 1: back
    local at=${2:-ask} mine=''
    [ -z "$(env_or OPENFSD_AIRPORTS_FILE "")" ] || mine=1
    while :; do
        menu_reset
        menu_add ask "$T_airports_later" "$T_airports_later_hint"
        menu_add read "$T_airports_read" "$T_airports_read_hint"
        if [ -n "$mine" ]; then menu_add accept-gpl-2.0 "$T_airports_accept_file" "$T_airports_accept_file_hint"
        else menu_add accept-gpl-2.0 "$T_airports_accept" "$(tf T_airports_accept_hint "$AIRPORTS_MB")"; fi
        menu_add off "$T_airports_off" "$T_airports_off_hint"
        ui_menu "$1" "$T_airports_about"$'\n\n'"$T_airports_licence${3:-}" "$at" || return 1
        [ "$REPLY_KEY" = read ] || { REPLY=$REPLY_KEY; return 0; }
        at='read'
        mapfile -t VIEW_LINES < <(airports_licence | tr -d '\f\r' | expand)
        if [ ${#VIEW_LINES[@]} -gt 0 ]; then ui_view "$T_airports_licence_title"; else ui_msg "$T_airports_licence_title" "$(tf T_airports_licence_at https://www.gnu.org/licenses/old-licenses/gpl-2.0.html)"; fi
    done
}
# (root) At uninstall: what the server fetched. It is data that can be fetched again, in a folder of its own.
airports_remove() {
    local d
    terrain_wanted
    for d in "${T_AT%/*}" "$(env_or OPENFSD_CLUSTER_DIR "$DATA/cluster")"; do
        rm -f "$d"/airports/airports-*.bin "$d"/airports/airports-*.bin.part
        [ ! -d "$d/airports" ] || rmdir "$d/airports" 2>/dev/null
    done
    return 0
}

# ----------------------------------------------------------------------------
# Server settings catalog: every environment variable the server reads (make
# ctl-check compares this list with the server's source). Fields:
#   KEY|GROUP|TYPE|LABEL|HELP|DEFAULT
# TYPE: text, int, num, dur (these with :MIN-MAX, dur in seconds, MAX may be left out), addr, addrs, host, ip,
# latlon, metar, winds, airports, dns, zone, onoff, 01, list, secret, or enum:a,b,c. The ranges are those of src/main.c.
# DEFAULT is for people: what applies while the setting is not set. A setting whose GROUP is "-" is managed by openfsdctl (roles,
# clusters) and shown read-only. The words are in locale/ under [ctl.setting]: none of them may have a |.
# ----------------------------------------------------------------------------

catalog() {
    cat <<CATALOG
OPENFSD_V2_PUBLIC_HOST|Network|host|${T_setting_v2_public_host_label}|${T_setting_v2_public_host_help}|${T_setting_v2_public_host_default}
OPENFSD_V2_LINK_PORT|Network|onoff|${T_setting_v2_link_port_label}|${T_setting_v2_link_port_help}|on
OPENFSD_DNS|Network|dns|${T_setting_dns_label}|${T_setting_dns_help}|off
OPENFSD_DNS_TTL|Network|dur:1-86400|${T_setting_dns_ttl_label}|${T_setting_dns_ttl_help}|30s
OPENFSD_ROUTE53_ZONE|Network|zone|${T_setting_route53_zone_label}|${T_setting_route53_zone_help}|${T_setting_route53_zone_default}
OPENFSD_V2_HIDDEN|Network|onoff|${T_setting_v2_hidden_label}|${T_setting_v2_hidden_help}|${T_setting_v2_hidden_default}
OPENFSD_V2_LISTEN|Network|addr|${T_setting_v2_listen_label}|${T_setting_v2_listen_help}|:6810
OPENFSD_HTTP_ADDR|Network|addr|${T_setting_http_addr_label}|${T_setting_http_addr_help}|:8000
OPENFSD_FSD_LEGACY|Network|addrs|${T_setting_fsd_legacy_label}|${T_setting_fsd_legacy_help}|127.0.0.1:6809
OPENFSD_FSD_ADDR|Network|addr|${T_setting_fsd_addr_label}|${T_setting_fsd_addr_help}|
OPENFSD_TRUSTED_PROXY|Network|ip|${T_setting_trusted_proxy_label}|${T_setting_trusted_proxy_help}|
OPENFSD_P2P|Network|onoff|${T_setting_p2p_label}|${T_setting_p2p_help}|off
OPENFSD_P2P_RANGE_NM|Network|num:0.5-50|${T_setting_p2p_range_nm_label}|${T_setting_p2p_range_nm_help}|5
OPENFSD_P2P_PEERS|Network|int:1-16|${T_setting_p2p_peers_label}|${T_setting_p2p_peers_help}|8
OPENFSD_VOICE|Voice|onoff|${T_setting_voice_label}|${T_setting_voice_help}|on
OPENFSD_TERRAIN|Voice|text|${T_setting_terrain_label}|${T_setting_terrain_help}|${T_setting_terrain_default}
OPENFSD_VOICE_SUNSPOTS|Voice|int:0-200|${T_setting_voice_sunspots_label}|${T_setting_voice_sunspots_help}|100
OPENFSD_FLIGHT_PLAN_RELINK|Network|dur:60-|${T_setting_flight_plan_relink_label}|${T_setting_flight_plan_relink_help}|24h
OPENFSD_METAR_URL|Network|metar|${T_setting_metar_url_label}|${T_setting_metar_url_help}|${T_setting_metar_url_default}
OPENFSD_DEMO_PILOTS|Network|int:0-1000|${T_setting_demo_pilots_label}|${T_setting_demo_pilots_help}|0
OPENFSD_DEMO_CENTER|Network|latlon|${T_setting_demo_center_label}|${T_setting_demo_center_help}|53.42,-6.27
OPENFSD_SWEATBOX|Network|enum:auto,on,off|${T_setting_sweatbox_label}|${T_setting_sweatbox_help}|auto
OPENFSD_WINDS_URL|Network|winds|${T_setting_winds_url_label}|${T_setting_winds_url_help}|${T_setting_winds_url_default}
OPENFSD_AIRPORTS|Network|enum:ask,accept-gpl-2.0,off|${T_setting_airports_label}|${T_setting_airports_help}|ask
OPENFSD_AIRPORTS_FILE|Network|text|${T_setting_airports_file_label}|${T_setting_airports_file_help}|${T_setting_airports_file_default}
OPENFSD_AIRPORTS_URL|Network|airports|${T_setting_airports_url_label}|${T_setting_airports_url_help}|${T_setting_airports_url_default}
OPENFSD_SWEATBOX_MIN_RATING|Network|int:1-12|${T_setting_sweatbox_min_rating_label}|${T_setting_sweatbox_min_rating_help}|${T_setting_sweatbox_min_rating_default}
OPENFSD_SWEATBOX_SESSIONS|Limits|int:1-64|${T_setting_sweatbox_sessions_label}|${T_setting_sweatbox_sessions_help}|16
OPENFSD_SWEATBOX_AIRCRAFT|Limits|int:1-500|${T_setting_sweatbox_aircraft_label}|${T_setting_sweatbox_aircraft_help}|200
OPENFSD_SWEATBOX_TOTAL|Limits|int:1-2000|${T_setting_sweatbox_total_label}|${T_setting_sweatbox_total_help}|500
OPENFSD_SWEATBOX_LIBRARY_MB|Limits|int:1-1024|${T_setting_sweatbox_library_mb_label}|${T_setting_sweatbox_library_mb_help}|64
OPENFSD_V2_MAX_SESSIONS|Limits|int:0-10000000|${T_setting_v2_max_sessions_label}|${T_setting_v2_max_sessions_help}|20000
OPENFSD_V2_MAX_PER_IP|Limits|int:0-1000000|${T_setting_v2_max_per_ip_label}|${T_setting_v2_max_per_ip_help}|1024
OPENFSD_V2_LOGINS_PER_MIN|Limits|int:0-100000|${T_setting_v2_logins_per_min_label}|${T_setting_v2_logins_per_min_help}|10
OPENFSD_V2_HANDSHAKES_PER_S|Limits|int:0-1000000|${T_setting_v2_handshakes_per_s_label}|${T_setting_v2_handshakes_per_s_help}|${T_setting_v2_handshakes_per_s_default}
OPENFSD_FSD_MAX_CLIENTS|Limits|int:0-1000000|${T_setting_fsd_max_clients_label}|${T_setting_fsd_max_clients_help}|1024
OPENFSD_FSD_MAX_PER_IP|Limits|int:0-1000000|${T_setting_fsd_max_per_ip_label}|${T_setting_fsd_max_per_ip_help}|512
OPENFSD_FSD_LOGINS_PER_MIN|Limits|int:0-100000|${T_setting_fsd_logins_per_min_label}|${T_setting_fsd_logins_per_min_help}|10
OPENFSD_FSD_IDLE_TIMEOUT|Limits|dur:30-86400|${T_setting_fsd_idle_timeout_label}|${T_setting_fsd_idle_timeout_help}|5m
OPENFSD_AUTH_QUEUE|Limits|int:0-100000|${T_setting_auth_queue_label}|${T_setting_auth_queue_help}|256
OPENFSD_FSD_FLUSH_MS|Performance|int:0-1000|${T_setting_fsd_flush_ms_label}|${T_setting_fsd_flush_ms_help}|25
OPENFSD_FSD_FLUSH_LEADING|Performance|01|${T_setting_fsd_flush_leading_label}|${T_setting_fsd_flush_leading_help}|1
OPENFSD_FSD_TIERS|Performance|tiers|${T_setting_fsd_tiers_label}|${T_setting_fsd_tiers_help}|default
OPENFSD_FSD_WRITE_THREADS|Performance|int:0-63|${T_setting_fsd_write_threads_label}|${T_setting_fsd_write_threads_help}|${T_setting_fsd_write_threads_default}
OPENFSD_OVERLOAD_LOOP_LAG_MS|Health|int:0-600000|${T_setting_overload_loop_lag_ms_label}|${T_setting_overload_loop_lag_ms_help}|500
OPENFSD_OVERLOAD_STORE_MS|Health|int:0-600000|${T_setting_overload_store_ms_label}|${T_setting_overload_store_ms_help}|2000
OPENFSD_OVERLOAD_QUEUE|Health|int:0-1000000|${T_setting_overload_queue_label}|${T_setting_overload_queue_help}|256
OPENFSD_OVERLOAD_BACKLOG_MB|Health|int:0-1000000|${T_setting_overload_backlog_mb_label}|${T_setting_overload_backlog_mb_help}|256
OPENFSD_OVERLOAD_SHED|Health|onoff|${T_setting_overload_shed_label}|${T_setting_overload_shed_help}|on
OPENFSD_SHUTDOWN_GRACE_MS|Health|int:0-600000|${T_setting_shutdown_grace_ms_label}|${T_setting_shutdown_grace_ms_help}|5000
OPENFSD_RESTART_QUIET|Health|int:0-600|${T_setting_restart_quiet_label}|${T_setting_restart_quiet_help}|120
OPENFSD_METRICS_TOKEN|Health|secret|${T_setting_metrics_token_label}|${T_setting_metrics_token_help}|${T_setting_metrics_token_default}
OPENFSD_BACKUP_DIR|Backups|text|${T_setting_backup_dir_label}|${T_setting_backup_dir_help}|/var/lib/openfsd/backups
OPENFSD_BACKUP_INTERVAL|Backups|dur:60-|${T_setting_backup_interval_label}|${T_setting_backup_interval_help}|6h
OPENFSD_BACKUP_KEEP|Backups|int:1-100000|${T_setting_backup_keep_label}|${T_setting_backup_keep_help}|12
OPENFSD_DB|Storage|text|${T_setting_db_label}|${T_setting_db_help}|/var/lib/openfsd/openfsd.db
OPENFSD_STORE|Storage|text|${T_setting_store_label}|${T_setting_store_help}|
OPENFSD_UPDATE_NOTICE|-|text|${T_setting_update_notice_label}|${T_setting_update_notice_help}|${T_setting_update_notice_default}
OPENFSD_V2_KEY|Storage|text|${T_setting_v2_key_label}|${T_setting_v2_key_help}|${T_setting_v2_key_default}
OPENFSD_LOG_FILE|Storage|text|${T_setting_log_file_label}|${T_setting_log_file_help}|${T_setting_log_file_default}
OPENFSD_HANDOFF|Network|onoff|${T_setting_handoff_label}|${T_setting_handoff_help}|off
OPENFSD_TAKE_OVER|-|text|${T_setting_take_over_label}|${T_setting_take_over_help}|
OPENFSD_TAKE_OVER_AS|-|text|${T_setting_take_over_as_label}|${T_setting_take_over_as_help}|
OPENFSD_ROLE|-|enum:all,core,edge,relay|${T_setting_role_label}|${T_setting_role_help}|all
OPENFSD_CORE|-|list|${T_setting_core_label}|${T_setting_core_help}|
OPENFSD_EDGE_KEYS|-|list|${T_setting_edge_keys_label}|${T_setting_edge_keys_help}|
OPENFSD_EDGE_ID|-|int:1-65535|${T_setting_edge_id_label}|${T_setting_edge_id_help}|1
OPENFSD_REGION|-|text|${T_setting_region_label}|${T_setting_region_help}|
OPENFSD_RELAY_POLICY|Network|enum:auto,always,never|${T_setting_relay_policy_label}|${T_setting_relay_policy_help}|auto
OPENFSD_MARGIN_NM|Network|int:0-1000|${T_setting_margin_nm_label}|${T_setting_margin_nm_help}|30
OPENFSD_CANARY|-|text|${T_setting_canary_label}|${T_setting_canary_help}|off
OPENFSD_CLUSTER_ID|-|text|${T_setting_cluster_id_label}|${T_setting_cluster_id_help}|
OPENFSD_CLUSTER_NODE_ID|-|int|${T_setting_cluster_node_id_label}|${T_setting_cluster_node_id_help}|
OPENFSD_CLUSTER_PEERS|-|list|${T_setting_cluster_peers_label}|id@ip:port#key[/role],...|
OPENFSD_CLUSTER_LISTEN|-|addr|${T_setting_cluster_listen_label}|${T_setting_cluster_listen_help}|${T_setting_cluster_listen_default}
OPENFSD_CLUSTER_DIR|-|text|${T_setting_cluster_dir_label}|${T_setting_cluster_dir_help}|/var/lib/openfsd/cluster
OPENFSD_CLUSTER_KEY|-|text|${T_setting_cluster_key_label}|${T_setting_cluster_key_help}|${T_setting_cluster_key_default}
OPENFSD_CLUSTER_SPARE_AFTER|Cluster|dur|${T_setting_cluster_spare_after_label}|${T_setting_cluster_spare_after_help}|5m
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
is_winds() { # as winds_url_problem in src/app/winds.c
    local LC_ALL=C h w
    [[ $1 =~ ^https?://[^/@]+/ ]] && [ ${#1} -lt 448 ] || return 1
    h=${BASH_REMATCH[0]}
    case $1 in *[!!-~]* | *\"* | *\\*) return 1 ;; esac
    for w in '{date}' '{hour}' '{step}'; do
        case $h in *"$w"*) return 1 ;; esac
        case $1 in *"$w"*) ;; *) return 1 ;; esac
    done
}
is_airports_url() { # as airports_url_problem in src/app/airports.c
    local LC_ALL=C
    case $1 in *[!!-~]* | *\"* | *\\*) return 1 ;; esac
    [ ${#1} -lt 512 ] && [[ $1 =~ ^(https://[^/@]+|http://(localhost|127\.0\.0\.1|\[::1\])(:[0-9]+)?)/ ]]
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
    local k=$1 v=$2 t min='' max='' n R
    local -a list=()
    t=$(cat_field "$k" 3)
    case $v in *$'\n'*) echo "$T_validate_one_line"; return 1 ;; esac
    [ -z "$v" ] && return 0
    case $t in int:* | num:* | dur:*) min=${t#*:} max=${min#*-} min=${min%-*} t=${t%%:*} ;; esac
    case $t in
    int)
        if [[ ! $v =~ ^[0-9]{1,9}$ ]] || { [ -n "$min" ] && [ $((10#$v)) -lt "$min" ]; } || { [ -n "$max" ] && [ $((10#$v)) -gt "$max" ]; }; then
            if [ -n "$max" ]; then tf_ T_validate_whole_number_range "$min" "$max"; echo "$R"; else echo "$T_validate_whole_number"; fi
            return 1
        fi
        ;;
    num) if ! in_range "$v" "$min" "$max"; then tf_ T_validate_number_range "$min" "$max"; echo "$R"; return 1; fi ;;
    01) case $v in 0 | 1) ;; *) echo "$T_validate_zero_or_one"; return 1 ;; esac ;;
    onoff) case $v in on | off) ;; *) echo "$T_validate_on_or_off"; return 1 ;; esac ;;
    dur)
        if [ "$v" = off ] || [ "$v" = 0 ]; then
            # for these the server has no "off"
            case $k in OPENFSD_FLIGHT_PLAN_RELINK | OPENFSD_FSD_IDLE_TIMEOUT | OPENFSD_DNS_TTL) n=0 ;; *) return 0 ;; esac
        elif [[ $v =~ ^([0-9]{1,7})([smhd]?)$ ]]; then
            n=$((10#${BASH_REMATCH[1]}))
            case ${BASH_REMATCH[2]} in m) n=$((n * 60)) ;; h) n=$((n * 3600)) ;; d) n=$((n * 86400)) ;; esac
        else
            echo "$T_validate_duration"
            return 1
        fi
        if [ -n "$min" ] && [ "$n" -lt "$min" ]; then tf_ T_validate_at_least "$(span "$min")"; echo "$R"; return 1; fi
        if [ -n "$max" ] && [ "$n" -gt "$max" ]; then tf_ T_validate_at_most "$(span "$max")"; echo "$R"; return 1; fi
        ;;
    addr | addrs)
        if [ "$k" = OPENFSD_HTTP_ADDR ] && [ "$v" = off ]; then
            echo "$T_validate_website_needed"
            return 1
        fi
        [ "$v" = off ] && return 0
        read -ra list <<<"${v//,/ }"
        if [ ${#list[@]} -gt 8 ]; then echo "$T_validate_eight_addresses"; return 1; fi
        if [[ $v =~ [^,\ ]\ +[^,\ ] ]]; then echo "$T_validate_commas"; return 1; fi
        for n in ${v//,/ }; do
            if [ "$t" = addr ] && [ "$n" != "$v" ] || ! is_listen "$n"; then
                if [ "$t" != addr ]; then echo "$T_validate_listen_fsd"
                elif [ "$k" = OPENFSD_HTTP_ADDR ]; then echo "$T_validate_listen"
                else echo "$T_validate_listen_or_off"; fi
                return 1
            fi
        done
        ;;
    host) if ! is_host "$v"; then echo "$T_validate_host"; return 1; fi ;;
    ip) if ! is_ip "$v"; then echo "$T_validate_ip"; return 1; fi ;;
    latlon)
        n=${v#*,}
        if [ "$n" = "$v" ] || ! in_range "${v%%,*}" -80 80 || ! in_range "$n" -180 180; then echo "$T_validate_latlon"; return 1; fi
        ;;
    metar) [ "$v" = off ] || is_metar "$v" || { echo "$T_validate_metar"; return 1; } ;;
    winds) [ "$v" = off ] || is_winds "$v" || { echo "$T_validate_winds"; return 1; } ;;
    airports) is_airports_url "$v" || { echo "$T_validate_airports"; return 1; } ;;
    dns) case $v in off | route53 | /?*) ;; *) echo "$T_validate_dns"; return 1 ;; esac ;;
    zone) [[ $v =~ ^(/hostedzone/)?[A-Z0-9]{1,32}$ ]] || { echo "$T_validate_zone"; return 1; } ;;
    tiers) is_tiers "$v" || { echo "$T_validate_tiers"; return 1; } ;;
    enum:*) list_has "${t#enum:}" "$v" || { tf_ T_validate_one_of "${t#enum:}"; echo "$R"; return 1; } ;;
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
    if [ -n "$2" ] && [ "$(cat_field "$1" 3)" = secret ]; then printf '%s' "$T_nodecmd_settings_hidden"; return; fi
    hide_ "$2"
    printf '%s' "$R"
}
hide_() { # VALUE -> R: without the passwords in a database's address, however it is written (docs/storage.md)
    local v=$1 h='' t='' re="^(.*[[:space:]:])?([A-Za-z_]*password[[:space:]]*=[[:space:]]*)('([^'\\]|\\\\.)*'?|([^[:space:]\\]|\\\\.)*)(.*)\$" n=6
    if [[ $v =~ ^(pg:)?[A-Za-z][A-Za-z0-9+.-]*:// ]]; then
        h=${BASH_REMATCH[0]} re='^(.*[?&])([A-Za-z_]*password=)([^&]*)(.*)$' n=4
        v=${v:${#h}}
        [[ ! $v =~ ^([^:@/]*:)[^@/]*(@.*)$ ]] || v="${BASH_REMATCH[1]}$T_nodecmd_settings_hidden${BASH_REMATCH[2]}"
    fi
    # from the last one to the first
    while [[ $v =~ $re ]]; do v=${BASH_REMATCH[1]} t="${BASH_REMATCH[2]}$T_nodecmd_settings_hidden${BASH_REMATCH[n]}$t"; done
    # a password with / or @ in it as it is: everything up to the last @ goes
    if [ -n "$h" ] && [[ $v =~ ^([^:@/?]*:).*(@[^@]*)$ ]]; then v="${BASH_REMATCH[1]}$T_nodecmd_settings_hidden${BASH_REMATCH[2]}"; fi
    R=$h$v$t
}

# ----------------------------------------------------------------------------
# Node commands (also what a manager runs on a node over SSH)
# ----------------------------------------------------------------------------

# set [--no-restart|--no-wait] KEY=VALUE...: change server settings as one
# transaction (restart, health check, rollback on failure).
# A member of a group restarts only when the others can do without it, and never as the one that leads. FORCE=1: it does.
cluster_let_go() { # FORCE
    [ "${1:-0}" = 1 ] || cluster_spare_me || {
        # a manager and the console have no --force to offer here
        if [ -n "${OPENFSD_CTL_CALLER:-}" ] || [ "${UI_ACTIVE:-0}" = 1 ]; then log "$(tf T_nodecmd_needs_restart "$CLUSTER_WHY")"; else log "$(tf T_nodecmd_needs_restart_force "$CLUSTER_WHY")"; fi
        return 1
    }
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
        --stdin) while IFS= read -r k; do case $k in *=*) setting "${k%%=*}"; pairs+=("$REPLY=${k#*=}") ;; '') ;; *) bad_use "$T_nodecmd_set_expected_lines" ;; esac; done ;;
        -*) bad_use "$(tf T_nodecmd_unknown_option "$kv")" ;;
        *=*) setting "${kv%%=*}"; pairs+=("$REPLY=${kv#*=}") ;;
        *) bad_use "$(tf T_nodecmd_set_expected_pair "$kv")" ;;
        esac
    done
    [ ${#pairs[@]} -gt 0 ] || bad_use "$T_nodecmd_set_nothing"
    for kv in "${pairs[@]}"; do
        k=${kv%%=*} v=${kv#*=}
        case $k in OPENFSD_*) ;; *) wrong "$(tf T_nodecmd_set_not_a_setting "$k")" ;; esac
        local why
        # empty is the default for every setting but this one: the server takes it for "no website"
        [ "$k=$v" != OPENFSD_HTTP_ADDR= ] || v=off
        why=$(validate "$k" "$v") || wrong "$(tf T_nodecmd_set_expected "$k" "$why")"
        [ -n "${OPENFSD_CTL_CALLER:-}" ] || [ "$(cat_field "$k" 2)" != - ] || log "$(tf T_nodecmd_set_managed "$k")"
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
    [ "$any" = 0 ] && { as_root rm -f "$CFG_SNAP"; log "$T_nodecmd_set_no_change"; return 0; }
    for k in ${any#0}; do log "$(tf T_nodecmd_set_done "$k")"; done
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
        case $k in --no-restart) restart=0 ;; --force) force=1; continue ;; -*) bad_use "$(tf T_nodecmd_unknown_option "$k")" ;; *) setting "$k"; env_get "$REPLY" >/dev/null && keys+=("$REPLY") ;; esac
        [ "$k" = --no-restart ] || any=1
    done
    [ "${any:-0}" = 1 ] || bad_use "$T_nodecmd_set_unset_which"
    [ ${#keys[@]} -gt 0 ] || { log "$T_nodecmd_set_unset_no_change"; return 0; }
    [ $restart = 0 ] || cluster_let_go $force || return 1
    cfg_begin || return 1
    for k in "${keys[@]}"; do cfg_unset "$k" || { cfg_unwritten; return 1; }; done
    for k in "${keys[@]}"; do log "$(tf T_nodecmd_set_unset_done "$k")"; done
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
    if health; then log "$T_nodecmd_service_runs_already"; return 0; fi
    svc start 2>/dev/null # wait_healthy says what is wrong, in the server's words
    wait_healthy 120 && log "$T_nodecmd_service_runs"
}
srv_halt() { # somebody wants it stopped
    svc stop || return 1
    # one that failed would stay "failed", and count as one that is to run
    [ "$HAS_SYSTEMD" != 1 ] || as_root systemctl reset-failed openfsd 2>/dev/null
    # what finishes an update that was cut short stops it too: it has to know who did
    ! update_unfinished || upd_running || upd_step STOPPED 1 || :
}
# The next stop is no restart: the server tells the people online that it ends,
# and their programs do not wait for it. One of an older version does not know
# the signal, and would end at once.
for_good() {
    local pid caught
    pid=$(systemctl show -p MainPID --value openfsd 2>/dev/null)
    [ "${pid:-0}" -gt 0 ] 2>/dev/null || return 0
    caught=$(awk '$1 == "SigCgt:" { print $2 }' "/proc/$pid/status" 2>/dev/null)
    [ -n "$caught" ] && [ $((16#${caught: -8} & 0x200)) != 0 ] && as_root kill -USR1 "$pid" 2>/dev/null
    return 0
}
cmd_stop() {
    no_args "$@"
    for_good
    srv_halt || die "$T_nodecmd_service_not_stopped"
    if systemctl is-enabled --quiet openfsd 2>/dev/null; then log "$T_nodecmd_service_stopped_enabled"
    else log "$T_nodecmd_service_stopped"; fi
}
cmd_restart() { # [--force]
    local a force=0
    for a in "$@"; do case $a in --force) force=1 ;; *) bad_use "$(tf T_nodecmd_unknown_argument "$a")" ;; esac; done
    if [ $force = 0 ] && ! cluster_spare_me; then die "$(tf T_nodecmd_service_not_restarting "$CLUSTER_WHY")"; fi
    cluster_step_down
    svc restart 2>/dev/null
    wait_healthy 120 && log "$T_nodecmd_service_runs_again"
}
cmd_get() { # NAME
    [ $# = 1 ] || bad_use "$T_nodecmd_set_get_one"
    case $1 in -*) bad_use "$(tf T_nodecmd_unknown_option "$1")" ;; esac
    setting "$1"
    env_get "$REPLY"
    echo
}
cmd_logs() { # [-f] [-n N]
    local follow=0 n=200 f
    while [ $# -gt 0 ]; do
        case $1 in -f | --follow) follow=1 ;; -n | --lines) need_val "$@"; n=$2; shift ;; -n[0-9]*) n=${1#-n} ;; *) bad_use "$(tf T_nodecmd_unknown_argument "$1")" ;; esac
        shift
    done
    case $n in *[!0-9]*) bad_use "$T_nodecmd_service_logs_number" ;; esac
    f=$(env_or OPENFSD_LOG_FILE "")
    if [ -n "$f" ] && as_root test -f "$f"; then
        [ ! -t 2 ] || log "$(tf T_nodecmd_service_logs_from "$f")"
        if [ $follow = 1 ]; then as_root tail -n "$n" -F "$f"; else as_root tail -n "$n" "$f"; fi
        return
    fi
    [ -z "$f" ] || log "$(tf T_nodecmd_service_logs_no_file "$f")"
    if [ $follow = 1 ]; then as_root journalctl -u openfsd -o cat -f -n "$n"; else as_root journalctl -u openfsd --no-pager -o short-iso -n "$n"; fi
}

cmd_backup() { # [FILE]
    local f=${1:-} out='' db name rc
    [ $# -le 1 ] || bad_use "$T_nodecmd_backup_one_file"
    case $f in -*) bad_use "$(tf T_nodecmd_unknown_option "$f")" ;; esac
    if in_cluster; then db=$(cluster_dir)/store.db; else db=$(db_sqlite_path) || die "$T_nodecmd_backup_postgres"; fi
    as_root install -d -m 0700 -o "$SVC_USER" -g "$SVC_USER" "$DATA/backups"
    name=openfsd-$(in_cluster && echo cluster-)$(date +%Y%m%d-%H%M%S).db
    f=${f:-$DATA/backups/$name}
    case $f in */) as_root test -d "$f" || wrong "$(tf T_nodecmd_backup_no_folder "${f%/}")" ;; esac
    if as_root test -d "$f"; then f=${f%/}/$name; fi
    as_root test -d "$(dirname -- "$f")" || wrong "$(tf T_nodecmd_backup_no_folder "$(dirname -- "$f")")"
    if as_root test -L "$f"; then f=$(as_root readlink -f -- "$f"); fi
    ! as_root test -e "$f" || as_root test -f "$f" || wrong "$(tf T_nodecmd_backup_not_a_file "$f")"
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
        if as_root test -e "$f"; then log "$(tf T_nodecmd_backup_failed_kept "$f")"; else log "$T_nodecmd_backup_failed"; fi
        return 1
    fi
    log "backup: $f" # no text: other parts of openfsdctl read it (said_backup)
}
real_place() { printf '%s/%s' "$(as_root readlink -f -- "$(dirname -- "$1")")" "${1##*/}"; } # FILE, there or not: without links on the way
# backup_place FILE [DATABASE]: may a copy of the database be put there? Not in the place of the database itself or of what
# belongs to it, by whatever name, and of no other file that is not a backup: a key, the settings, somebody's letters.
# BK_NOT: why not
backup_place() {
    local f=$1 real d s R
    BK_NOT=''
    real=$(real_place "$f")
    for d in "${2:-}" "$(db_sqlite_path)" "$(cluster_dir)/store.db"; do
        [ -n "$d" ] || continue
        for s in '' -wal -shm -journal; do
            [ "$real" != "$(real_place "$d")$s" ] && ! as_root test "$f" -ef "$d$s" && continue
            tf_ T_nodecmd_backup_is_database "$f"; BK_NOT=$R
            return 1
        done
        case ${real#"$(real_place "$d")"} in
        .before-restore.* | .before-import.* | .from-* | .new-server.* | .old-server.* | .unused.* | .restore | .whole)
            tf_ T_nodecmd_backup_is_kept_aside "$f"; BK_NOT=$R
            return 1
            ;;
        esac
    done
    as_root test -s "$f" || return 0
    [ "$(as_root head -c 15 -- "$f" 2>/dev/null | tr -d '\0')" != "SQLite format 3" ] || return 0
    tf_ T_nodecmd_backup_is_no_backup "$f"; BK_NOT=$R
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
        openfsd.db.*) R=$T_nodecmd_backup_kind_aside ;;
        openfsd-*Z.db) R=$T_nodecmd_backup_kind_scheduled ;;
        openfsd-cluster-*) R=$T_nodecmd_backup_kind_by_hand_group ;;
        openfsd-*) R=$T_nodecmd_backup_kind_by_hand ;;
        before-restore-*) R=$T_nodecmd_backup_kind_before_restore ;;
        whole-*) R=$T_nodecmd_backup_kind_to_fetch ;;
        pre-update-*) R=${n#pre-update-}; tf_ T_nodecmd_backup_kind_before_update "${R%-*-*.db}" ;;
        esac
    fi
}
size_() { # BYTES -> R
    if [ "$1" -lt 1024000 ]; then tf_ T_nodecmd_backup_size_kb "$((($1 + 1023) / 1024))"; elif [ "$1" -lt 1048576000 ]; then tf_ T_nodecmd_backup_size_mb "$(($1 / 1048576)).$(($1 % 1048576 * 10 / 1048576))"
    else tf_ T_nodecmd_backup_size_gb "$(($1 / 1073741824)).$(($1 % 1073741824 / 1024 * 10 / 1048576))"; fi
}
cmd_backups() { # one a line, newest first: DATE, SIZE, FILE; on a terminal also what it is. Programs read the file as the rest of the line
    local t s f w n=0
    while IFS=$'\t' read -r t s f w; do
        size_ "$s"
        [ -t 1 ] || w=''
        printf '%s\t%s\t%s\n' "$(date -d "@$t" '+%Y-%m-%d %H:%M' 2>/dev/null)" "$R" "$f${w:+$'\t'$w}"
        n=1
    done < <(backup_list)
    [ $n = 1 ] || [ ! -t 1 ] || echo "$T_nodecmd_backup_none"
}

# restore FILE: replace the database with a backup (single server only).
# Status 0 means that the server runs with it. Otherwise it runs with the data it had before, as far as that is possible.
cmd_restore() {
    local f=$1 db kept copy bad why stamp
    in_cluster && die "$T_nodecmd_restore_group"
    db=$(db_sqlite_path) || die "$T_nodecmd_restore_postgres"
    case $f in */*) ;; *) as_root test -f "$f" || f=$DATA/backups/$f ;; esac
    as_root test -f "$f" || wrong "$(tf T_nodecmd_restore_no_backup "$1")"
    as_root env "LC_ALL=$CTL_LANG" "$BIN" backup --check "$f" >&2 || die "$(tf T_nodecmd_restore_damaged "$(basename "$f")")"
    as_root grep -aq password_hash "$f" || die "$(tf T_nodecmd_restore_not_ours "$(basename "$f")")"
    ask_first "$(tf T_nodecmd_restore_question "$(basename "$f")")"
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
        log "$T_nodecmd_restore_not_placed"
        return 1
    fi
    svc start 2>/dev/null
    if ! wait_healthy 90; then
        why=${HEALTH_WHY:-$HEALTH} bad=$db.unused.$stamp
        log "$(tf T_nodecmd_restore_undoing "$why")"
        svc stop
        root_fn db_swap "$db" "$kept" "$bad" && as_root rm -f "$bad" "$bad-wal" "$bad-shm"
        svc start 2>/dev/null
        if wait_healthy 90; then log "$(tf T_nodecmd_restore_undone "$why")"
        else log "$(tf T_nodecmd_restore_undone_broken "$why" "${HEALTH_WHY:-$HEALTH}")"; fi
        return 1
    fi
    if [ -n "$copy" ]; then
        as_root rm -f "$kept" "$kept-wal" "$kept-shm" # the copy in the backups has the same data
        as_root sh -c "ls -1t '$DATA/backups'/before-restore-*.db 2>/dev/null | tail -n +4 | xargs -r rm -f"
        kept=$copy
    fi
    log "$(tf T_nodecmd_restore_done "$(basename "$f")" "$kept")"
}

cmd_uninstall() { # [--purge] [--yes]
    local left='' data=0 purge=0 a
    for a in "$@"; do case $a in --purge) purge=1 ;; --yes | -y) ASSUME_YES=1 ;; *) bad_use "$(tf T_nodecmd_unknown_argument "$a")" ;; esac; done
    [ -e "$CTL" ] || [ -e "$BIN" ] || [ -d "$ETC" ] || [ -d "$DATA" ] || die "$T_nodecmd_uninstall_nothing_here"
    ask_first "$(uninstall_text $purge)"
    update_lock 60 || die "$UPDATE_BUSY"
    held uninstall_go
}
uninstall_go() { # (with cmd_uninstall's left, data and purge)
    local mine=0
    ! unit_is_ours "$UNIT" || mine=1 # then its program is ours too, however damaged
    root_fn legacy_settle || die "$T_nodecmd_uninstall_move_open"
    if as_root test -f "$OLDD/parts"; then
        log "$T_nodecmd_uninstall_old_stays"
    fi
    root_fn data_is_theirs && data=1 # looked at first: what it goes by is removed below
    # after legacy-rollback the unit and the program of these names can be the older server's
    if unit_is_ours "$UNIT"; then
        svc stop 2>/dev/null
        as_root systemctl disable openfsd >/dev/null 2>&1
        as_root rm -f "$UNIT" "$DROPIN" "$DROPIN_DIR/20-low-ports.conf"
        as_root rmdir "$DROPIN_DIR" 2>/dev/null
    elif unit_taken; then
        left+="  $T_nodecmd_uninstall_left_service"$'\n'
    fi
    # what lets people in, while $CONF still says which of it is ours
    while IFS= read -r a; do [ -z "$a" ] || fw_close "$a"; done < <(fw_ours)
    [ "$(conf_or CADDY "")" = ours ] && have caddy && left+="  $T_nodecmd_uninstall_left_caddy"$'\n'
    caddy_remove && log "$T_nodecmd_uninstall_website_gone"
    as_root systemctl disable --now openfsd-update.timer >/dev/null 2>&1
    as_root systemctl stop openfsd-update.service >/dev/null 2>&1 # no update is going on, but terrain may be fetched
    if [ $mine = 1 ] || bin_is_ours "$BIN"; then as_root rm -f "$BIN"; elif [ -e "$BIN" ]; then left+="  $(tf T_nodecmd_uninstall_left_program "$BIN")"$'\n'; fi
    as_root rm -f "$UPD_SERVICE" "$UPD_TIMER" "$CTL" "$COMPLETION"
    [ "$HAS_SYSTEMD" = 1 ] && as_root systemctl daemon-reload
    root_fn terrain_remove
    root_fn airports_remove
    if [ $purge = 0 ]; then
        purge_dir "$SHARE" T_nodecmd_uninstall_left_programs
        as_root rm -rf "$CACHE"
        log "$(tf T_nodecmd_uninstall_done "$DATA" "$ETC" "$LOGF")"
        [ -n "$left" ] && log "$T_nodecmd_uninstall_left"$'\n'"${left%$'\n'}"
        return 0
    fi
    if [ $data = 1 ]; then
        left+="  $(tf T_nodecmd_uninstall_left_data "$DATA")"$'\n'
    else
        purge_dir "$DATA" T_nodecmd_uninstall_left_old_database
    fi
    if ! id "$SVC_USER" >/dev/null 2>&1; then
        :
    elif [ $data = 0 ] && as_root test -f "$NOT_OURS" && ! not_ours "user $SVC_USER"; then
        as_root userdel "$SVC_USER" 2>/dev/null
    else
        left+="  $(tf T_nodecmd_uninstall_left_user "$SVC_USER")"$'\n'
    fi
    purge_dir "$SHARE" T_nodecmd_uninstall_left_programs
    purge_dir "$ETC" T_nodecmd_uninstall_left_settings
    as_root rm -rf "$CACHE"
    if [ -f "$LOGF" ]; then as_root rm -f "$LOGF"; LOGF=/dev/null; fi
    log "$T_nodecmd_uninstall_done_purged"
    [ -n "$left" ] && log "$T_nodecmd_uninstall_left"$'\n'"${left%$'\n'}"
    return 0
}
uninstall_text() { # PURGE: what goes and what stays, before the question
    local n fw
    say() { wrap_ 78 "$1" "${2:-}"; printf '%s\n' "${WRAP[@]}"; }
    site_read >/dev/null 2>&1
    n=$(curl -s -m 3 "$(http_base)/api/v1/online" 2>/dev/null | jq '.clients | length' 2>/dev/null)
    fw=$(fw_ours | paste -sd' ' -)
    echo "$T_nodecmd_uninstall_intro"
    if [ "${n:-0}" = 0 ]; then say "  - $T_nodecmd_uninstall_stops" "    "; else say "  - $(tf T_nodecmd_uninstall_stops_online "$n")" "    "; fi
    say "  - $T_nodecmd_uninstall_deletes" "    "
    [ -z "$fw" ] || say "  - $(tf T_nodecmd_uninstall_closes_ports "$fw")" "    "
    if as_root test -f "$CADDY_DIR/openfsd.caddy"; then say "  - $T_nodecmd_uninstall_website" "    "; fi
    if [ "$1" = 0 ]; then
        if [ -z "${IS_COUNT:-}" ]; then say "$(tf T_nodecmd_uninstall_keeps "$DATA" "$ETC")"; else say "$(tn T_nodecmd_uninstall_keeps_count "$IS_COUNT" "$IS_COUNT" "$DATA" "$ETC")"; fi
    elif [ -z "${IS_COUNT:-}" ]; then say "  - $(tf T_nodecmd_uninstall_data "$DATA/backups")" "    "
    else say "  - $(tn T_nodecmd_uninstall_data_count "$IS_COUNT" "$IS_COUNT" "$DATA/backups")" "    "; fi
    if in_cluster || [ "$(fleet_count)" -gt 1 ]; then say "$(tf T_nodecmd_uninstall_in_network "$(fleet_network)")"; fi
    if [ "$1" = 1 ]; then
        printf '%s' "$T_nodecmd_uninstall_question_purge"
    else
        printf '%s' "$T_nodecmd_uninstall_question"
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
purge_dir() { # DIR TEXT: everything in it but an older server's database and the record of it (cmd_uninstall's left)
    as_root test -d "$1" || return 0
    if not_ours "folder $1"; then
        left+="  $(tf T_nodecmd_uninstall_left_from_before "$1")"$'\n'
        return 0
    fi
    as_root find "$1" -mindepth 1 -maxdepth 1 ! -name '*.old-server.*' ! -name 'old-server*' ! -name not-ours -exec rm -rf {} +
    # the list of what is not ours goes last, with the folder
    if [ "$(as_root ls -A "$1")" = not-ours ]; then as_root rm -f "$1/not-ours"; fi
    as_root rmdir "$1" 2>/dev/null || left+="  $(tf "$2" "$1")"$'\n'
}

# ---- the command line: help, checks, questions ---------------------------------

# The help of every command: after @COMMAND its usage, then what it says. The names of commands and options are here, and
# the code and tab completion read them; what they do is said by the texts named T_help_... (help_lines has the layout).
cli_help_text() {
    cat <<'CLIHELP'
@status
status [--json]
T_help_status
T_help_status_exit
T_help_status_no_root
@logs
logs [-f] [-n LINES]
T_help_logs
  -f, --follow      T_help_logs_follow
  -n, --lines N     T_help_logs_lines
@performance
performance [SERVER]
T_help_performance
@link
link
T_help_link
@health
health
T_help_health
T_help_health_no_root
@version
version
T_help_version
@start
start
T_help_start
@stop
stop
T_help_stop
@restart
restart [--force]
T_help_restart
  --force           T_help_restart_force
@settings
settings [WORD] [--changed] [--json]
T_help_settings
  --changed         T_help_settings_changed
T_help_examples > openfsdctl settings demo
                > openfsdctl settings --changed
@get
get NAME
T_help_get
T_help_example > openfsdctl get demo_pilots
@set
set NAME=VALUE... [--no-restart] [--stdin] [--force]
T_help_set
  --no-restart      T_help_set_no_restart
  --stdin           T_help_set_stdin
  --force           T_help_set_force
T_help_examples > openfsdctl set demo_pilots=0
                > openfsdctl set v2_max_per_ip=50 backup_interval=1h
@unset
unset NAME... [--no-restart] [--force]
T_help_unset
@setup
setup
T_help_setup
@backup
backup [FILE]
T_help_backup
T_help_backup_keep
@backups
backups
T_help_backups
@restore
restore FILE [--yes]
T_help_restore
@update
update [--check] [--version V|--bundle FILE] [--force] [--yes]
T_help_update
  --check           T_help_update_check
  --version V       T_help_update_version
  --bundle FILE     T_help_update_bundle
  --force           T_help_update_force
@rollback
rollback [--force] [--yes]
T_help_rollback
@auto-update
auto-update [on|off] [OPTIONS]
T_help_auto_update
  --channel C       T_help_auto_update_channel
  --window 02-05    T_help_auto_update_window
  --window any      T_help_auto_update_window_any
  --soak 24         T_help_auto_update_soak
  --stagger 30      T_help_auto_update_stagger
T_help_auto_update_now
  sudo systemctl start openfsd-update
@firewall
firewall
T_help_firewall
@terrain
terrain
T_help_terrain
@fleet
fleet COMMAND
T_help_fleet
  list [--json]         T_help_fleet_list
  status [--json]       T_help_fleet_status
  add USER@HOST [--name N] [--role R] [--host ADDRESS] [--region G]
      [--cluster-addr IP:PORT] [--replace] [--force]
                        T_help_fleet_add
  edit NAME [--ssh USER@HOST] [--host ADDRESS] [--region G] [--name NEW]
  remove NAME [--force] T_help_fleet_remove
  restart [NAME...]     T_help_fleet_restart
  update [VERSION] [NAME...]
                        T_help_fleet_update
  set NAME=VALUE... [SERVER...] [--stdin]
                        T_help_fleet_set
  make-group USER@HOST USER@HOST [voter|witness] [--id ID] [--addr IP:PORT]
                        T_help_fleet_make_group
                        --cancel: T_help_fleet_make_group_cancel
  sync [--from NAME]    T_help_fleet_sync
  push                  T_help_fleet_push
  connect USER@HOST     T_help_fleet_connect
  --yes                 T_help_fleet_yes
T_help_fleet_away
@cluster
cluster ARGUMENTS
T_help_cluster
@key
key
T_help_key
@bundle
bundle [FILE]
T_help_bundle
@install
install [OPTIONS]
T_help_install
  --yes                 T_help_install_yes
  --host ADDRESS        T_help_install_host
  --server-name NAME, --location PLACE
                        T_help_install_server_name
  --domain DOMAIN       T_help_install_domain
  --web-port N, --client-port N
                        T_help_install_ports
  --demo N              T_help_install_demo
  --name NAME           T_help_install_name
  --version V, --channel stable|beta|dev, --bundle FILE, --source DIR|REF
                        T_help_install_what
  --migrate DATABASE    T_help_install_migrate
  --fresh               T_help_install_fresh
  --no-start, --no-firewall, --no-https, --no-backups, --no-auto-update
                        T_help_install_without
  --legacy-fsd, --no-legacy-fsd
                        T_help_install_legacy_fsd
@migrate-legacy
migrate-legacy [DATABASE]
T_help_migrate_legacy
@legacy-rollback
legacy-rollback [--yes]
T_help_legacy_rollback
@uninstall
uninstall [--purge] [--yes]
T_help_uninstall
@completion
completion bash
T_help_completion
@console
console
T_help_console
CLIHELP
}
# The options of COMMAND, and the words after it (of fleet), as its help has them. Tab completion lives on this.
cli_options() { cli_section "$1" | awk 'NR==1 || /^ +/ && !/openfsdctl/' | grep -oE -- '(^|[^[:alnum:]-])--?[a-z][a-z-]*' | sed 's/^[^-]//' | sort -u; }
cli_words() { cli_section "$1" | sed -n 's/^  \([a-z][a-z-]*\).*/\1/p'; }
cli_section() { cli_help_text | awk -v c="@$1" '/^@/{on=$0==c; next} on'; }
cli_help() { # COMMAND: its section of cli_help_text, the first line as usage. Status 1: there is none
    local use
    {
        IFS= read -r use || return 1
        tf T_help_usage "openfsdctl $use"
        printf '\n\n'
        help_lines
    } < <(cli_section "$1")
}
cli_commands() { cli_help_text | sed -n 's/^@//p'; }
# Lines of a help on stdin, with their texts: a text alone is a paragraph, one after an option is a column beside it, a
# second one after "|" is a column more, and one before ">" is a label with commands after it.
help_lines() {
    local l k pre rest i more N R
    local -a WRAP
    while IFS= read -r l; do
        case $l in
        *T_help_*) ;;
        *'> '*) printf '%*s%s\n' "$more" '' "${l#*> }"; continue ;; # another command, below the first
        *) printf '%s\n' "$l"; continue ;;
        esac
        pre=${l%%T_help_*}
        k=${l#"$pre"}
        rest=${k#"${k%% *}"} k=${k%% *}
        case $rest in
        ' > '*)
            vlen_ "${!k}"
            more=$((N < 10 ? 11 : N + 1))
            printf '%s%*s%s\n' "${!k}" $((more - N)) '' "${rest# > }"
            continue
            ;;
        ' | '*)
            rest=${rest# | }
            case $rest in T_help_*) rest=${!rest} ;; esac
            vlen_ "${!k}"
            printf '%s%s%*s%s\n' "$pre" "${!k}" $((N < 26 ? 27 - N : 1)) '' "$rest"
            continue
            ;;
        esac
        wrap_ $(((${#pre} ? 79 : 78) - ${#pre})) "${!k}"
        printf '%s%s\n' "$pre" "${WRAP[0]}"
        for i in "${WRAP[@]:1}"; do printf '%*s%s\n' ${#pre} '' "$i"; done
    done
}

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
    printf '%s\n' "$(tf T_nodecmd_error "${C_ERR:-}" "${C_0:-}" "$1")" >&2
    if [ -n "${CLI_CMD:-}" ]; then
        printf '%s\n' "$(tf T_nodecmd_usage "$(cli_help_text | awk -v c="@$CLI_CMD" 'p{print;exit} $0==c{p=1}')")" >&2
        printf '%s\n' "$(tf T_nodecmd_more "$CLI_CMD")" >&2
    else
        echo "$T_nodecmd_all_commands" >&2
    fi
    exit 2
}
# need_val "$@": the option $1 has a value after it
need_val() { [ $# -ge 2 ] && [ -n "$2" ] && case $2 in --*) false ;; esac || bad_use "$(tf T_nodecmd_needs_value "$1")"; }
no_args() { [ $# = 0 ] || [ -n "${OPENFSD_CTL_CALLER:-}" ] || bad_use "$(tf T_nodecmd_unknown_argument "$1")"; }

# ask_first QUESTION: before something that cannot be undone. --yes, a manager and the console have asked already.
ask_first() { # QUESTION [if-asked]: with if-asked, no terminal to ask on is a yes (updates by a script)
    local a
    [ "${ASSUME_YES:-0}" = 1 ] || [ -n "${OPENFSD_CTL_CALLER:-}" ] || [ "${UI_ACTIVE:-0}" = 1 ] && return 0
    [ -t 0 ] && [ -t 2 ] || { [ "${2:-}" = if-asked ] && return 0; die "$T_nodecmd_ask_no_terminal"; }
    printf '%s ' "$(tf T_nodecmd_ask "$1")" >&2
    read -r a
    case $a in y* | Y*) return 0 ;; esac
    echo "$T_nodecmd_ask_no" >&2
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
    [ $look = 1 ] || { have sudo || die "$T_nodecmd_no_sudo"; die "$(tf T_nodecmd_needs_root "$*")"; }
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
    n=$(catalog | cut -d'|' -f1 | sed 's/^OPENFSD_//' | tr A-Z a-z | nearest "${n,,}") || wrong "$(tf T_nodecmd_no_setting "$1")"
    wrong "$(tf T_nodecmd_no_setting_nearest "$1" "$n")"
}
cmd_settings() {
    local w='' changed=0 json=0 g k grp t label help def cur n=0 last=''
    while [ $# -gt 0 ]; do
        case $1 in --changed) changed=1 ;; --json) json=1 ;; -*) bad_use "$(tf T_nodecmd_unknown_option "$1")" ;; *) [ -z "$w" ] || bad_use "$T_nodecmd_settings_one_word"; w=${1,,} w=${w#openfsd_} ;; esac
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
            [ "$g" = "$last" ] || { [ $n = 0 ] || echo; cat_group_ "$g"; [ "$g" != - ] || R=$T_nodecmd_settings_group_managed; printf '%s%s%s\n' "$C_B" "$R" "$C_0"; last=$g; }
            k=${k#OPENFSD_} n=$((n + 1))
            printf '  %-24s %s%-22s%s %s\n' "${k,,}" "$([ -n "$cur" ] || printf %s "$C_D")" "${cur:-${def:-$T_nodecmd_settings_not_set}}" "$C_0" "$label"
            if [ -n "$w" ]; then local -a L; wrap_into L 72 "$help"; printf '      %s\n' "${L[@]}"; fi
        done < <(catalog)
    done
    if [ $n = 0 ]; then
        [ -n "$w" ] && wrong "$(tf T_nodecmd_settings_none "$w")"
        echo "$T_nodecmd_settings_all_default"
        return 0
    fi
    [ -n "$w" ] || [ ! -t 1 ] || printf '\n%s\n' "$T_nodecmd_settings_hint"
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
    for a in "$@"; do case $a in --json) json=1 ;; *) bad_use "$(tf T_nodecmd_unknown_argument "$a")" ;; esac; done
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
        echo "$T_nodecmd_status_not_installed"
        return 3
    fi
    case ${F[state_kind]} in ok) k=$C_OK ;; warn) k=$C_WARN ;; *) k=$C_ERR ;; esac
    word="$k$G_DOT ${F[state]}$C_0"
    if [ -n "${F[since_epoch]}" ]; then word=$(tf T_nodecmd_status_head_since "$C_B" "$C_0" "${F[node_name]:-${F[hostname]}}" "$word" "$(when "${F[since_epoch]}")")
    else word=$(tf T_nodecmd_status_head "$C_B" "$C_0" "${F[node_name]:-${F[hostname]}}" "$word"); fi
    printf '%s\n\n' "$word"
    [ -z "${F[problem]}" ] || st_row "$T_nodecmd_status_row_problem" "${F[problem]}"
    if [ "${F[healthy]}" = 1 ]; then
        st_row "$T_nodecmd_status_row_online" "$(tn T_nodecmd_status_online "${F[fsd_clients]:-0}" "${F[fsd_clients]:-0}")"
    else
        [ "${F[active]}" = active ] || st_row "$T_nodecmd_status_row_start" "sudo openfsdctl start"
        st_row "$T_nodecmd_status_row_find_out" "sudo openfsdctl logs -n 30"
    fi
    [ "${F[role]:-all}" = all ] || st_row "$T_nodecmd_status_row_role" "$([ -n "${F[edge_id]}" ] && tf T_nodecmd_status_role_edge "${F[role]}" "${F[edge_id]}" || echo "${F[role]}")"
    if [ -n "${F[cluster_id]}" ]; then
        if [ "${F[cluster_writable]:-}" = true ]; then v=$(tf T_nodecmd_status_cluster_ok "${F[cluster_id]}" "${F[cluster_node]}"); else v=$(tf T_nodecmd_status_cluster_bad "${F[cluster_id]}" "${F[cluster_node]}"); fi
        st_row "$T_nodecmd_status_row_cluster" "$v"
    fi
    for k in $(fsd_public_ports); do st_row "$(tf T_nodecmd_status_row_port "$k")" "$T_nodecmd_status_port_open"; done
    v="${F[version]}"
    if [ -n "${F[update_available]}" ]; then v=$(tf T_nodecmd_status_version_out "$v" "$C_WARN" "${F[update_available]}" "$C_0")
    elif [ "${F[update_kind]}" = newest ]; then
        if k=$(epoch "${F[last_check]}") && [ $(($(now) - k)) -gt 172800 ]; then v=$(tf T_nodecmd_status_version_newest_when "$v" "$(when "$k")"); else v=$(tf T_nodecmd_status_version_newest "$v"); fi
    fi
    st_row "$T_nodecmd_status_row_version" "$v"
    if [ -n "${NO_ROOT:-}" ]; then
        st_row "" "$T_nodecmd_status_not_root"
    else
        st_row "$T_nodecmd_status_row_updates" "$([ "${F[auto_update]}" = on ] && tf T_nodecmd_status_updates_on "${F[channel]}" || echo "$T_nodecmd_status_updates_off")"
        case ${F[update_kind]}:${F[update_status]} in new:* | newest:* | updated:* | undone:* | :*) ;; *) st_row "" "${F[update_status]}" ;; esac
        [ -z "${F[update_undone]}" ] || st_row "$T_nodecmd_status_row_undone" "${F[update_undone]}" "$C_WARN"
        b=$(cmd_backups | head -n1)
        if [ -n "$b" ]; then st_row "$T_nodecmd_status_row_backup" "$(tf T_nodecmd_status_backup_newest "${b%%$'\t'*}")"; else st_row "$T_nodecmd_status_row_backup" "$(tf T_nodecmd_status_backup_none "$C_WARN" "$C_0")"; fi
    fi
    [ "${F[disk_free_mb]:-9999}" -ge 1024 ] || st_row "$T_nodecmd_status_row_disk" "$(tf T_nodecmd_status_disk_low "$C_WARN" "${F[disk_free_mb]}" "$C_0")"
    [ "${F[clock_synced]}" != no ] || st_row "$T_nodecmd_status_row_clock" "$(tf T_nodecmd_status_clock_wrong "$C_WARN" "$C_0")"
    [ "${F[healthy]}" = 1 ] || return 3
    # last and on a line of its own: it is long, and people copy it
    [ -z "${F[join_link]}" ] || printf '\n  %s\n%s\n' "$T_nodecmd_status_join_link" "${F[join_link]}"
}

cmd_completion() {
    local c
    [ "$#:${1:-}" = 1:bash ] || bad_use "$T_nodecmd_which_shell"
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
    local R
    tf_ T_help_usage "sudo openfsdctl [COMMAND]"
    fit_ "$R" 38
    printf '%s %s\n\n' "$R" "$T_help_all_console"
    help_lines <<'USAGE'
  status                 T_help_all_status
  logs [-f]              T_help_all_logs
  performance [SERVER]   T_help_all_performance
  link                   T_help_all_link

  start  stop  restart
  settings [WORD]        T_help_all_settings
  set NAME=VALUE ...     T_help_all_set | (get NAME, unset NAME)
  setup                  T_help_all_setup

  backup [FILE]          T_help_all_backup | T_help_all_backups
  restore FILE           T_help_all_restore
  update                 T_help_all_update
  rollback               T_help_all_rollback
  auto-update [on|off]   T_help_all_auto_update

  fleet                  T_help_all_fleet
  firewall  key  bundle  cluster  health  version  terrain  completion
  install  uninstall  migrate-legacy  legacy-rollback

T_help_all_more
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
    text=$(tf T_setup_welcome_intro "$C_B" "$C_0")
    text+=$'\n\n'$(tf T_setup_welcome_questions "${C_ACC}sudo openfsdctl${C_0}")
    while :; do
        ui_size
        UI_TITLE='' UI_STEP='' UI_BODY=("")
        if [ "$ROWS" -ge 22 ]; then for i in "${LOGO[@]}"; do UI_BODY+=("  $C_ACC$C_B$i$C_0"); done; UI_BODY+=(""); fi
        wrap_ $((W - 4)) "$text"
        for i in "${WRAP[@]}"; do UI_BODY+=("  $i"); done
        UI_BODY+=("" "  $C_D$(tf T_setup_welcome_version "$(bin_version)" "$OS_NAME")$C_0")
        tf_ T_setup_welcome_keys "$K_EN"; UI_HINT=$R
        ui_draw
        ui_key
        case $KEY in enter | space | right) return 0 ;; esc | q) return 1 ;; esac
    done
}

v_name() {
    [ -n "$(trim "$1")" ] || { echo "$T_setup_check_no_name"; return 1; }
    case $1 in *:* | *[[:cntrl:]]*) echo "$T_setup_check_no_colon"; return 1 ;; esac
    [ ${#1} -le 63 ] || { echo "$T_setup_check_name_long"; return 1; }
}
# A name or address as people paste it: without spaces, http:// and what comes after the name
norm_host() {
    local h
    h=$(trim "$1")
    case $h in *://*) h=${h#*://} ;; esac
    h=${h%%/*}
    no_brackets "${h,,}"
}
v_host() { is_host "$(norm_host "$1")" || { echo "$T_setup_check_host"; return 1; }; }
v_pw() { # bcrypt takes 72 bytes, not characters
    local LC_ALL=C
    [ ${#1} -ge 8 ] && [ ${#1} -le 72 ] || { echo "$T_setup_check_password"; return 1; }
}
v_pw_opt() { [ -z "$1" ] || v_pw "$1"; }
v_domain() {
    local d
    d=$(norm_host "$1")
    if is_ip "$d"; then echo "$T_setup_check_domain_is_ip"; return 1; fi
    case $d in *.*) is_host "$d" && return 0 ;; esac
    echo "$T_setup_check_domain"
    return 1
}
v_port() { [[ $1 =~ ^[0-9]{1,5}$ ]] && [ $((10#$1)) -ge 1 ] && [ $((10#$1)) -le 65535 ] || { echo "$T_setup_check_port"; return 1; }; }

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
    for v in W_NAME W_HOST W_LOCATION W_LEGACY W_HTTPS W_DOMAIN W_WEB W_V2 W_FSD W_IDLE W_BACKUPS W_AUTOUPD W_FIREWALL W_DEMO W_AIRPORTS W_ADMIN_PW; do
        if [ "$1" = back ]; then printf -v "$v" %s "${GIVEN[$v]:-}"; else GIVEN[$v]=${!v:-}; fi
    done
    W_ADDR='' W_SIGN_CID='' W_SIGN_PW='' W_SIGNED=''
}

# ---- an older server ----

fsd_port_list() { printf '%s' "$W_FSD" | sed 's/[^,]*://g; s/,/, /g'; }
wiz_where() { # N: where that server's data is, for people
    case ${LG["$1|src"]} in
    postgres) printf '%s' "$T_setup_old_pick_data_postgres" ;;
    mysql) printf '%s' "$T_setup_old_pick_data_mysql" ;;
    *) if [ -n "${LG["$1|db"]:-}" ]; then tf T_setup_old_pick_data "${LG["$1|db"]}"; else printf '%s' "$T_setup_old_pick_data_container"; fi ;;
    esac
}
wiz_move_text() { # what was found, and what the new server will do with it: short, the choices are below it
    local n=$W_MIGRATE new fwk
    printf '%s ' "$(tn T_setup_old_found "${LG["$n|accounts"]}" "${LG["$n|title"]}" "${LG["$n|accounts"]}")"
    if [ "${LG["$n|src"]}" = mysql ]; then
        echo "$T_setup_old_all_come_mysql"
    else
        echo "$T_setup_old_all_come"
    fi
    if [ -n "${LG["$n|host"]:-}" ]; then echo "$(tf T_setup_old_answers "$W_NAME" "$W_HOST" "$(web_url)")"; else echo "$(tf T_setup_old_answers_own_address "$W_NAME" "$W_HOST" "$(web_url)")"; fi
    if [ "$W_LEGACY" = 1 ]; then
        echo "$(tf T_setup_old_port_stays "$(fsd_port_list)")"
    else
        echo "$T_setup_old_port_closed"
    fi
    new=", $(tf T_setup_old_new_encryption "${W_V2##*:}")"
    [ "$W_BACKUPS" = 1 ] && new+=", $(tf T_setup_old_new_backups "$(backup_every)")"
    [ "$W_AUTOUPD" = 1 ] && new+=", $T_setup_old_new_updates"
    fwk=$(fw_kind)
    [ "$W_FIREWALL" = 1 ] && [ "$fwk" != none ] && new+=", $(tf T_setup_old_new_firewall "$fwk")"
    [ "$W_HTTPS" = caddy ] && new+=", $(tf T_setup_old_new_https "$W_DOMAIN")"
    echo "$(tf T_setup_old_new "${new#, }")"
}
backup_every() { local v; v=$(env_or OPENFSD_BACKUP_INTERVAL 6h); case $v in off | 0) v=6h ;; esac; case $v in 1h) printf '%s' "$T_setup_extras_every_hour" ;; *h) tn T_setup_extras_every_hours "${v%h}" "${v%h}" ;; *m) tn T_setup_extras_every_minutes "${v%m}" "${v%m}" ;; *) tf T_setup_extras_every_other "$v" ;; esac; } # "every 6 hours"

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
    W_V2=${W_V2:-$(env_or OPENFSD_V2_LISTEN :6810)}
    [ -n "${W_BACKUPS:-}" ] || case $(env_or OPENFSD_BACKUP_INTERVAL 6h) in off | 0) W_BACKUPS=0 ;; *) W_BACKUPS=1 ;; esac
    W_FIREWALL=${W_FIREWALL:-$([ "$(conf_or FIREWALL on)" = off ] && echo 0 || echo 1)}
    W_AUTOUPD=${W_AUTOUPD:-$([ "$(conf_or AUTO_UPDATE on)" = off ] && echo 0 || echo 1)}
    W_DEMO=${W_DEMO:-$(env_or OPENFSD_DEMO_PILOTS 0)}
    W_AIRPORTS=${W_AIRPORTS:-$(env_or OPENFSD_AIRPORTS ask)}
    W_LEGACY=${W_LEGACY:-0} W_HTTPS=${W_HTTPS:-none} W_DOMAIN=${W_DOMAIN:-} W_ADMIN_PW=${W_ADMIN_PW:-}
    W_FSD=${W_FSD:-0.0.0.0:6809} W_IDLE=${W_IDLE:-}
}
# The website's address as people type it
# dns_text TEXT TEXT-UNKNOWN ARG...: a text about the DNS record this server needs, whose last arguments are its type and
# the server's public address; the second one when that is not known (no lookup)
dns_text() { if is_private_ip "$W_PUB"; then tf "$2" "${@:3}"; else tf "$1" "${@:3}" "$(case $W_PUB in *:*) echo AAAA ;; *) echo A ;; esac)" "$W_PUB"; fi; }
web_local() { [ "$W_HTTPS" = none ] && case $W_WEB in 127.* | localhost:* | "[::1]:"*) ;; *) false ;; esac; } # behind the operator's own web server
web_url() {
    local p=${W_WEB##*:}
    case $W_HTTPS in
    caddy) printf 'https://%s' "$W_DOMAIN" ;;
    keep) printf '%s' "${LG["$W_MIGRATE|url"]:-http://$(in_url "$W_HOST"):$p}" ;;
    *) if [ -n "${IS_URL:-}" ] && addr_same; then printf '%s' "$IS_URL"; elif web_local; then printf 'http://%s' "$W_WEB"; else printf 'http://%s%s' "$(in_url "$W_HOST")" "$([ "$p" = 80 ] || echo ":$p")"; fi ;;
    esac
}

# ---- the questions ----
#
# Each asks one thing, puts the answer into W_* and returns 0; status 1, with nothing changed, when the user goes
# back. So the list of the answers (wiz_ready) can call any of them again.

wiz_name() {
    ui_input "$T_setup_name_title" "$T_setup_name_hint" "$W_NAME" "" v_name || return 1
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
        [ -z "$keep" ] || menu_add keep "$(tf T_setup_addr_keep "$keep")" "$T_setup_addr_keep_hint $([ -n "$W_MIGRATE" ] && tf T_setup_addr_keep_website "$(W_HTTPS=keep W_HOST=$keep web_url)")"
        menu_add domain "$T_setup_addr_domain" "$T_setup_addr_domain_hint"
        if is_private_ip "$W_PUB"; then
            menu_add ip "$(tf T_setup_addr_private "$W_PUB")" "$T_setup_addr_private_hint"
        elif behind_nat; then
            menu_add ip "$(tf T_setup_addr_internet "$W_PUB")" "$(tf T_setup_addr_internet_router_hint "$W_LAN")"
            menu_add lan "$(tf T_setup_addr_local "$W_LAN")" "$T_setup_addr_local_hint"
        else
            menu_add ip "$(tf T_setup_addr_internet "$W_PUB")" "$T_setup_addr_internet_hint"
        fi
        menu_add other "$T_setup_addr_other" "$T_setup_addr_other_hint"
        ui_menu "$T_setup_addr_title" "$T_setup_addr_hint" "$def" || return 1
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
            ui_input "$T_setup_addr_other_title" "$T_setup_addr_other_text" "$([ "$W_HOST" = "$W_PUB" ] || echo "$W_HOST")" "" v_host || continue
            host=$(norm_host "$REPLY")
            ;;
        esac
        wiz_port tcp "${W_WEB##*:}" || continue
        web=$REPLY
        [ "$W_V2" = off ] || wiz_port udp "${W_V2##*:}" || continue
        [ "$W_V2" = off ] || [ "$REPLY" = "${W_V2##*:}" ] || W_V2=:$REPLY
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
        ui_input "$T_setup_domain_title" "$(dns_text T_setup_domain_hint T_setup_domain_hint_unknown)" "$dom" "" v_domain || return 1
        dom=$(norm_host "$REPLY")
        busy "$(tf T_setup_domain_looking_up "$dom")$G_ELL"
        dns=$(resolve_host "$dom")
        case $(own_ip "$dns" && echo own):$dns in
        own:*) ;;
        :)
            ui_confirm "$T_setup_domain_nowhere" "$(dns_text T_setup_domain_nowhere_text T_setup_domain_nowhere_text_unknown "$dom")" yes "$T_setup_domain_go_on" "$T_setup_domain_again" || continue ;;
        *)
            ui_confirm "$T_setup_domain_elsewhere" "$(tf T_setup_domain_elsewhere_text "$dom" "$dns" "$W_PUB" "$W_PUB")" no "$T_setup_domain_use_anyway" "$T_setup_domain_again" || continue ;;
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
        menu_add caddy "$T_setup_https_yes" "$(tf T_setup_https_yes_hint "$1")"
        menu_add none "$T_setup_https_no" "$(tf T_setup_https_no_hint "$1" "${W_WEB##*:}")"
        ui_menu "$T_setup_https_title" "$T_setup_https_hint" "$def" || return 1
        def=$REPLY_KEY
        while [ "$def" = caddy ]; do
            p=80
            port_taken tcp 80 "$W_MIGRATE" || { p=443; port_taken tcp 443 "$W_MIGRATE"; } || break
            menu_reset
            menu_add again "$T_setup_https_again" "$T_setup_https_again_hint"
            menu_add none "$T_setup_https_without" "$(tf T_setup_https_without_hint "$1" "${W_WEB##*:}")"
            ui_menu "$(tf T_setup_port_used "$p")" "$(port_text T_setup_https_used T_setup_https_used_process "$p")" again || continue 2
            def=caddy
            [ "$REPLY_KEY" = none ] && def=none
        done
        REPLY=$def
        return 0
    done
}
# port_text TEXT TEXT-PROCESS PORT: a text about the program that has PORT (port_taken); the first one when nobody knows which
port_text() { if [ "$PORT_PID" = 0 ]; then tf "$1" "$3"; else tf "$2" "$PORT_NAME" "$PORT_PID" "$3"; fi; }
free_port() { # PROTO PORT: the first free one of the usual others
    local p=$2 c
    [ "$1" = udp ] || set -- "$1" $((p + 79)) # 8080 before 8001
    for c in $(($2 + 1)) $((p + 1)) $((p + 2)) $((p + 3)) 8080 8081 18000; do
        [ "$c" -gt 1024 ] && [ "$c" -le 65535 ] && ! port_taken "$1" "$c" && { printf '%s' "$c"; return; }
    done
    printf '%s' $((p + 10))
}
# wiz_port tcp|udp PORT: a free port for the website (tcp) or the openfsd client (udp) in REPLY; asks only when another
# program has PORT. Status 1: back
wiz_port() {
    local p=$2 alt used
    while port_taken "$1" "$p" "$W_MIGRATE"; do
        if [ "$1" = tcp ]; then used=$(port_text T_setup_port_used_website T_setup_port_used_website_process "$p"); else used=$(port_text T_setup_port_used_client T_setup_port_used_client_process "$p"); fi
        alt=$(free_port "$1" "$p")
        menu_reset
        menu_add alt "$(tf T_setup_port_use "$alt")" "$([ "$1" = tcp ] && tf T_setup_port_use_website_hint "$alt" || echo "$T_setup_port_use_client_hint")"
        menu_add type "$T_setup_port_type"
        menu_add again "$T_setup_port_again" "$T_setup_port_again_hint"
        ui_menu "$(tf T_setup_port_used "$p")" "$used" alt || return 1
        case $REPLY_KEY in
        alt) p=$alt ;;
        type) ui_input "$([ "$1" = tcp ] && echo "$T_setup_port_type_website" || echo "$T_setup_port_type_client")" "$T_setup_port_type_hint" "$alt" "" v_port && p=$((10#$REPLY)) ;;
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
    ui_input "$T_setup_port_website" "$(tf T_setup_port_website_hint "$W_HOST" "${W_WEB##*:}")" "${W_WEB##*:}" "" v_port || return 1
    p=$((10#$REPLY))
    wiz_port tcp "$p" || return 1
    [ "$REPLY" = "${W_WEB##*:}" ] || W_WEB=:$REPLY
}

wiz_cport() { # the row "Client port"
    ui_input "$T_setup_port_type_client" "$T_setup_port_client_hint" "${W_V2##*:}" "" v_port || return 1
    wiz_port udp "$((10#$REPLY))" || return 1
    W_V2=${W_V2%:*}:$REPLY
}
wiz_clients() {
    menu_reset
    if [ -n "$W_MIGRATE" ]; then
        # closing it cuts off everyone the old server has
        menu_add 1 "$T_setup_clients_keep" "$(tf T_setup_clients_keep_hint "$(fsd_port_list)")"
        menu_add 0 "$T_setup_clients_encrypted" "$T_setup_clients_encrypted_hint"
        ui_menu "$T_setup_clients_title" "$T_setup_clients_hint" "$W_LEGACY" || return 1
    else
        menu_add 0 "$T_setup_clients_close" "$T_setup_clients_close_hint"
        menu_add 1 "$T_setup_clients_leave" "$T_setup_clients_leave_hint"
        ui_menu "$(tf T_setup_clients_port_title "$(fsd_port_list)")" "$T_setup_clients_port_hint" "$W_LEGACY" || return 1
    fi
    W_LEGACY=$REPLY_KEY
}

wiz_admin() {
    local first err=''
    while :; do
        ui_input "$T_setup_admin_title" "$err$([ "$IS_SET" = 1 ] && echo "$T_setup_admin_hint_keep" || echo "$T_setup_admin_hint_random")" "$W_ADMIN_PW" secret v_pw_opt || return 1
        if [ -z "$REPLY" ] || [ "$REPLY" = "$W_ADMIN_PW" ]; then W_ADMIN_PW=$REPLY; return 0; fi
        first=$REPLY err=''
        ui_input "$T_setup_admin_again" "$T_setup_admin_again_hint" "" secret || continue
        if [ "$REPLY" = "$first" ]; then W_ADMIN_PW=$first; return 0; fi
        W_ADMIN_PW='' err=$T_setup_admin_different$'\n\n'
    done
}

wiz_extras() { # [ITEM]
    local fwk i
    fwk=$(fw_kind)
    menu_reset
    M_CHECKMODE=1
    menu_tick backups "$T_setup_extras_backups" "$(tf T_setup_extras_backups_hint "$(backup_every)" "$(env_or OPENFSD_BACKUP_KEEP 12)" "$DATA/backups")" "$W_BACKUPS"
    menu_tick autoupd "$T_setup_extras_updates" "$T_setup_extras_updates_hint" "$W_AUTOUPD"
    if [ "$fwk" != none ]; then
        menu_tick firewall "$(tf T_setup_extras_firewall "$fwk")" "$T_setup_extras_firewall_hint" "$W_FIREWALL"
    fi
    i=20
    [ "${W_DEMO:-0}" -gt 0 ] && i=$W_DEMO
    menu_tick demo "$T_setup_extras_demo" "$(tn T_setup_extras_demo_hint "$i" "$i")" "$([ "$W_DEMO" != 0 ] && echo 1 || echo 0)"
    ui_menu "$T_setup_extras_title" "$T_setup_extras_hint" "${1:-}" || return 1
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

wiz_airports() {
    airports_ask "$T_airports_title" "$W_AIRPORTS" || return 1
    W_AIRPORTS=$REPLY
}

wiz_row() { row_ 15 "$2" 0 "$3"; menu_add "$1" "$R" "${4:-}"; } # KEY LABEL VALUE [DESCRIPTION]
# The answers, one in a row. Choosing one asks its question again and comes back here.
wiz_ready() {
    local v fwk go=$T_setup_ready_install text=$T_setup_ready_hint
    menu_reset
    if [ -n "$W_MIGRATE" ]; then
        v=$T_setup_ready_move_hint
        [ "${LG["$W_MIGRATE|active"]}" = 1 ] && v=$T_setup_ready_move_hint_active
        go=$T_setup_ready_move
    elif [ "$IS_SET" = 1 ]; then
        go=$T_setup_ready_apply text="$T_setup_ready_now $text"
        v=$T_setup_ready_apply_hint
    else
        v=$T_setup_ready_install_hint
    fi
    menu_add go "$go" "$v"
    wiz_row name "$T_setup_ready_row_name" "$W_NAME"
    wiz_row addr "$T_setup_ready_row_address" "$W_HOST" "$([ "$W_HOST" = "$W_PUB" ] && behind_nat && tf T_setup_ready_address_router "$W_LAN")"
    v=$(web_url)
    if [ "$W_HTTPS" = caddy ] && addr_same && ! caddy_works "$W_DOMAIN"; then v=$(tf T_setup_ready_website_no_certificate "$v"); fi
    wiz_row web "$T_setup_ready_row_website" "$v" "$(if web_local; then echo "$T_setup_ready_website_local"; elif [ "$W_HTTPS" = none ] && [ "${v#https}" = "$v" ]; then echo "$T_setup_ready_website_http"; fi)"
    [ "${W_V2##*:}" = 6810 ] || wiz_row cport "$T_setup_ready_row_client_port" "UDP ${W_V2##*:}" "$T_setup_ready_client_port_hint"
    if [ -n "$W_MIGRATE" ] || [ "$W_LEGACY" = 1 ]; then
        wiz_row clients "$T_setup_ready_row_old_port" "$([ "$W_LEGACY" = 1 ] && tf T_setup_ready_old_port_open "$(fsd_port_list)" || echo "$T_setup_ready_old_port_closed")"
    fi
    if [ -n "$W_MIGRATE" ]; then
        wiz_row "$([ -n "${W_MIGRATE_ARG:-}" ] && echo go || echo old)" "$T_setup_ready_row_accounts" "$(tn T_setup_ready_accounts_all "${LG["$W_MIGRATE|accounts"]}" "${LG["$W_MIGRATE|accounts"]}")" "$(tf T_setup_ready_accounts_from "${LG["$W_MIGRATE|title"]}")"
    elif [ "$W_ASK_PW" = 1 ]; then
        v=$T_setup_ready_admin_random
        [ "$IS_SET" = 0 ] || v=$T_setup_ready_admin_first
        [ -z "$W_ADMIN_PW" ] || v=$T_setup_ready_admin_chosen
        wiz_row admin "$T_setup_ready_row_administrator" "$v"
    fi
    wiz_row extras:backups "$T_setup_ready_row_backups" "$([ "$W_BACKUPS" = 1 ] && backup_every || echo "$T_setup_ready_backups_off")"
    wiz_row extras:autoupd "$T_setup_ready_row_updates" "$([ "$W_AUTOUPD" = 1 ] && echo "$T_setup_ready_updates_on" || echo "$T_setup_ready_updates_off")"
    fwk=$(fw_kind)
    [ "$fwk" = none ] || wiz_row extras:firewall "$T_setup_ready_row_firewall" "$([ "$W_FIREWALL" = 1 ] && tf T_setup_ready_firewall_on "$fwk" || tf T_setup_ready_firewall_off "$fwk")" "$([ "$W_FIREWALL" = 1 ] || echo "$T_setup_extras_firewall_hint")"
    wiz_row extras:demo "$T_setup_ready_row_demo" "$([ "$W_DEMO" != 0 ] && tn T_setup_ready_demo_on "$W_DEMO" "$W_DEMO" || echo "$T_setup_ready_demo_off")"
    if airports_here; then
        case $W_AIRPORTS in accept*) v=$T_setup_ready_airports_accepted ;; off) v=$T_setup_ready_airports_off ;; *) v=$T_setup_ready_airports_ask ;; esac
        wiz_row airports "$T_setup_ready_row_airports" "$v"
    fi
    if [ "$IS_SET" = 1 ] && [ -z "$W_MIGRATE" ] && [ "$LG_N" -gt 0 ]; then menu_add old "$T_setup_ready_bring" "$(tf T_setup_ready_bring_hint "${LG["0|title"]}")"; fi
    menu_add quit "$T_setup_ready_quit" "$([ "$IS_SET" = 1 ] && echo "$T_setup_ready_quit_hint_set" || echo "$T_setup_ready_quit_hint_new")"
    ui_menu "$T_setup_ready_title" "$text" go
}

# Name and web address are in the server's database, with the accounts: they take an administrator's sign-in. Asked
# for only when one of them is to change and the password of the first start is not good any more.
wiz_sign_in() {
    local v what='' API_NODE=''
    [ -z "$W_MIGRATE" ] && [ "$IS_ACCOUNTS" = 1 ] && [ "$W_ASK_PW" = 0 ] && [ -z "$W_SIGN_PW" ] || return 0
    site_changes
    [ ${#CH[@]} -gt 0 ] || return 0
    [ -z "${API_TOKEN:-}" ] || [ "${API_RATING:-0}" -lt 12 ] || { W_SIGNED=1; return 0; } # signed in already, in the console
    for v in "${CH[@]}"; do case $v in *IDENT=*) what+=", $(tf T_setup_sign_in_change_name "${v#*=}")" ;; *HOSTNAME=*) what+=", $(tf T_setup_sign_in_change_address "${v#*=}")" ;; *LOCATION=*) what+=", $(tf T_setup_sign_in_change_location "${v#*=}")" ;; esac; done
    menu_reset
    menu_add yes "$T_setup_sign_in_yes"
    menu_add no "$T_setup_sign_in_no" "$T_setup_sign_in_no_hint"
    ui_menu "$T_setup_sign_in_title" "$T_setup_sign_in_hint${what:+ $(tf T_setup_sign_in_to_change "${what#, }")}" yes || return 1
    [ "$REPLY_KEY" = yes ] || return 0
    if health; then
        need_admin "$T_setup_title" || return 1
        W_SIGNED=1
        return 0
    fi
    # it cannot be asked now: this is tried when it runs
    ui_input "$T_setup_sign_in_cid" "$T_setup_sign_in_cid_hint" "1" "" v_cid || return 1
    W_SIGN_CID=$REPLY
    ui_input "$(tf T_setup_sign_in_password "$W_SIGN_CID")" "$T_setup_sign_in_password_hint" "" secret || return 1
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
        own_db_exists && ! went_back && menu_add own "$T_setup_old_keep_own" "$T_setup_old_keep_own_hint"
        for ((n = 0; n < LG_N; n++)); do
            if [ "${LG["$n|src"]}" = none ]; then
                menu_add "none$n" "$(tf T_setup_old_pick_empty "${LG["$n|title"]}")" "$T_setup_old_pick_empty_hint"
            else
                menu_add "$n" "$(tf T_setup_old_pick_move "${LG["$n|title"]}")" "$(wiz_where "$n")"
            fi
        done
        own_db_exists && went_back && menu_add own "$T_setup_old_go_on" "$T_setup_old_go_on_hint"
        own_db_exists || menu_add none "$T_setup_old_fresh" "$T_setup_old_fresh_hint"
        ui_menu "$T_setup_old_pick" "$T_setup_old_pick_hint" "$([ ${#movable[@]} -gt 0 ] || echo none)" || return 1
        k=$REPLY_KEY
    fi
    case $k in
    none?*)
        ui_msg "$T_setup_old_empty" "$T_setup_old_empty_text"
        wiz_pick again
        return
        ;;
    own | none) W_MIGRATE='' ;;
    *)
        busy "$T_setup_old_reading$G_ELL"
        if ! legacy_look "$k"; then
            ui_msg "$T_setup_old_unreadable" "$(tf T_setup_old_unreadable_text "$(tail -n 3 "$RUN_LOG")")" err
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
    [ "${LG["$W_MIGRATE|active"]}" = 1 ] && v="$T_setup_old_move_now_safe "
    menu_add go "$T_setup_old_move_now" "$v$T_setup_old_move_now_hint"
    menu_add change "$T_setup_old_change" "$T_setup_old_change_hint"
    [ -n "${W_MIGRATE_ARG:-}" ] || menu_add old "$T_setup_old_other" "$T_setup_old_other_hint"
    menu_add quit "$T_setup_old_quit" "$T_setup_old_quit_hint"
    ui_menu "$T_setup_old_move" "$(wiz_move_text)" go
}
wiz_look() { # this machine's addresses, how this server is set up, older servers
    local n
    busy "$T_setup_looking$G_ELL"
    W_PUB=$(public_ip) W_LAN=$(primary_ip) W_MIGRATE=''
    setup_read
    legacy_scan
    if [ -n "${W_MIGRATE_ARG:-}" ]; then
        legacy_pick "$W_MIGRATE_ARG" || { ui_msg "$T_setup_old_no_database" "$(tf T_setup_old_no_database_text "$W_MIGRATE_ARG")" err; return 1; }
        n=$REPLY
        legacy_look "$n" || { ui_msg "$T_setup_old_unreadable" "$(tf T_setup_old_unreadable_text "$(tail -n 3 "$RUN_LOG")")" err; return 1; }
        W_MIGRATE=$n
    fi
    wiz_given back
    wiz_defaults "$W_PUB"
}

wiz_asked() { # -> ask: the questions of a new server
    ask=(name addr)
    [ "$W_ASK_PW" = 0 ] || ask+=(admin)
    ask+=(extras)
    if airports_here; then ask+=(airports); fi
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
            wiz_asked
            [ $i -lt 90 ] || i=$((${#ask[@]} - 1))
            [ $i -ge 0 ] || { at=$from; continue; }
            [ $i -lt ${#ask[@]} ] || { at=ready; continue; }
            tf_ T_setup_step_of "$((i + 1))" "${#ask[@]}"; UI_STEP=$R
            if "wiz_${ask[i]}"; then i=$((i + 1)); else i=$((i - 1)); fi
            ;;
        ready)
            if ! wiz_ready; then
                at=ask i=99 # the last one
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
    [ "${UI_ACTIVE:-0}" != 1 ] || busy "$T_setup_failed_starting$G_ELL"
    update_lock 60 || { SETUP_WHY=$T_setup_failed_busy_updating; return 1; }
    setup_steps
    rc=$?
    [ -n "$had" ] || update_unlock
    [ $rc != 0 ] || terrain_soon
    return $rc
}
setup_steps() {
    trap 'exit 130' PIPE # so that the EXIT trap puts things back when nobody reads our output any more
    STOP_NOTE=$T_setup_failed_stopped
    steps_reset
    if [ -n "$W_MIGRATE" ]; then
        step_add "$T_setup_step_try_move" sa_old_try "$W_MIGRATE"
        step_add "$T_setup_step_ports_free" ports_free "$W_MIGRATE"
        step_add "$T_setup_step_stop_old" root_fn legacy_stop "$W_MIGRATE"
        step_add "$T_setup_step_bring_over" sa_old_import "$W_MIGRATE"
    else
        root_fn setup_keep || { SETUP_WHY=$(tf T_setup_failed_no_room "$RUN"); return 1; }
        step_add "$T_setup_step_ports_free" ports_free
        [ -d "$SHARE/staged" ] && step_add "$T_setup_step_new_in_place" root_fn legacy_take_places
        # first, so that the settings can say what is true: without a certificate the website stays on plain http
        [ "$W_HTTPS" = caddy ] && step_add "$(tf T_setup_step_https "$W_DOMAIN")" sa_https
    fi
    step_add "$T_setup_step_settings" sa_settings
    [ "$W_FIREWALL" = 1 ] && [ "$(fw_kind)" != none ] && step_add "$T_setup_step_firewall" sa_firewall
    step_add "$T_setup_step_start" sa_start
    if [ -n "$W_MIGRATE" ]; then
        step_add "$T_setup_step_answers" sa_answers
        step_add "$T_setup_step_retire_old" sa_old_retire
        # last: the old server may have had the ports for it
        [ "$W_HTTPS" = caddy ] && step_add "$(tf T_setup_step_https "$W_DOMAIN")" sa_https
    else
        step_add "$([ "$W_ASK_PW" = 0 ] && echo "$T_setup_step_name_address" || echo "$T_setup_step_name_admin")" sa_server_settings
        [ -d "$SHARE/staged" ] && step_add "$T_setup_step_finish" root_fn legacy_retire
    fi
    if S_QUIET=1 steps_run "$T_setup_step_title" "$(tf T_setup_step_hint "$(bin_version)" "$(hostname)")"; then
        rm -f "$RUN/setup-open"
        STOP_NOTE=''
        W_SIGN_PW=''
        [ "$W_FIREWALL" != 1 ] || QUIET=1 sa_fw_close
        return 0
    fi
    setup_why
    move_failed
    [ "${UI_ACTIVE:-0}" = 1 ] && busy "$T_setup_failed_putting_back$G_ELL"
    QUIET=1 setup_undo # said below, with the rest
    STOP_NOTE=''
    return 1
}
# SETUP_WHY: the step that failed, with the last thing it said
setup_why() {
    local i
    SETUP_WHY=$T_setup_failed_was_stopped
    for ((i = 0; i < ${#S_LABELS[@]}; i++)); do
        [ "${S_STATE[i]}" = fail ] || continue
        if [ -n "${S_SAID:-}" ]; then SETUP_WHY=$(tf T_setup_failed_step_reason "${S_LABELS[i]}" "${S_SAID%.}"); else SETUP_WHY=$(tf T_setup_failed_step "${S_LABELS[i]}"); fi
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
            if cluster_spare_me; then cluster_step_down; svc restart 2>/dev/null; else log "$(tf T_setup_failed_not_restarted "$CLUSTER_WHY")"; late=1; fi
        fi
        if [ -n "$late" ]; then was="$T_setup_failed_settings_back $T_setup_failed_settings_back_late"
        elif wait_healthy 60; then was=$T_setup_failed_runs_as_before; else was=$(tf T_setup_failed_settings_back_broken "$HEALTH"); fi
    else
        svc stop 2>/dev/null
        [ "$(kv_get "$d/state" enabled)" = enabled ] || systemctl disable openfsd >/dev/null 2>&1
        was=$T_setup_failed_not_running
    fi
    log "${was%.}"
    printf '%s\n' "$was" >"$RUN/now"
}
# After Ctrl-C or a lost terminal: what became of the machine (the traps in main)
ins_clean() { [ "${INS_OPEN:-0}" = 0 ] || as_root rm -f "$BIN.new" "$CTL.new"; } # half a program
stop_note() {
    local v
    if [ -n "${STOP_WAS:-}" ]; then # an update was one of the steps: did it get that far?
        v=$(bin_version)
        [ "$v" = "$STOP_WAS" ] || STOP_NOTE=$(tf T_setup_failed_stopped_updated "$STOP_WAS" "$v")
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
    [ $rc = 0 ] || log "$T_setup_said_old_unreadable"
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
        fsd_answers "$a" || { log "$(tf T_setup_said_old_no_answer "$a")"; return 1; }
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
        [ -z "$dns" ] || log "$T_setup_https_waiting"
        caddy_works "$W_DOMAIN" "$([ -n "$dns" ] && echo 40 || echo 5)" && return 0
        case $(own_ip "$dns" && echo own):$dns in
        :) HTTPS_WHY=$(dns_text T_setup_https_why_nowhere T_setup_https_why_nowhere_unknown "$W_DOMAIN") ;;
        own:*) if behind_nat; then HTTPS_WHY=$T_setup_https_why_ports_router; else HTTPS_WHY=$T_setup_https_why_ports; fi ;;
        *)
            if is_private_ip "$W_PUB"; then HTTPS_WHY=$(tf T_setup_https_why_which "$W_DOMAIN" "$dns")
            else HTTPS_WHY=$(tf T_setup_https_why_elsewhere "$W_DOMAIN" "$dns" "$W_PUB" "$W_PUB"); fi
            ;;
        esac
        # what Caddy was told, for the log
        as_root journalctl -u caddy -n 40 --no-pager -o cat 2>/dev/null | jq -rR 'fromjson? | select(.level == "error") | .error // .msg' | tail -n 2
    fi
    printf '%s\n' "$HTTPS_WHY" >"$RUN/https-why"
    log "$(tf T_setup_https_none_yet "$HTTPS_WHY")"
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
    sa_put OPENFSD_V2_LISTEN "$W_V2" :6810 || return 1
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
        log "$(tf T_setup_said_port_6809_used "$PORT_NAME")"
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
    sa_put OPENFSD_AIRPORTS "${W_AIRPORTS:-ask}" ask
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
    if [ -z "$W_MIGRATE" ] && root_fn sa_same && health; then log "$T_setup_said_no_restart"; return 3; fi
    cluster_spare_me || { log "$(tf T_nodecmd_needs_restart "$CLUSTER_WHY")"; return 1; }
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
        [ ${#CH[@]} = 0 ] && [ -z "$W_ADMIN_PW" ] && { log "$T_setup_said_nothing_there"; return 3; }
        for kv in "${CH[@]}"; do
            case $kv in
            FSD_SERVER_IDENT=*) echo "$(tf T_setup_said_not_changed_name "$W_NAME")" ;;
            FSD_SERVER_HOSTNAME=*) echo "$(tf T_setup_said_not_changed_address "$W_HOST")" ;;
            API_SERVER_BASE_URL=*) echo "$T_setup_said_not_changed_url" ;;
            FSD_SERVER_LOCATION=*) echo "$(tf T_setup_said_not_changed_location "$W_LOCATION")" ;;
            esac
        done >"$RUN/site-why"
        [ -z "$W_ADMIN_PW" ] || echo "$T_setup_said_not_changed_password" >>"$RUN/site-why"
        log "$(tf T_setup_said_not_changed "$(paste -sd, "$RUN/site-why")")"
        return 3
    fi
    if [ ${#CH[@]} -gt 0 ]; then
        body=$(for kv in "${CH[@]}"; do jq -cn --arg k "${kv%%=*}" --arg v "${kv#*=}" '{key: $k, value: $v}'; done | jq -cs '{key_value_pairs: .}')
        api POST /api/v1/config/update "$body" || { log "$(tf T_setup_said_name_refused "$(api_err)")"; return 1; }
    fi
    as_root_kv set "$CONF" SERVER_NAME "$W_NAME"
    if [ -n "$W_ADMIN_PW" ] && [ -z "$same" ]; then
        api PATCH /api/v1/user/update "$(P=$W_ADMIN_PW jq -cn '{cid:1,password:env.P}')" || { log "$(tf T_setup_said_password_refused "$(api_err)")"; return 1; }
        first=chosen
    fi
    [ -z "$first" ] || { printf '%s' "$first" >"$RUN/admin_pw" && chmod 600 "$RUN/admin_pw"; }
}

# ---- the end ----

moved_passwords() {
    if [ "${LG["$W_MIGRATE|src"]}" = mysql ]; then # version 0.1; the new server has one password an account
        echo "$(tn T_setup_done_moved_mysql "${LG["$W_MIGRATE|accounts"]}" "${LG["$W_MIGRATE|accounts"]}")"
    else
        echo "$(tn T_setup_done_moved "${LG["$W_MIGRATE|accounts"]}" "${LG["$W_MIGRATE|accounts"]}")"
    fi
}
# The ports that must be open in front of this machine, for people
ports_words() {
    local p out='' w v2 web
    v2=$(env_or OPENFSD_V2_LISTEN :6810) web=$(http_addr)
    for p in $(fw_ports); do
        case $p in
        "${v2##*:}/udp") w=T_setup_done_port_clients ;;
        80/tcp) w=T_setup_done_port_certificate ;;
        443/tcp | "${web##*:}/tcp") w=T_setup_done_port_website ;;
        *) w=T_setup_done_port_old ;;
        esac
        out+=", $(tf "$w" "$([ "${p#*/}" = udp ] && echo UDP || echo TCP)" "${p%/*}")"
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
    [ ! -e "$RUN/https-why" ] || web="http://$(in_url "$W_HOST"):${W_WEB##*:}"
    if ! is_ip "$W_HOST" && [ -z "$(resolve_host "$W_HOST")" ]; then
        nodns=1
        [ "$W_HTTPS" = keep ] || web="http://$(in_url "$W_PUB"):${W_WEB##*:}"
    fi
    link=$(join_link)
    pw=$(cat "$RUN/admin_pw" 2>/dev/null)
    [ -n "$W_MIGRATE" ] && [ -f "$OLDD/parts" ] && old=1
    [ "${IS_SET:-0}" = 1 ] && [ -z "$W_MIGRATE" ] && [ "$W_HOST" != "$WAS_HOST" ] && moved_addr=1
    out "$(tf T_setup_done_runs "$C_OK$G_OK$C_0" "$C_B" "$C_0")"
    if [ -e "$RUN/https-why" ]; then
        out ""
        out "  $(tf T_setup_done_no_https "$C_WARN$G_WARN " "$C_0" "$(cat "$RUN/https-why")")" "    "
        if [ -e "$RUN/https-none" ]; then out "    $(tf T_setup_done_no_https_again "${C_ACC}sudo openfsdctl setup$C_0")" "    "
        else out "    $(tf T_setup_done_no_https_later "${C_ACC}sudo openfsdctl setup$C_0")" "    "; fi
    fi
    if [ -s "$RUN/site-why" ]; then
        out ""
        out "  $(tf T_setup_done_not_changed "$C_WARN$G_WARN " "$C_0" "$(paste -sd, "$RUN/site-why" | sed 's/,/, /g')" "${C_ACC}sudo openfsdctl$C_0")" "    "
    fi
    if [ -e "$RUN/terrain-soon" ]; then
        terrain_pin
        out ""
        out "  $(tf T_terrain_in_background "$T_PACKED")" "  "
    fi
    out ""
    if [ "${IS_SET:-0}" = 1 ] && [ -z "$W_MIGRATE" ] && [ -z "$pw" ]; then
        out "  $(tf T_setup_done_website "$C_ACC$web$C_0")" "    "
        out ""
        if [ -n "$moved_addr" ]; then out "  $T_setup_done_new_link" "  "; else out "  $T_setup_done_link"; fi
    else
        out "  $T_setup_done_next"
        out "  $((n++)). $(tf T_setup_done_sign_in "$C_ACC$web$C_0")" "     "
        if [ -n "$W_MIGRATE" ]; then while IFS= read -r v; do out "     $v" "     "; done < <(moved_passwords)
        elif [ "$pw" = chosen ]; then out "     $T_setup_done_password_chosen"
        elif [ -n "$pw" ]; then
            out "     $(tf T_setup_done_password "$C_B$pw$C_0") "
            out "     $T_setup_done_password_note" "     "
        fi
        if [ -z "$W_MIGRATE" ]; then out "  $((n++)). $(tf T_setup_done_accounts "${C_ACC}sudo openfsdctl$C_0")" "     "; fi
        out "  $((n++)). $(tf T_setup_done_send_link "https://github.com/$REPO/releases")" "     "
    fi
    printf '\n%s\n\n' "$C_B${link:-$T_setup_done_no_link}$C_0"
    if [ -n "$nodns" ]; then
        out "  $(dns_text T_setup_done_no_dns T_setup_done_no_dns_unknown "$C_WARN$G_WARN$C_0" "$W_HOST")" "    "
        out ""
    fi
    if is_private_ip "$W_HOST"; then
        out "  $(tf T_setup_done_private "$C_WARN$G_WARN$C_0" "$W_HOST" "${C_ACC}sudo openfsdctl setup$C_0")" "    "
    elif behind_nat; then
        out "  $(tf T_setup_done_router "$C_WARN$G_WARN$C_0" "$W_PUB" "$W_LAN" "$W_LAN")" "    "
        out "      $(ports_words)" "      "
    else
        out "  $(tf T_setup_done_ports "$(ports_words)")" "  "
    fi
    if [ "$W_LEGACY" = 1 ]; then
        out ""
        v=T_setup_done_old_port_open
        [ -z "$W_MIGRATE" ] || v=T_setup_done_old_port_stays
        out "  $(tf "$v" "$(fsd_port_list)" "$C_WARN" "$C_0")" "  "
        printf '  %s\n' "${C_ACC}sudo openfsdctl set OPENFSD_FSD_LEGACY=127.0.0.1:6809$C_0"
    fi
    if [ -n "$old" ]; then
        out ""
        out "  $T_setup_done_old_server"
        printf '  %s\n' "${C_ACC}sudo openfsdctl legacy-rollback$C_0"
    fi
    if [ -n "$W_MIGRATE" ] && [ "${LG["$W_MIGRATE|src"]}" = mysql ]; then # on one line, to copy
        printf '\n  %s\n\n%s\n' "$(tf T_setup_done_tell "$C_WARN" "$C_0")" "$T_setup_done_tell_message"
    fi
    out ""
    out "  $(tf T_setup_done_manage "${C_ACC}sudo openfsdctl$C_0")"
}

# setup_run [welcome]: the questions and the steps, until they are through or the user gives up. Status 0: done; 1: the
# user quit, nothing was changed; 2: a step failed (SETUP_WHY), and everything is as it was.
setup_run() {
    local at=${1:-} r
    SETUP_WHY=''
    r=$(node_role)
    if [ "$r" = edge ] || [ "$r" = relay ] || is_witness; then
        case $r in edge) r=T_setup_failed_is_edge ;; relay) r=T_setup_failed_is_relay ;; esac
        ! is_witness || r=T_setup_failed_is_witness
        ui_msg "$T_setup_title" "$(tf "$r" "$(fleet_network)") $T_setup_failed_is_member_hint"
        return 1
    fi
    wiz_given keep
    while :; do
        if [ "$at" != again ]; then wizard "$at" || { [ -z "$SETUP_WHY" ] || return 2; return 1; }; fi
        setup_apply && return 0
        [ "${UI_ACTIVE:-0}" = 1 ] || return 2 # a move: what happened is on the terminal
        menu_reset
        menu_add ready "$T_setup_failed_change" "$T_setup_failed_change_hint"
        menu_add again "$T_setup_failed_again" "$T_setup_failed_again_hint"
        menu_add log "$T_setup_failed_log" "$T_setup_failed_log_hint"
        menu_add quit "$T_setup_failed_quit" "$T_setup_failed_quit_hint"
        while :; do
            ui_menu "$T_setup_failed_title" "$SETUP_WHY"$'\n\n'"$(cat "$RUN/now" 2>/dev/null)" "${REPLY_KEY:-}" || return 2
            [ "$REPLY_KEY" = log ] || break
            steps_log "$T_setup_failed_title"
        done
        at=$REPLY_KEY
        [ "$at" != quit ] || return 2
    done
}
setup_failed_text() { # after status 2 of setup_run, on the normal terminal
    printf '%s\n' "$(tf T_setup_failed_line "$C_ERR$G_NO$C_0" "$SETUP_WHY")"
    [ ! -s "$RUN/now" ] || echo "  $(cat "$RUN/now")"
    echo "  $(tf T_setup_failed_details "$RUN_LOG")"
    if [ "$UI_TTY" = 1 ]; then echo "  $(tf T_setup_failed_again_command "${C_ACC}sudo openfsdctl setup$C_0")"
    else echo "  $T_setup_failed_again_options"; fi
}
cmd_setup() { # the interactive setup on an installed server
    ui_start || die "$NEEDS_TERMINAL"
    run_dir
    STOP_NOTE=$T_setup_failed_stopped_nothing
    if ! root_fn legacy_settle >"$RUN/settle" 2>&1; then ui_stop; cat "$RUN/settle"; return 1; fi
    log_start
    setup_run welcome
    case $? in
    0) ui_stop; setup_summary_text ;;
    1) ui_stop; echo "$T_setup_failed_nothing_changed"; is_set_up || echo "$T_setup_failed_not_set_up"; return 1 ;;
    *) ui_stop; setup_failed_text; return 1 ;;
    esac
}
setup_console() { # the same from the console: the summary is printed, to be read and copied, before it goes on
    root_fn legacy_settle >>"${RUN_LOG:-/dev/null}" 2>&1
    setup_run
    case $? in
    0) mapfile -t VIEW_LINES < <(setup_summary_text "$COLS"); ui_print ;;
    2) [ "${UI_ACTIVE:-0}" = 1 ] || { ui_start; ui_msg "$T_setup_failed_title" "$SETUP_WHY $(cat "$RUN/now" 2>/dev/null) $(tf T_setup_failed_details "$RUN_LOG")" err; } ;; # a move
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
    if [ -n "$n" ]; then tf T_join_old_port_used "$ports" "$n" "sudo openfsdctl set OPENFSD_FSD_LEGACY=127.0.0.1:6809"
    else tf T_join_old_port "$ports" "sudo openfsdctl set OPENFSD_FSD_LEGACY=127.0.0.1:6809"; fi
}
old_port_users() { curl -s -m 2 -H @<(printf 'Authorization: Bearer %s\n' "$(env_or OPENFSD_METRICS_TOKEN "")") "$(http_base)/metrics" 2>/dev/null | sed -n 's/^openfsd_fsd_connections \([0-9]*\).*/\1/p'; }

hdr_refresh() { srv_state; H_VERSION=$(bin_version); hdr_set; }
hdr_set() { # from the last srv_state: one word, the sentence is on Home
    local c=$C_OK w=$ST_WORD net me
    if [ -n "${NET_TOP:-}" ]; then HDR_CONTEXT=$(fleet_network) HDR_STATUS=''; return; fi # no server on this machine
    case $ST_KIND in warn) c=$C_WARN ;; err) c=$C_ERR ;; esac
    case $w in running) w=$T_state_word_running ;; "running, "*) w=$T_state_word_attention ;; stopped) w=$T_state_word_stopped ;; "does not start") w=$T_state_word_no_start ;; starting) w=$T_state_word_starting ;; "not installed") w=$T_state_word_not_installed ;; esac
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
    local n t
    R=''
    online_look || return 0
    n=$((ON_ALL - ON_DEMO))
    if [ $n = 0 ]; then R=$T_power_online_none; return 0; fi
    tn_ T_power_online $n $n; t=$R
    if [ "$ON_OLD" -lt $n ]; then t+=" $T_power_back_alone"; fi
    if [ "$ON_OLD" -gt 0 ]; then tn_ T_power_online_old "$ON_OLD" "$ON_OLD"; t+=" $R"; fi
    R=$t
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
        ! declare -F -- "$good" >/dev/null || good=$("$good")
        ui_msg "$title" "$good" ok
        return 0
    fi
    hdr_refresh
    said=${S_SAID:-$T_screen_failed}
    if [ "$ST_KIND" = err ]; then state_text; said+=$'\n\n'"$(tf T_screen_now "$R")"; fi
    while :; do
        menu_reset
        menu_add ok "$T_screen_back"
        menu_add log "$T_screen_show_log"
        ui_menu "$C_ERR$G_NO $(tf T_screen_failed_title "$title")$C_0" "$said" ok || return 1
        [ "$REPLY_KEY" = log ] || return 1
        mapfile -t VIEW_LINES < <(tail -n 300 "$RUN_LOG" | log_hide)
        VIEW_LINES+=("" "$(tf T_screen_log_all "$RUN_LOG")")
        ui_view "$T_screen_log_title" "" "" end
    done
}
scr_apply() { local t=$1; shift; scr_do "$t" "$T_screen_done" "$@"; } # TITLE CMD...

# ---- starting, stopping, signing in ----------------------------------------------

state_text() { # -> R: how the server is, in sentences (from the last srv_state)
    local since=''
    [ -z "$ST_SINCE" ] || since=$(when "$ST_SINCE")
    case $ST_WORD in
    running) if [ -n "$since" ]; then tf_ T_state_running_since "$since"; else R=$T_state_running; fi ;;
    "running, disk nearly full") if [ -n "$since" ]; then tf_ T_state_disk_since "$since" "$ST_WHY"; else tf_ T_state_disk "$ST_WHY"; fi ;;
    "running, with a problem") case $ST_WHY in
        "event loop lag"* | "worker queue"* | "output backlog"*) if [ -n "$since" ]; then tf_ T_state_overloaded_since "$since" "$ST_WHY"; else tf_ T_state_overloaded "$ST_WHY"; fi ;;
        store:*) if [ -n "$since" ]; then tf_ T_state_database_since "$since" "$ST_WHY"; else tf_ T_state_database "$ST_WHY"; fi ;;
        *) if [ -n "$since" ]; then tf_ T_state_problem_since "$since" "$ST_WHY"; else tf_ T_state_problem "$ST_WHY"; fi ;;
        esac ;;
    stopped) if [ -n "$since" ]; then tf_ T_state_stopped_since "$since"; else R=$T_state_stopped; fi ;;
    "does not start") tf_ T_state_no_start "$ST_WHY" ;;
    starting) R="$T_state_starting$G_ELL" ;;
    "not installed") R=$T_state_not_installed ;;
    *) R="${ST_WORD^}${ST_WHY:+: $ST_WHY}." ;;
    esac
}
sh_start() { svc start 2>/dev/null; wait_healthy 120; } # wait_healthy says what is wrong, in the server's words
sh_restart() { cluster_step_down; svc restart 2>/dev/null; wait_healthy 120; }
sh_stop() { cluster_step_down; srv_halt; }
srv_start() { scr_do "$T_power_start" "$T_power_started" sh_start; }
srv_restart() {
    local t
    if ! cluster_spare_me; then
        ui_confirm "$T_power_restart_anyway" "$(tf T_power_restart_not_now "$CLUSTER_WHY")" no "$T_power_restart_button" "$T_power_leave_running" || return 1
    fi
    who_notices; t=$R
    ui_confirm "$T_power_restart_title" "${t:-$T_power_restart_text}" yes "$T_power_restart_button" "$T_screen_cancel" || return 1
    scr_do "$T_power_restart" "$T_power_restarted" sh_restart
}
srv_stop() {
    local t=''
    online_look
    [ "${ON_ALL:-0}" -le "${ON_DEMO:-0}" ] || t="$(tn T_power_stop_online $((ON_ALL - ON_DEMO)) $((ON_ALL - ON_DEMO))) "
    ui_confirm "$T_power_stop_title" "$t$T_power_stop_text" no "$T_power_stop_button" "$T_power_leave_running" || return 1
    scr_do "$T_power_stop" "$T_power_stopped" sh_stop
}

# need_server TITLE: the server answers; if not, the user is told why and can start it. Status 1: it still does not.
need_server() {
    while :; do
        srv_state
        [ "$ST_KIND" = err ] || return 0
        hdr_set
        state_text
        ui_confirm "$1" "$R $T_screen_need_server" yes "$T_power_start" "$T_screen_back" || return 1
        srv_start || return 1
    done
}
v_cid() { case $1 in "" | *[!0-9]* | ??????????*) echo "$T_signin_bad_cid"; return 1 ;; esac; }

# need_api [WHY]: signed in, or asked for it until it works. Status 1: the user went back.
need_api() {
    local cid=${API_CID:-1} err=${1:-}
    [ -n "$API_TOKEN" ] && return 0
    need_server "$T_signin_title" || return 1
    while :; do
        ui_input "$(crumb "$T_signin_title" "$T_signin_cid")" "${err:+$C_WARN$G_WARN$C_0 $err$'\n\n'}$T_signin_about" "$cid" "" v_cid || return 1
        cid=$((10#$REPLY)) err=''
        while ui_input "$(crumb "$T_signin_title" "$(tf T_signin_password "$cid")")" "${err:+$C_ERR$G_NO $err$C_0}" "" secret; do
            [ -n "$REPLY" ] || { err=$T_signin_no_password; continue; }
            busy "$T_signin_busy$G_ELL"
            if ! api_login "$cid" "$REPLY"; then
                err=$(api_err)
                [ "$API_CODE" != 000 ] || need_server "$T_signin_title" || return 1
                continue
            fi
            # the password was right; who is it?
            api_raw POST /api/v1/user/load "{\"cid\":$cid}" &&
                IFS=$'\x1f' read -r API_RATING API_NAME < <(jq -r '.data | [(.network_rating | tostring), ((.first_name // "") + " " + (.last_name // "") | gsub("[[:cntrl:]]"; " ") | sub(" +$"; ""))] | join("\u001f")' <<<"$API_BODY")
            [ "${API_RATING:-12}" -lt 11 ] || return 0
            err="$(tf T_signin_low_rating "$cid" "$(rating_name "$API_RATING")")"
            api_forget
            break
        done
    done
}
need_admin() { # TITLE
    need_api || return 1
    while [ "${API_RATING:-12}" -lt 12 ]; do
        ui_confirm "$1" "$(tf T_signin_admin_only "$API_NAME" "$API_CID" "$(rating_name "$API_RATING")")" yes "$T_signin_other" "$T_screen_back" || return 1
        api_forget
        need_api || return 1
    done
}
item_signout() { menu_add signout "$T_signin_out" "$T_signin_out_help" "$C_D${API_NAME:0:24} (CID $API_CID)$C_0"; }

# On an edge or a relay the accounts and the name are somewhere else
at_core() { # TITLE
    case $(node_role) in edge | relay) ;; *) return 0 ;; esac
    ui_msg "$1" "$(case $(node_role) in relay) echo "$T_screen_at_core_relay" ;; *) echo "$T_screen_at_core_edge" ;; esac)" warn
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
        t="$C_ERR$G_NO $T_clients_no_answer$C_0 $T_clients_before"$'\n' # not "nobody is online"
        hdr_refresh
    fi
    menu_reset
    M_REFRESH=scr_clients_fill M_TICK=5 M_FIT=scr_clients_fit
    [ ${#CL_ROWS[@]} = 0 ] || menu_add bc "$T_clients_message_all"
    wn=$((W - 6 - 12 - 9 - 12 - 10)) # a name gets what the others leave (each column is followed by a space)
    row_ 11 "$T_clients_col_callsign" 8 CID $((wn - 1)) "$T_clients_col_name" 11 "" 0 ""
    menu_sep "   $R"
    for r in "${CL_ROWS[@]}"; do
        IFS=$'\x1f' read -r id cs cid name kind where client <<<"$r"
        n=$((n + 1)); [ "$kind" = controller ] && atc=$((atc + 1))
        kind_ "$kind"; row_ 11 "$cs" 8 "$cid" $((wn - 1)) "$name" 11 "$R" 0 "$where"
        menu_add "c:$id" "$R"
    done
    # the bar is on somebody else now: said until the next key
    [ -z "$CL_WAS" ] || [[ " ${M_KEYS[*]} " == *" $sel_id "* ]] || t+="$C_WARN$(tf T_clients_left "$CL_WAS")$C_0 "
    if [ $n = 0 ]; then t+="$T_clients_none";
    else t+=$(tf T_clients_online "$n" "$(tn T_clients_pilots $((n - atc)) $((n - atc)))" "$(tn T_clients_controllers "$atc" "$atc")"); fi
    M_INTRO="$NOTE$t"
}
kind_() { case $1 in pilot) R=$T_clients_pilot ;; controller) R=$T_clients_controller ;; *) R=$1 ;; esac; } # KIND -> R
scr_clients_fit() { local was=$k; scr_clients_fill; } # (k: the item the bar is on, of ui_menu)
v_text() { [ -n "${1// /}" ] || { echo "$T_clients_message_empty"; return 1; }; [ ${#1} -le 1000 ] || { echo "$T_clients_message_long"; return 1; }; }
scr_clients() {
    local def='' next=''
    need_server "$T_clients_title" || return 0
    while :; do
        busy "$T_clients_busy$G_ELL"
        scr_clients_fill
        NOTE=''
        [[ " ${M_KEYS[*]} " == *" $def "* ]] || def=$next
        ui_menu "$T_clients_title" "" "$def" || return 0
        def=$REPLY_KEY
        case $def in
        bc)
            need_api || continue
            ui_input "$(crumb "$T_clients_title" "$T_clients_message_all")" "$T_clients_message_all_text" "" "" v_text || continue
            if api POST /api/v1/fsdconn/broadcast "$(jq -cn --arg t "$REPLY" '{text:$t}')"; then say_ok "$T_clients_sent_all"; else ui_msg "$T_clients_not_sent" "$(api_err)" err; fi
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
    t=$(crumb "$T_clients_title" "$cs")
    menu_reset
    menu_add msg "$T_clients_message"
    menu_add kick "$T_clients_kick" "$T_clients_kick_help"
    if [ "$client" != "openfsd demo" ]; then
        menu_add suspend "$T_clients_suspend" "$(tf T_clients_suspend_help "$cid")"
        menu_add account "$T_clients_account" "$T_clients_account_help"
    fi
    kind_ "$kind"
    case $client in
    "") tf_ T_clients_who "$name" "$cid" "$R" "$where" ;;
    "openfsd demo") tf_ T_clients_who_demo "$name" "$cid" "$R" "$where" ;;
    *) tf_ T_clients_who_client "$name" "$cid" "$R" "$where" "$client" ;;
    esac
    ui_menu "$t" "$R" msg || return 0
    need_api || return 0
    case $REPLY_KEY in
    msg)
        ui_input "$t" "$(tf T_clients_message_text "$name")" "" "" v_text || return 0
        if api POST /api/v1/fsdconn/message "$(jq -cn --arg i "$id" --arg t "$REPLY" '{id:$i,text:$t}')"; then say_ok "$(tf T_clients_sent "$cs")"; else ui_msg "$T_clients_not_sent" "$(api_err)" err; fi
        ;;
    kick)
        ui_input "$t" "$(tf T_clients_kick_text "$name" "$cid")" "$T_clients_kick_reason" || return 0
        if api POST /api/v1/fsdconn/kickuser "$(jq -cn --arg i "$id" --arg r "$REPLY" '{id:$i,reason:$r}')"; then say_ok "$(tf T_clients_kicked "$cs")"; else ui_msg "$T_clients_not_kicked" "$(api_err)" err; fi
        ;;
    suspend) user_suspend "$cid" "$name" ;;
    account) scr_user "$cid" ;;
    esac
}

# ---- users -----------------------------------------------------------------------

RATINGS=(-1 0 1 2 3 4 5 6 7 8 9 10 11 12)
rating_() { # NUMBER -> R
    case $1 in
    -1) R=$T_ratings_inactive ;; 0) R=$T_ratings_suspended ;; 1) R=$T_ratings_observer ;;
    2) R=$T_ratings_student1 ;; 3) R=$T_ratings_student2 ;; 4) R=$T_ratings_student3 ;;
    5) R=$T_ratings_controller1 ;; 6) R=$T_ratings_controller2 ;; 7) R=$T_ratings_controller3 ;;
    8) R=$T_ratings_instructor1 ;; 9) R=$T_ratings_instructor2 ;; 10) R=$T_ratings_instructor3 ;;
    11) R=$T_ratings_supervisor ;; 12) R=$T_ratings_administrator ;;
    *) R=$1 ;;
    esac
}
rating_name() { rating_ "$1"; printf '%s' "$R"; }
pick_rating() { # TITLE DEFAULT [MORE] -> REPLY: up to one's own
    local r t
    menu_reset
    for r in "${RATINGS[@]}"; do
        case $r in
        -1) t=$T_ratings_inactive_help ;;
        0) t=$T_ratings_suspended_help ;;
        1) t=$T_ratings_observer_help ;;
        11) t=$T_ratings_supervisor_help ;;
        12) t=$T_ratings_administrator_help ;;
        *) t='' ;;
        esac
        [ "$r" -gt "${API_RATING:-12}" ] || { rating_ "$r"; menu_add "$r" "$R" "$t"; }
    done
    ui_menu "$1" "$T_ratings_about${3:+ $3}" "$2" || return 1
    REPLY=$REPLY_KEY
}

v_long() { [ "$(bytes "$1")" -le "$2" ] || { tf T_users_too_long "$2"; return 1; }; } # TEXT BYTES
v_name_opt() { v_long "$1" 63; }
v_person() { [ -n "${1// /}" ] || { echo "$T_users_name_missing"; return 1; }; v_name_opt "$1"; }
v_email() { case $1 in "") ;; *" "* | *@*@*) echo "$T_users_email_wrong"; return 1 ;; ?*@?*) v_long "$1" 127 || return 1 ;; *) echo "$T_users_email_wrong"; return 1 ;; esac; }
v_pilot() { [[ $1 =~ ^[0-9]{1,3}$ ]] && [ $((10#$1)) -le 255 ] || { echo "$T_users_pilot_wrong"; return 1; }; }

scr_users() {
    local q='' page=1 total def=search c f l r e wn t
    at_core "$T_users_title" || return 0
    need_api || return 0
    while :; do
        busy "$T_users_busy$G_ELL"
        api GET "/api/v1/users?page=$page&query=$(jq -rn --arg q "$q" '$q|@uri')" || { ui_msg "$T_users_title" "$(api_err)" err; return 0; }
        total=$(jq -r '.data.total // 0' <<<"$API_BODY")
        [ "$page" = 1 ] || [ $(((page - 1) * 50)) -lt "$total" ] || { page=$((page - 1)); continue; } # the last one on a page was deleted
        menu_reset
        menu_add search "$T_users_find$G_ELL" "$T_users_find_help"
        [ -z "$q" ] || menu_add all "$T_users_show_all"
        menu_add new "+ $T_users_create"
        item_signout
        [ "$page" = 1 ] || menu_add prev "$T_users_previous"
        wn=$((W - 6 - 9 - 14 - 1)); [ "$W" -lt 90 ] || wn=$((wn - 32))
        row_ 8 CID $wn "$T_users_col_name" 13 "$T_users_col_rating" 0 "$([ "$W" -lt 90 ] || echo "$T_users_col_email")"
        M_FIT="return" # the columns are made for this width
        [ "$total" = 0 ] || menu_sep "   $R"
        while IFS=$'\x1f' read -r c f l r e; do # \x1f, not a tab: read makes one of several empty fields
            t="$f $l"; [ -n "${t// /}" ] || t="$C_D$T_users_no_name$C_0"
            rating_ "$r"; [ "$r" -gt 0 ] || R="$C_WARN$R$C_0"
            row_ 8 "$c" $wn "$t" 13 "$R" 0 "$([ "$W" -lt 90 ] || printf %s "$e")"
            menu_add "u$c" "$R"
        done < <(jq -r '.data.users[] | [.cid, .first_name // "", .last_name // "", .network_rating, .email // ""] | map(tostring | gsub("[[:cntrl:]]"; " ")) | join("\u001f")' <<<"$API_BODY")
        [ $((page * 50)) -ge "$total" ] || menu_add next "$T_users_next"
        if [ "$total" = 0 ]; then t="$(tf T_users_no_match "$q")"
        elif [ "$total" = 1 ]; then t=$([ -n "$q" ] && tf T_users_one_query "$q" || echo "$T_users_one")
        elif [ "$total" -le 50 ]; then t=$([ -n "$q" ] && tn T_users_count_query "$total" "$total" "$q" || tn T_users_count "$total" "$total")
        else
            c=$(((page - 1) * 50 + 1)) l=$((page * 50 < total ? page * 50 : total))
            t=$([ -n "$q" ] && tn T_users_count_query_page "$total" "$total" "$q" $c $l || tn T_users_count_page "$total" "$total" $c $l)
        fi
        t=$NOTE$t NOTE=''
        ui_menu "$T_users_title" "$t" "$def" || return 0
        def=$REPLY_KEY
        case $def in
        new) scr_user_create ;;
        search) ui_input "$(crumb "$T_users_title" "$T_users_find")" "$T_users_find_text" "$q" && { q=$REPLY; page=1; } ;;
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
    ui_msg "$1" "$(tf T_users_login "$3")"$'\n\n'"$(tf T_users_login_cid "$2")"$'\n'"$(tf T_users_login_password "$4")${w:+$'\n'$(tf T_users_login_website "$w")}${l:+$'\n'$(tf T_users_login_join "$l")}" ok keep
}
scr_user_create() {
    local f='' l='' e='' r=1 p='' pw err='' def=first cid
    while :; do # a form: what was typed stays until it is created or left
        menu_reset
        row_ 14 "$T_users_first_name" 0 "$f"; menu_add first "$R"
        row_ 14 "$T_users_last_name" 0 "$l"; menu_add last "$R"
        row_ 14 "$T_users_email" 0 "${e:-$C_D$T_users_nothing$C_0}"; menu_add email "$R" "$T_users_email_help"
        rating_ "$r"; row_ 14 "$T_users_rating" 0 "$R"; menu_add rating "$R"
        row_ 14 "$T_users_password" 0 "$([ -n "$p" ] && echo "$T_users_password_chosen" || echo "$C_D$T_users_password_random$C_0")"; menu_add pw "$R"
        menu_add create "$T_users_create_button"
        ui_menu "$(crumb "$T_users_title" "$T_users_create")" "${err:+$C_ERR$G_NO $err$C_0$'\n'}$T_users_create_text" "$def" || {
            [ -z "$f$l$e$p" ] && return
            ui_confirm "$T_users_create_leave" "$T_users_create_leave_text" no "$T_users_create_leave_yes" "$T_users_create_leave_no" && return
            continue
        }
        def=$REPLY_KEY err=''
        case $def in
        first) ui_input "$T_users_first_name" "" "$f" "" v_person && { f=$REPLY; def=last; } ;;
        last) ui_input "$T_users_last_name" "" "$l" "" v_name_opt && { l=$REPLY; def=create; } ;;
        email) ui_input "$T_users_email" "$T_users_email_text" "$e" "" v_email && { e=$REPLY; def=create; } ;;
        rating) pick_rating "$T_users_rating" "$r" && { r=$REPLY; def=create; } ;;
        pw) ui_input "$T_users_password" "$T_users_password_text" "" secret v_pw_opt && { p=$REPLY; def=create; } ;;
        create)
            [ -n "${f// /}" ] || { err=$T_users_first_name_missing; def=first; continue; }
            pw=${p:-$(rand_pw)}
            if ! api POST /api/v1/user/create "$(P=$pw jq -cn --arg f "$f" --arg l "$l" --arg e "$e" --argjson r "$r" '{first_name:$f,last_name:$l,email:$e,network_rating:$r,password:env.P}')"; then err=$(api_err); continue; fi
            cid=$(jq -r '.data.cid' <<<"$API_BODY")
            show_login "$T_users_created" "$cid" "$f${l:+ $l}" "$pw"
            say_ok "$(tf T_users_created_note "$f${l:+ $l}" "$cid")"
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
        ui_msg "$T_users_own_title" "$(tf T_users_own_admin "$2")"$'\n\n'"$(tf T_users_own_admin_help "$T_ratings_administrator")" warn
    else ui_msg "$T_users_own_title" "$(tf T_users_own "$2")" warn; fi
    return 1
}
user_lower() { # CID NAME OLD NEW DONE [MORE]: a rating of 0 or -1 locks them out, and the old one is kept for later
    local kept=''
    user_patch "$1" network_rating "$4" || { ui_msg "$T_screen_not_changed" "$(api_err)" err; return 1; }
    if [ "$4" -lt 1 ] && [ "$3" -ge 1 ]; then
        if rating_keep "$1" "$3"; then kept=" $(tf T_users_rating_kept "$(rating_name "$3")")"; else kept=" $(tf T_users_rating_lost "$(rating_name "$3")")"; fi
    fi
    say_ok "$5$kept${6:+ $6}"
}
user_suspend() { # CID NAME
    not_me "$1" "$2" || return 1
    user_get "$1" || { ui_msg "$T_users_not_suspended" "$(api_err)" err; return 1; }
    [ "$A_RATING" -ge 1 ] || { ui_msg "$2" "$(tf T_users_locked_already "$(rating_name "$A_RATING")")" ok; return 1; }
    ui_confirm "$(tf T_users_suspend_title "$2" "$1")" "$(tf T_users_suspend_text "$(rating_name "$A_RATING")")" no "$T_users_suspend" "$T_screen_cancel" || return 1
    user_lower "$1" "$2" "$A_RATING" 0 "$(tf T_users_suspended "$2")" "$(tf T_users_suspended_help "$1")"
}
scr_user() { # CID
    local cid=$1 def=first t p me=0 v above
    [ "$cid" = "$API_CID" ] && me=1
    while :; do
        user_get "$cid" || { [ "$API_CODE" != 404 ] || API_BODY='{"err":"x"}'; ui_msg "$(crumb "$T_users_title" "CID $cid")" "$([ "$API_CODE" = 404 ] && tf T_users_no_account "$cid" || api_err)" err; return; }
        t=$(crumb "$T_users_title" "$A_NAME")
        menu_reset
        row_ 14 "$T_users_first_name" 0 "$A_FIRST"; menu_add first "$R"
        row_ 14 "$T_users_last_name" 0 "${A_LAST:-$C_D$T_users_nothing$C_0}"; menu_add last "$R"
        row_ 14 "$T_users_email" 0 "${A_EMAIL:-$C_D$T_users_nothing$C_0}"; menu_add email "$R"
        rating_ "$A_RATING"
        if [ "$A_RATING" -lt 1 ]; then v=$R; R="$C_WARN$v$C_0 $(if rating_kept "$cid"; then tf T_users_locked_was "$(rating_name "$KEPT")"; else echo "$T_users_locked"; fi)"; fi
        row_ 14 "$T_users_rating" 0 "$R"; menu_add rating "$R"
        row_ 14 "$T_users_pilot_rating" 0 "$A_PILOT"; menu_add pilot "$R"
        # a supervisor changes only accounts below their own
        above=0; [ $me = 1 ] || [ "$API_RATING" -ge 12 ] || [ "$A_RATING" -lt "$API_RATING" ] || above=1
        [ $above = 1 ] || menu_add password "$T_users_password_new" "$T_users_password_new_help"
        if [ $above = 1 ]; then :
        elif [ "$A_RATING" -lt 1 ]; then menu_add lift "$([ "$A_RATING" = 0 ] && echo "$T_users_lift" || echo "$T_users_lift_inactive")" "$T_users_lift_help"
        elif [ $me = 0 ]; then menu_add suspend "$T_users_suspend" "$T_users_suspend_help"; fi
        [ $((me + above)) -gt 0 ] || menu_add delete "$T_users_delete"
        v=$([ $me = 1 ] && tf T_users_yours "$cid" || echo "CID $cid.")
        [ -z "$A_CREATED" ] || v+=" $(tf T_users_dates "$(when "$(epoch "$A_CREATED")")" "$(when "$(epoch "$A_CHANGED")")")"
        [ $above = 0 ] || v+=" $T_users_above"
        v=$NOTE$v NOTE=''
        ui_menu "$t" "$v" "$def" || return
        def=$REPLY_KEY
        [ $above = 0 ] || continue
        case $def in
        first) ui_input "$(crumb "$t" "$T_users_first_name")" "" "$A_FIRST" "" v_person && user_field "$cid" first_name "$A_FIRST" "$(tf T_users_first_name_now "$REPLY")" ;;
        last) ui_input "$(crumb "$t" "$T_users_last_name")" "" "$A_LAST" "" v_name_opt && user_field "$cid" last_name "$A_LAST" "$([ -n "$REPLY" ] && tf T_users_last_name_now "$REPLY" || echo "$T_users_last_name_gone")" ;;
        email) ui_input "$(crumb "$t" "$T_users_email")" "" "$A_EMAIL" "" v_email && user_field "$cid" email "$A_EMAIL" "$([ -n "$REPLY" ] && tf T_users_email_now "$REPLY" || echo "$T_users_email_gone")" ;;
        pilot) ui_input "$(crumb "$t" "$T_users_pilot_rating")" "$T_users_pilot_text" "$A_PILOT" "" v_pilot && REPLY=$((10#$REPLY)) && user_field "$cid" pilot_rating "$A_PILOT" "$(tf T_users_pilot_now "$REPLY")" ;;
        rating | lift)
            not_me "$cid" "$A_NAME" || { def=rating; continue; }
            v=''
            if [ "$A_RATING" -lt 1 ]; then
                if rating_kept "$cid"; then v="$(tf T_users_rating_until "$(when "$KEPT_AT")" "$(rating_name "$KEPT")")"; else v=$T_users_rating_unknown; KEPT=1; fi
                [ "$KEPT" -le "${API_RATING:-12}" ] || KEPT=1
            fi
            pick_rating "$(crumb "$t" "$T_users_rating")" "$([ "$def" = lift ] && echo "$KEPT" || echo "$A_RATING")" "$v" || continue
            def=rating
            [ "$REPLY" != "$A_RATING" ] || continue
            if [ "$REPLY" -lt "$A_RATING" ]; then
                v=$REPLY
                ui_confirm "$(tf T_users_lower_title "$A_NAME" "$(rating_name "$v")")" "$(tf T_users_lower_text "$(rating_name "$A_RATING")")" no "$(tf T_users_lower_button "$(rating_name "$v")")" "$T_screen_cancel" || continue
                user_lower "$cid" "$A_NAME" "$A_RATING" "$v" "$(tf T_users_rating_now "$A_NAME" "$(rating_name "$v")")"
            else user_field "$cid" network_rating "$A_RATING" "$(tf T_users_rating_now "$A_NAME" "$(rating_name "$REPLY")")"; fi
            ;;
        password)
            ui_input "$(crumb "$t" "$T_users_password_title")" "$T_users_password_text" "" secret v_pw_opt || continue
            v=$REPLY p=${REPLY:-$(rand_pw)}
            if ! user_patch "$cid" password "$(json_str "$p")"; then ui_msg "$T_screen_not_changed" "$(api_err)" err; continue; fi
            [ $me = 0 ] || api_login "$cid" "$p" || api_forget # the change signed us out as well
            if [ $me = 1 ] && [ -n "$v" ]; then say_ok "$T_users_password_yours"; else show_login "$(tf T_users_password_for "$A_NAME")" "$cid" "$A_NAME" "$p"; fi
            ;;
        suspend) user_suspend "$cid" "$A_NAME"; def=lift ;;
        delete)
            not_me "$cid" "$A_NAME" || continue
            ui_confirm "$(tf T_users_delete_title "$A_NAME" "$cid")" "$T_users_delete_text" no "$T_users_delete_button" "$T_users_delete_keep" || continue
            if api DELETE "/api/v1/user/$cid"; then say_ok "$(tf T_users_deleted "$A_NAME" "$cid")"; return; else ui_msg "$T_users_not_deleted" "$(api_err)" err; fi
            ;;
        esac
    done
}
user_field() { # CID FIELD OLD DONE: saves REPLY, when it is something new
    local v
    [ "$REPLY" != "$3" ] || return 0
    case $2 in *_rating) v=$REPLY ;; *) v=$(jq -cn --arg v "$REPLY" '$v') ;; esac
    if user_patch "$1" "$2" "$v"; then say_ok "$4"; else ui_msg "$T_screen_not_saved" "$(api_err)" err; fi
}

# ---- name and welcome message (stored in the database) ----------------------------

declare -A SITE=()
site_label() {
    case $1 in
    FSD_SERVER_IDENT) echo "$T_site_name" ;;
    WELCOME_MESSAGE) echo "$T_site_welcome" ;;
    FSD_SERVER_LOCATION) echo "$T_site_location" ;;
    API_SERVER_BASE_URL) echo "$T_site_url" ;;
    FSD_SERVER_HOSTNAME) echo "$T_site_host" ;;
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
    FSD_SERVER_IDENT) max=63; [ -n "${1// /}" ] || { echo "$T_site_name_missing"; return 1; } ;;
    FSD_SERVER_HOSTNAME) case $1 in *[[:space:]/]*) echo "$T_site_host_wrong"; return 1 ;; esac ;;
    API_SERVER_BASE_URL)
        [ -z "$1" ] || [[ $1 =~ ^https?://[A-Za-z0-9.:@%~_-]|^https?://\[ ]] && [[ ! $1 =~ [^]A-Za-z0-9.:@%~_/[-] ]] || { echo "$T_site_url_wrong"; return 1; }
        return 0
        ;;
    esac
    case $1 in *:*) echo "$T_site_colon"; return 1 ;; esac
    [ "$(bytes "$1")" -le $max ] || { tf T_site_too_long "$max"; return 1; }
}
one_line() { # TEXT [lines] -> R: its first line, and how many there are
    local n=${1//[!$'\n']/}
    if [ "${2:-}" = lines ]; then tn_ T_site_more_lines ${#n} ${#n}; else tf_ T_site_more ${#n}; fi
    n=${n:+ $C_D$R$C_0}
    R=${1%%$'\n'*}$n
}
scr_site() {
    local k def=FSD_SERVER_IDENT t help typed title=$T_site_title
    at_core "$title" || return 0
    need_admin "$title" || return 0
    while :; do
        site_load || { ui_msg "$title" "$(api_err)" err; return; }
        menu_reset
        for k in FSD_SERVER_IDENT WELCOME_MESSAGE FSD_SERVER_LOCATION API_SERVER_BASE_URL FSD_SERVER_HOSTNAME; do
            one_line "${SITE[$k]:-}" "$([ $k != WELCOME_MESSAGE ] || echo lines)"
            case $k in
            FSD_SERVER_IDENT) help=$T_site_name_about ;;
            WELCOME_MESSAGE) help=$T_site_welcome_about ;;
            FSD_SERVER_LOCATION) help=$T_site_location_about ;;
            API_SERVER_BASE_URL) help=$T_site_url_help ;;
            FSD_SERVER_HOSTNAME) help=$T_site_host_about ;;
            esac
            row_ 25 "$(site_label "$k")" 0 "${R:-$C_D$T_site_empty$C_0}"
            menu_add "$k" "$R" "$help"
        done
        as_root test -s "$(SITE_HISTORY)" && menu_add history "$T_site_history" "$T_site_history_about"
        item_signout
        t=$NOTE$T_site_about NOTE=''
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
                if site_save "$def" "$typed"; then
                    if [ -n "$typed" ]; then tf_ T_site_now "$(site_label "$def")" "$typed"; else tf_ T_site_now_empty "$(site_label "$def")"; fi
                    say_ok "$R"
                    break
                fi
                ui_msg "$T_screen_not_saved" "$(api_err)" err # and again, with what was typed
            done
            ;;
        esac
    done
}
site_help() {
    case $1 in
    FSD_SERVER_IDENT) echo "$T_site_name_help" ;;
    FSD_SERVER_LOCATION) echo "$T_site_location_help" ;;
    API_SERVER_BASE_URL) echo "$T_site_url_help" ;;
    *) echo "$T_site_host_help" ;;
    esac
}
v_welcome() { [ "$(bytes "$1")" -le 500 ] || { echo "$T_site_line_long"; return 1; }; }
scr_welcome() { # line by line; the server sends each as a message of its own, and no empty ones
    local -a L=() R0=()
    local t i def=add dirty=0 v title
    title=$(crumb "$T_site_title" "$T_site_welcome")
    mapfile -t R0 <<<"${SITE[WELCOME_MESSAGE]:-}"
    for t in "${R0[@]}"; do [ -z "${t//[[:space:]]/}" ] || L+=("$t"); done
    while :; do
        menu_reset
        for i in "${!L[@]}"; do menu_add "l$i" "${L[i]}"; done
        menu_add add "+ $T_site_line_add"
        [ $dirty = 0 ] || menu_add save "$T_site_save"
        t=$T_site_welcome_text
        [ ${#L[@]} -gt 0 ] || t=$T_site_welcome_none
        [ $dirty = 0 ] || t+=" ${C_WARN}$T_site_unsaved$C_0"
        if ! ui_menu "$title" "$t" "$def"; then
            [ $dirty = 1 ] || return 0
            menu_reset; menu_add save "$T_site_save"; menu_add drop "$T_site_drop"; menu_add on "$T_site_go_on"
            ui_menu "$title" "$T_site_unsaved_text" save || continue
            case $REPLY_KEY in drop) return 0 ;; on) continue ;; esac
        fi
        def=$REPLY_KEY
        case $def in
        add) ui_input "$(crumb "$title" "$T_site_line_new")" "" "" "" v_welcome && [ -n "${REPLY// /}" ] && { L+=("$REPLY"); dirty=1; } ;;
        l*)
            i=${def#l}
            menu_reset
            menu_add edit "$T_site_line_edit"
            menu_add above "$T_site_line_above"
            menu_add del "$T_site_line_remove"
            ui_menu "$(crumb "$title" "$(tf T_site_line "$((i + 1))")")" "${L[i]}" || continue
            case $REPLY_KEY in
            edit) ui_input "$(crumb "$title" "$(tf T_site_line "$((i + 1))")")" "" "${L[i]}" "" v_welcome && [ "$REPLY" != "${L[i]}" ] && { dirty=1; if [ -n "${REPLY// /}" ]; then L[i]=$REPLY; else L=("${L[@]:0:i}" "${L[@]:i+1}"); fi; } ;;
            above) ui_input "$(crumb "$title" "$T_site_line_new")" "$(tf T_site_line_above_text "${L[i]}")" "" "" v_welcome && [ -n "${REPLY// /}" ] && { L=("${L[@]:0:i}" "$REPLY" "${L[@]:i}"); dirty=1; } ;;
            del) L=("${L[@]:0:i}" "${L[@]:i+1}"); dirty=1 ;;
            esac
            [ -n "${L[i]+x}" ] || def=add
            ;;
        save)
            v=$(printf '%s\n' "${L[@]}")
            if [ "$(bytes "$v")" -gt 2000 ]; then ui_msg "$T_screen_not_saved" "$(tf T_site_welcome_long "$(bytes "$v")")" err; continue; fi
            if site_save WELCOME_MESSAGE "$v"; then say_ok "$(tn T_site_welcome_saved ${#L[@]} ${#L[@]})"; return 0; fi
            ui_msg "$T_screen_not_saved" "$(api_err)" err
            ;;
        esac
    done
}
scr_site_history() {
    local -a T=() WHAT=() FROM=() TO=()
    local t k o v i title
    title=$(crumb "$T_site_title" "$T_site_changes")
    while IFS=$'\x1f' read -r -d $'\x1e' t k o v; do T+=("$t") WHAT+=("$k") FROM+=("$o") TO+=("$v"); done < <(as_root cat "$(SITE_HISTORY)" | jq -rj '"\(.at)\u001f\(.key)\u001f\(.old)\u001f\(.new)\u001e"' 2>/dev/null)
    menu_reset
    for ((i = ${#T[@]} - 1; i >= 0; i--)); do
        one_line "${TO[i]}"; v=${R:-$T_site_empty}; one_line "${FROM[i]}"
        row_ 14 "$(when "${T[i]}")" 0 "$(tf T_site_change "$(site_label "${WHAT[i]}")" "${R:-$T_site_empty}" "$v")"
        menu_add "$i" "$R"
    done
    ui_menu "$title" "$T_site_changes_text" || return 0
    i=$REPLY_KEY
    ui_confirm "$T_site_restore_title" "$(site_label "${WHAT[i]}"):"$'\n\n'"${FROM[i]:-($T_site_empty)}" yes "$T_site_restore_button" "$T_screen_cancel" || return 0
    if site_save "${WHAT[i]}" "${FROM[i]}"; then say_ok "$(tf T_site_restored "$(site_label "${WHAT[i]}")" "$(when "${T[i]}")")"; else ui_msg "$T_screen_not_changed" "$(api_err)" err; fi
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
    if [ "$3" = 0 ] || [ -z "$2" ]; then if [ -n "${CAT_D[$1]:-}" ]; then tf_ T_settings_default "${CAT_D[$1]}"; else R=$T_settings_not_set; fi; return; fi
    if [ "${CAT_T[$1]:-}" = secret ]; then R=$T_screen_hidden; else hide_ "$2"; fi
    case ${CAT_T[$1]:-}:$R in 01:1 | onoff:on) R=$T_settings_on ;; 01:0 | onoff:off) R=$T_settings_off ;; esac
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

CAT_GROUPS=(Network Voice Limits Backups Health Performance Storage Cluster -)
cat_group_() { # GROUP -> R: its name, CAT_ABOUT: what it is about
    case $1 in
    Network) R=$T_settings_group_network CAT_ABOUT=$T_settings_group_network_help ;;
    Voice) R=$T_settings_group_voice CAT_ABOUT=$T_settings_group_voice_help ;;
    Limits) R=$T_settings_group_limits CAT_ABOUT=$T_settings_group_limits_help ;;
    Backups) R=$T_settings_group_backups CAT_ABOUT=$T_settings_group_backups_help ;;
    Health) R=$T_settings_group_health CAT_ABOUT=$T_settings_group_health_help ;;
    Performance) R=$T_settings_group_performance CAT_ABOUT=$T_settings_group_performance_help ;;
    Storage) R=$T_settings_group_storage CAT_ABOUT=$T_settings_group_storage_help ;;
    Cluster) R=$T_settings_group_cluster CAT_ABOUT=$T_settings_group_cluster_help ;;
    -) R=$T_settings_group_other CAT_ABOUT=$T_settings_group_other_help ;;
    *) R=$1 CAT_ABOUT='' ;;
    esac
}
scr_config() {
    local g l n k def=Network title=$T_settings_title _
    local -A NOW=()
    cat_load
    while :; do
        NOW=()
        while IFS=$'\x1f' read -r _ k l; do NOW[$k]=$l; done < <(env_all "$ENVF")
        menu_reset
        for g in "${CAT_GROUPS[@]}"; do
            n=0
            for k in "${CAT_KEYS[@]}"; do [ "${CAT_G[$k]}" != "$g" ] || [ -z "${NOW[$k]:-}" ] || [ "${NOW[$k]}" = "${CAT_D[$k]}" ] || n=$((n + 1)); done
            case $g in
            -) [ $n -gt 0 ] || continue ;;
            Cluster) in_cluster || [ $n -gt 0 ] || continue ;;
            esac
            if [ $n = 0 ]; then n=''; else tn_ T_settings_changed $n $n; n="$C_D$R$C_0"; fi
            cat_group_ "$g"
            menu_add "$g" "$R" "$CAT_ABOUT" "$n"
        done
        menu_add history "$T_settings_history" "$T_settings_history_help"
        ui_menu "$title" "$NOTE$T_settings_about" "$def" || return
        NOTE='' def=$REPLY_KEY
        if [ "$def" = history ]; then scr_config_history; else scr_config_group "$def"; fi
    done
}
scr_config_group() { # GROUP
    local g=$1 k l lw=0 def='' name set _
    local -A NOW=()
    cat_load
    cat_group_ "$g"; name=$R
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
        ui_menu "$(crumb "$T_settings_title" "$name")" "$l" "$def" || return
        def=$REPLY_KEY
        if [ "$g" = - ]; then ui_msg "${CAT_L[$def]}" "$(tf T_settings_not_here "${def#OPENFSD_}")" warn; continue; fi
        scr_config_edit "$def"
    done
}
# cfg_ask TITLE KEY CURRENT IS-SET SAY: another value for a setting -> NEW. Status 1: it stays as it is. IS-SET 2: it is not
# the same on every server, so every answer is a change.
cfg_ask() {
    local title=$1 k=$2 cur=$3 set=$4 say=$5 t=${CAT_T[$2]} def=${CAT_D[$2]} o
    local -a opts=()
    CFG_KEY=$k
    if [ "$k" = OPENFSD_AIRPORTS ]; then
        cur=${cur:-$def}
        airports_ask "$title" "$cur" "$say" || return 1
        NEW=$REPLY
        [ "$NEW" != "$cur" ] || [ "$set" = 2 ]
        return
    fi
    case $t in
    onoff | 01 | enum:*)
        menu_reset
        case $t in onoff) opts=(on off) ;; 01) opts=(1 0) ;; *) IFS=, read -ra opts <<<"${t#enum:}" ;; esac
        for o in "${opts[@]}"; do set_ "$k" "$o" 1; menu_add "$o" "$R" "" "$C_D$([ "$o" != "$def" ] || echo "$T_settings_default_mark")$C_0"; done
        [ $set = 1 ] && [ -n "$cur" ] || cur=$def
        ui_menu "$title" "${CAT_H[$k]}$say" "$cur" || return 1
        NEW=$REPLY_KEY
        [ "$NEW" != "$cur" ] || [ "$set" = 2 ] || return 1
        ;;
    *)
        ui_input "$title" "${CAT_H[$k]}"$'\n'"$([ -n "$def" ] && tf T_settings_default_is "$def" || echo "$T_settings_default_none")$say" "$cur" "$([ "$t" = secret ] && echo secret)" v_cfg || return 1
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
    title=$(crumb "$T_settings_title" "${CAT_L[$k]}")
    cur=$(env_get "$k") || set=0
    say=" $T_settings_enter"
    if online_look && [ "$ON_ALL" -gt "$ON_DEMO" ]; then say=" $(tn T_settings_enter_online $((ON_ALL - ON_DEMO)) $((ON_ALL - ON_DEMO)))"; fi
    cfg_ask "$title" "$k" "$cur" $set "$say" || return
    new=$NEW
    set_ "$k" "$new" 1
    say="$(tf T_settings_now "${CAT_L[$k]}" "$R")"
    [ "$t" != secret ] || [ -z "$new" ] || say="$(tf T_settings_now_secret "${CAT_L[$k]}")"
    case $k in OPENFSD_V2_LISTEN | OPENFSD_HTTP_ADDR) say+=" $T_settings_now_port" ;;
    OPENFSD_V2_PUBLIC_HOST) say+=" $T_settings_now_address" ;; esac
    local -a how=(cmd_set "$k=$new")
    [ -n "$new" ] || how=(cmd_unset "$k")
    case $k in OPENFSD_VOICE | OPENFSD_TERRAIN) SAY=$say say=terrain_said how=(terrain_with "${how[@]}") ;; esac
    scr_do "$(tf T_settings_change "${CAT_L[$k]}")" "$say" "${how[@]}"
}
# the validator for the setting being edited (CFG_KEY)
v_cfg() { local w; w=$(validate "$CFG_KEY" "$1") || { tf T_settings_expected "$w"; return 1; }; }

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
    if [ "$o" = "$R" ]; then tf_ T_changes_hidden "${CAT_L[$1]:-$1}" "$R"; else tf_ T_changes_change "${CAT_L[$1]:-$1}" "$o" "$R"; fi
}
scr_config_history() {
    local c n t def='' title k v later
    local -a pairs keys
    title=$(crumb "$T_settings_title" "$T_changes_title")
    cat_load
    while :; do
        busy "$T_changes_busy$G_ELL"
        hist_load
        [ ${#HI_N[@]} -gt 0 ] || { ui_msg "$title" "$T_changes_none"; return; }
        menu_reset
        for c in "${!HI_N[@]}"; do
            hist_words "${HI_K[$c.0]}" "${HI_OLD[$c.0]}" "${HI_NEW[$c.0]}"
            [ "${HI_N[c]}" = 1 ] || tn_ T_changes_more $((HI_N[c] - 1)) "$R" $((HI_N[c] - 1))
            row_ 14 "$(when "${HI_AT[c]}")" 0 "$R"
            menu_add "${HI_FILE[c]}" "$R"
        done
        ui_menu "$title" "$NOTE$T_changes_about" "$def" || return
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
            t+=$'\n'"$T_changes_managed"
        else
            menu_add undo "$T_changes_undo" "$T_changes_undo_help$([ -z "$later" ] || echo " $T_changes_undo_again")"
            [ "$c" = 0 ] || menu_add all "$(tf T_changes_restore "$(when "${HI_AT[c]}")")" "$(tn T_changes_restore_help "$c" "$c")"
        fi
        menu_add back "$T_screen_back"
        ui_menu "$(crumb "$title" "$(when "${HI_AT[c]}")")" "$t" || continue
        case $REPLY_KEY in
        undo) scr_do "$T_changes_undoing" "$T_changes_undone" sh_undo "${#keys[@]}" "${keys[@]}" "${pairs[@]}" ;;
        all) scr_do "$T_changes_restoring" "$(tf T_changes_restored "$(when "${HI_AT[c]}")")" sh_restore_env "$def" ;;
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
mb_() { if [ "$1" -lt 1024 ]; then tf_ T_screen_mb "$1"; else tf_ T_screen_gb $(($1 / 1024)) $(($1 % 1024 * 10 / 1024)); fi; } # MB -> R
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
    if [ -z "$BK_AT" ]; then BK_DUE=1 BK_WHY="$T_backups_none"; return 0; fi
    t=$(($(now) - BK_AT))
    if [ "$every" = 0 ]; then every=604800; fi # by hand only: once a week is not too much
    [ $t -le $((every * 2 + 600)) ] || BK_DUE=1 BK_WHY="$(tf T_backups_old "$(span $t)")"
}
scr_backups() {
    local t s f w wn def=now free head every keep
    at_core "$T_backups_title" || return 0
    db_sqlite_path >/dev/null || { ui_msg "$T_backups_title" "$T_backups_postgres" warn; return 0; }
    while :; do
        every=$(env_or OPENFSD_BACKUP_INTERVAL 6h) keep=$(env_or OPENFSD_BACKUP_KEEP 12)
        backup_age
        menu_reset
        menu_add now "$T_backups_make"
        menu_add plan "$T_backups_plan" "$T_backups_plan_help" "$C_D$([ "$(dur_s "$every")" = 0 ] && echo "$T_backups_plan_none" || tf T_backups_plan_now "$every" "$keep")$C_0"
        wn=$((W - 6 - 14 - 10 - 9))
        row_ 13 "$T_backups_col_made" 9 "" $((wn - 1)) "$T_backups_col_kind" 0 "$T_backups_col_size"; head=$R
        M_FIT="return" # the columns are made for this width
        [ -z "$BK_AT" ] || menu_sep "   $head"
        while IFS=$'\t' read -r t s f w; do
            size_ "$s"; s=$R
            row_ 13 "$(when "$t")" 9 "$C_D$(span $(($(now) - t)))$C_0" $((wn - 1)) "$w" 0 "$s"
            menu_add "f:$f" "$R"
        done < <(backup_list)
        free=$(free_mb); mb_ "${free:-0}"
        t="$(tf T_backups_about "$R")"
        [ $BK_DUE = 0 ] || t="$C_WARN$G_WARN $BK_WHY.$C_0"$'\n'"$t"
        t=$NOTE$t NOTE=''
        ui_menu "$T_backups_title" "$t" "$def" || return
        def=$REPLY_KEY
        case $def in
        now) scr_do "$T_backups_make" said_backup cmd_backup ;;
        plan) scr_config_group Backups ;;
        f:*) scr_backup "${def#f:}" || true ;;
        esac
    done
}
said_backup() { local f; f=$(sed -n 's/.* backup: //p' "$RUN_LOG" | tail -n1); size_ "$(as_root stat -c %s "$f" 2>/dev/null || echo 0)"; tf T_backups_made "$(basename "$f")" "$R"; }
scr_backup() { # FILE
    local f=$1 t s p w title made n
    while IFS=$'\t' read -r t s p w; do [ "$p" != "$f" ] || break; done < <(backup_list)
    [ "$p" = "$f" ] || return 0
    made=$(when "$t"); size_ "$s"
    title=$(crumb "$T_backups_title" "$made")
    menu_reset
    menu_add restore "$T_backups_restore$G_ELL" "$T_backups_restore_help"
    menu_add computer "$T_backups_computer" "$T_backups_computer_help"
    menu_add folder "$T_backups_folder" "$T_backups_folder_help"
    menu_add delete "$T_backups_delete"
    ui_menu "$title" "$(tf T_backups_from "$made" "$(span $(($(now) - t)))" "$w" "$R")"$'\n'"$C_D$f$C_0" || return 0
    case $REPLY_KEY in
    restore)
        in_cluster && { ui_msg "$title" "$T_backups_group" warn; return 0; }
        n='' && online_look && [ "$ON_ALL" -gt "$ON_DEMO" ] && n=" $(tn T_backups_restore_online $((ON_ALL - ON_DEMO)) $((ON_ALL - ON_DEMO)))"
        ui_confirm "$(tf T_backups_restore_title "$made")" "$T_backups_restore_text$n"$'\n\n'"$T_backups_restore_safe" no "$(tf T_backups_restoring "$made")" "$T_screen_cancel" || return 0
        scr_do "$(tf T_backups_restoring "$made")" "$(tf T_backups_restored "$made")" cmd_restore "$f"
        ;;
    computer) backup_to_computer "$f" ;;
    folder)
        ui_input "$title" "$T_backups_folder_text" "" "" v_dir || return 0
        s=${REPLY%/}/$(basename "$f")
        backup_place "$s" || { ui_msg "$T_backups_not_copied" "${BK_NOT^}." err; return 0; }
        if as_root test -e "$s" && ! ui_confirm "$T_backups_replace_title" "$(tf T_backups_replace_text "$s")" no "$T_backups_replace_button" "$T_screen_cancel"; then return 0; fi
        scr_do "$T_backups_copying" "$(tf T_backups_copied "$s")" root_fn backup_copy "$f" "$s"
        ;;
    delete)
        ui_confirm "$(tf T_backups_delete_title "$made")" "$(tf T_backups_delete_text "$(basename "$f")" "$w")" no "$T_backups_delete_button" "$T_backups_delete_keep" || return 0
        if as_root rm -f "$f" "$f-wal" "$f-shm"; then say_ok "$(tf T_backups_deleted "$made")"; else ui_msg "$T_backups_not_deleted" "$(tf T_backups_not_deleted_text "$f")" err; fi
        ;;
    esac
}
# (root) backup_copy FILE TO [OWNER]: a copy that is whole, in one file (db_copy), and only then has that name
backup_copy() {
    if (umask 077; db_copy "$1" "$2.new.$$") && { [ -z "${3:-}" ] || chown "$3" "$2.new.$$"; } && mv -f "$2.new.$$" "$2"; then return 0; fi
    rm -f "$2.new.$$" "$2.new.$$.tmp"
    return 1
}
v_dir() { case $1 in /*) as_root test -d "$1" || { tf T_backups_no_folder "$1"; return 1; } ;; *) echo "$T_backups_folder_wrong"; return 1 ;; esac; }
backup_to_computer() { # FILE: a command to run over there. Only root can read our folder, so somebody else gets a copy at home
    local f=$1 u=${SUDO_USER:-root} home host key t made=0
    host=$(env_or OPENFSD_V2_PUBLIC_HOST "$(primary_ip)")
    key=$(v2_key_path)
    if [ "$u" != root ]; then
        home=$(getent passwd "$u" 2>/dev/null | cut -d: -f6)
        [ -d "${home:-/nonexistent}" ] || { u=root home=''; }
    fi
    if [ "$u" != root ]; then
        ui_confirm "$T_backups_computer" "$(tf T_backups_home_text "$home" "$u")" yes "$T_backups_home_button" "$T_screen_cancel" || return 0
        root_fn backup_copy "$f" "$home/$(basename "$f")" "$u" || { ui_msg "$T_backups_not_copied" "$(tf T_backups_home_failed "$home")" err; return 0; }
        f=$home/$(basename "$f") made=1
    elif as_root test -s "$f-wal"; then # its last changes are in a file of their own: one command fetches one file
        t=$DATA/backups/whole-$(basename "$f").db
        root_fn backup_copy "$f" "$t" || { ui_msg "$T_backups_not_copied" "$(tf T_backups_no_room "$DATA/backups")" err; return 0; }
        f=$t made=1
    fi
    ui_msg "$T_backups_computer" "$T_backups_scp"$'\n\n'"scp $(case $host in *:*) echo "'$u@[$host]:$f'" ;; *) echo "$u@$host:$f" ;; esac) ."$'\n\n'"$T_backups_scp_safe$([ $made = 0 ] || echo " $(tf T_backups_scp_delete "rm $f")")"$'\n\n'"$(tf T_backups_scp_key "$key")" ok keep
}

# ---- logs ---------------------------------------------------------------------------------

# LOG_ONLY=1: warnings and errors. Times are this machine's; the server's own stamp (UTC) and the program's name go, so
# that the message is what is seen.
# The server says the first administrator's password once, in its log. The screens show logs to whoever looks on, and
# "p" prints them to be passed on, so there it is hidden; "openfsdctl logs" has it, for root.
log_hide() { sed "s/\\(created administrator: CID [0-9]*, password \\)[^ ]*/\\1$(sed 's/[&/\]/\\&/g' <<<"$T_screen_hidden")/"; }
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
    [ ${#VIEW_LINES[@]} -gt 0 ] || VIEW_LINES=("$([ "${LOG_ONLY:-0}" = 1 ] && echo "$T_logs_no_errors" || echo "$T_logs_nothing")")
    if [ -n "${LOG_NODE:-}" ]; then
        k=$(cat "$RUN/logs.$LOG_NODE.why" 2>/dev/null)
        VIEW_LINES=("${k:+$C_WARN$k $T_logs_last$C_0}" "${VIEW_LINES[@]}")
        [ -n "$k" ] || VIEW_LINES=("${VIEW_LINES[@]:1}")
        return
    fi
    VIEW_LINES=("$C_D$(tf T_logs_newest "sudo openfsdctl logs -n 100000")$C_0" "${VIEW_LINES[@]}")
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
    local t=${LOG_NODE:+$(crumb "$T_servers_title" "$LOG_NODE" "")}$T_logs_title
    if [ "${LOG_ONLY:-0}" = 1 ]; then R=$(crumb "$t" "$T_logs_title_errors") VIEW_HINT="e $T_logs_everything"; else R=$t VIEW_HINT="e $T_logs_errors"; fi
}
scr_logs() { # [errors]
    LOG_ONLY=0
    [ "${1:-}" != errors ] || LOG_ONLY=1
    busy "$T_logs_busy$G_ELL"
    scr_logs_build
    logs_title
    VIEW_KEYFN=logs_key
    ui_view "$R" scr_logs_build 3 end
    VIEW_KEYFN='' VIEW_HINT=''
}

# ---- join link and ports ---------------------------------------------------------------------

scr_share() {
    local link web p old
    need_server "$T_join_title" || return 0
    busy "$T_join_busy$G_ELL"
    link=$(join_link)
    web=$(web_addr)
    old=$(fsd_public_ports | paste -sd, -)
    VIEW_LINES=("$C_B$T_join_title$C_0" "${link:-$T_join_none}" "")
    VIEW_LINES+=("$([ -n "$web" ] && echo "$T_join_about_web" || echo "$T_join_about")" "")
    if [ -n "$web" ]; then VIEW_LINES+=("$C_B$T_join_website$C_0" "$web" ""); else VIEW_LINES+=("$C_B$T_join_website$C_0" "$T_join_website_local" ""); fi
    VIEW_LINES+=("$(tf T_join_ports "$C_B" "$C_0")")
    for p in $(fw_ports); do
        case $p in
        */udp) VIEW_LINES+=("  ${p%/*} UDP   $T_join_port_client") ;;
        *) if [[ ,$old, == *,"${p%/*}",* ]]; then VIEW_LINES+=("  ${p%/*} TCP   $T_join_port_old"); else VIEW_LINES+=("  ${p%/*} TCP   $T_join_port_website"); fi ;;
        esac
    done
    [ -z "$old" ] || VIEW_LINES+=("" "$(tf T_join_old_port_move "$old")")
    ui_view "$T_join_title"
}

# ---- network (fleet) -----------------------------------------------------------------

v_ssh() { [[ $1 =~ ^([A-Za-z0-9_][A-Za-z0-9_.-]*@)?(\[[0-9A-Fa-f:]+\]|[A-Za-z0-9][A-Za-z0-9._-]*)(:[0-9]{1,5})?$ ]] || { echo "$T_target_ssh_wrong"; return 1; }; }
v_caddr() { is_listen "$1" && is_ip "$(no_brackets "${1%:*}")" || { tf T_target_caddr_wrong "$CLUSTER_PORT" "$CLUSTER_PORT"; return 1; }; }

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
        UI_BODY=("" "  $C_ACC${G_SPIN[i % ${#G_SPIN[@]}]}$C_0 $text$G_ELL  $C_D$([ $t -lt 3 ] || tf T_screen_seconds "$t")$C_0") UI_HINT="esc $T_screen_give_up"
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
    if S_QUIET=1 "$@"; then ui_msg "$title" "${ROLL_SAID:-$T_screen_done}" ok; return 0; fi
    if [ -n "$ROLL_SAID" ]; then ui_msg "$title" "$ROLL_SAID" warn; return 0; fi # done, but for those that do not answer
    said=${S_SAID:-$(tail -n 1 "$RUN_LOG" | cut -d' ' -f2-)}
    [ ! -s "$RUN/now" ] || said+=$'\n\n'$(cat "$RUN/now")
    while :; do
        menu_reset
        menu_add ok "$T_screen_back"
        menu_add log "$T_screen_show_log"
        ui_menu "$C_ERR$G_NO $(tf T_screen_failed_title "$title")$C_0" "$said" ok || return 1
        [ "$REPLY_KEY" = log ] || return 1
        mapfile -t VIEW_LINES < <(tail -n 400 "$RUN_LOG")
        VIEW_LINES+=("" "$(tf T_screen_log_all "$RUN_LOG")")
        ui_view "$T_screen_log_title" "" "" end
    done
}
# The newest list first: a change to an old one would be lost. Two that are different: the user says which one counts.
net_newest() { # TITLE
    fleet_newest && return 0
    scr_sync_clash "$1"
}
scr_sync_clash() { # TITLE
    local a=${SYNC_CLASH[0]} b=${SYNC_CLASH[1]}
    busy "$T_servers_clash_busy$G_ELL"
    local text
    text="$([ "$a" = here ] && tf T_servers_clash_here "$b" || tf T_servers_clash "$a" "$b")"$'\n\n'"$(fleet_differences "$a" "$b" | head -n 8)"
    menu_reset
    menu_add "$a" "$([ "$a" = here ] && echo "$T_servers_clash_use_here" || tf T_servers_clash_use "$a")"
    menu_add "$b" "$(tf T_servers_clash_use "$b")"
    menu_add '' "$T_servers_clash_later"
    ui_menu "$1" "$text"$'\n\n'"$T_servers_clash_which" "" && [ -n "$REPLY_KEY" ] || return 1
    net_do "$T_servers_sync" fleet_sync "$REPLY_KEY"
}

role_words() { # NAME: its part, in a word or two
    local role crole
    role=$(fleet_field "$1" 3) crole=$(fleet_field "$1" 8)
    case $role in
    all | core)
        if [ "$crole" = spare ]; then role=spare; else role=core; fi
        [ -z "$(fleet_field "$1" 7)" ] || [ "$(fleet_fact "$1" cluster_leader)" != "$(fleet_field "$1" 7)" ] || [ "$(fleet_fact "$1" unreachable)" = 1 ] || role+=_leads
        ;;
    esac
    role_word_ "$role"
    printf '%s' "$R"
}
role_word_() { # PART -> R
    case $1 in
    edge) R=$T_roles_edge ;; relay) R=$T_roles_relay ;; witness) R=$T_roles_witness ;; voter) R=$T_roles_voter ;;
    core) R=$T_roles_core ;; core_leads) R=$T_roles_core_leads ;; spare) R=$T_roles_spare ;; spare_leads) R=$T_roles_spare_leads ;;
    *) R=$1 ;;
    esac
}
role_about() { # edge|relay|voter|witness|spare|core|all: what it is for
    case $1 in
    edge) echo "$T_roles_edge_about" ;;
    relay) echo "$T_roles_relay_about" ;;
    voter) echo "$T_roles_voter_about" ;;
    witness) echo "$T_roles_witness_about" ;;
    spare) echo "$T_roles_spare_about" ;;
    core) echo "$T_roles_core_about" ;;
    all) echo "$T_roles_all_about" ;;
    esac
}
net_items() {
    local n wn=8 t d v newest='' dot count clients='' off='' about region
    count=$(fleet_count)
    for n in $(fleet_names); do
        [ ${#n} -le $wn ] || wn=${#n}
        v=$(fleet_fact "$n" version)
        [ -z "$v" ] || { [ -n "$newest" ] && ver_lt "$v" "$newest"; } || newest=$v
    done
    [ $wn -le 20 ] || wn=20
    [ "${W:-80}" -ge 66 ] || [ $wn -le 14 ] || wn=14
    menu_reset
    if [ "${W:-80}" -lt 54 ]; then row_ $((wn + 2)) "$T_servers_col_server" 0 "$T_servers_col_status"; else row_ $((wn + 2)) "$T_servers_col_server" 13 "$T_servers_col_role" 9 "$T_servers_col_clients" 0 "$T_servers_col_status"; fi
    M_HEADER=$R
    for n in $(fleet_names); do
        fleet_state "$n"
        case $NS_KIND in ok) dot=$C_OK ;; warn) dot=$C_WARN ;; err) dot=$C_ERR off+=", $n" ;; *) dot=$C_D ;; esac
        [ -z "${NS_CLIENTS//[0-9]/}" ] && [ -n "$NS_CLIENTS" ] && [ -z "$(fleet_fact "$n" old)" ] && clients=$((${clients:-0} + NS_CLIENTS))
        v=$(fleet_fact "$n" version)
        d=''
        [ -z "$NS_WHY" ] || d="${NS_WHY%.}. "
        if [ "$(fleet_fact "$n" unreachable)" = 1 ]; then d+=$([ -n "$(fleet_fact "$n" fix)" ] && echo "$T_servers_off_fix" || echo "$T_servers_off")
        else
            about=$(role_about "$(case $(fleet_field "$n" 8) in witness | spare) fleet_field "$n" 8 ;; *) fleet_field "$n" 3 ;; esac)") region=$(fleet_field "$n" 6)
            if [ -n "$region" ]; then tf_ T_servers_where_region "$(fleet_field "$n" 2)" "$region" "$about"; else tf_ T_servers_where "$(fleet_field "$n" 2)" "$about"; fi
            d+=$R
        fi
        if [ "${W:-80}" -lt 54 ]; then row_ $((wn + 2)) "$n" 0 "$dot$G_DOT $NS_WORD$C_0"
        else row_ $((wn + 2)) "$n" 13 "$(role_words "$n")" 9 "${NS_CLIENTS:--}" 0 "$dot$G_DOT $NS_WORD$C_0"; fi
        if [ -z "$v" ] || [ "$v" = "$newest" ]; then v=''; else d="$(tf T_servers_behind "$v" "$newest") $d"; fi
        [ "${W:-80}" -ge 70 ] || v=''
        menu_add "n:$n" "$R" "$d" "${v:+$C_WARN$v$C_0}"
    done
    tn_ T_servers_servers "$count" "$count"; t=$R
    [ -z "$clients" ] || tn_ T_servers_clients "$clients" "$clients"
    case ${clients:+clients}${newest:+version} in
    clients) tf_ T_servers_facts_clients "$t" "$R" ;;
    version) tf_ T_servers_facts_version "$t" "$newest" ;;
    clientsversion) tf_ T_servers_facts_both "$t" "$R" "$newest" ;;
    *) tf_ T_servers_facts "$t" ;;
    esac
    t=$R
    [ -z "$off" ] || { tf_ T_servers_not_well "${off#, }"; t+=" $R"; }
    if [ "$count" -lt 2 ]; then M_INTRO="$T_servers_alone"
    else
        if [ "${ASK_OPEN:-0}" = 0 ]; then # while some have not answered: what was found the last time
            NET_WRONG=''
            [ -z "$(fleet_clashes)" ] || NET_WRONG="$T_servers_same_edge "
            fleet_same_list || NET_WRONG+="$T_servers_old_list "
            [ -z "$(fleet_ghosts)" ] || NET_WRONG+="$T_servers_ghost "
        fi
        M_INTRO="$t${NET_WRONG:+ $C_WARN$NET_WRONG$(tf T_servers_wrong_sync "$T_servers_sync")$C_0}"
    fi
    for n in $(fleet_names); do
        [ "$(fleet_fact "$n" cluster_cut)" != 1 ] || M_INTRO+=" $C_WARN$([ "$count" -lt 2 ] && tf T_servers_cut "$T_servers_group" || tf T_servers_cut_on "$n" "$T_servers_group")$C_0"
    done
    menu_sep ""
    menu_add add "$T_add_title" "$(fleet_has_cluster && echo "$T_servers_add_help_core" || echo "$T_servers_add_help")"
    fleet_has_cluster || menu_add group "$T_servers_group" "$T_servers_group_help"
    [ "$count" -gt 1 ] || return 0
    menu_add update "$T_servers_update" "$T_servers_one_by_one"
    menu_add restart "$T_servers_restart" "$T_servers_one_by_one"
    menu_add setall "$T_servers_setall" "$T_servers_setall_help"
    menu_add sync "$T_servers_sync" "$T_servers_sync_help" "${NET_WRONG:+$C_WARN$T_servers_needed$C_0}"
}
net_fit() { net_items; [ -z "${NET_TOP:-}" ] || home_language; net_tick net; }
net_fill() { net_poll || return 0; net_fit; }
# While a core of one or two servers restarts there is nobody to log in with. NAME: only when it is part of the core.
net_logins() { # [NAME]
    local n
    [ -z "${1:-}" ] || case $(fleet_field "$1" 3):$(fleet_field "$1" 8) in all:spare | core:spare | edge:* | relay:*) return ;; esac
    n=$(fleet_nodes | awk -F'\t' '($3=="all" || $3=="core" || $3=="witness") && $8!="spare"' | grep -c .)
    case $n in
    1) printf ' %s' "$(tf T_servers_no_logins "$(fleet_cores | head -n 1)")" ;;
    2) printf ' %s' "$([ -n "${1:-}" ] && tf T_servers_no_logins_two "$1" || echo "$T_servers_no_logins_each")" ;;
    esac
}
net_online() { # what a change to several servers means for the people online, as a sentence
    local n c sum=0
    for n in $(fleet_names); do c=$(fleet_fact "$n" fsd_clients); [ -n "${c//[0-9]/}" ] || sum=$((sum + ${c:-0})); done
    [ $sum = 0 ] || printf ' %s' "$(tn T_servers_online $sum $sum)"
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
        ui_menu "$T_servers_title" "" "$def" || return
        def=$REPLY_KEY
        NET_WRONG='' # it may be put right by what follows; the next answers say
        case $def in
        n:*) scr_node "${def#n:}" ;;
        add) scr_add_server ;;
        group) scr_make_group ;;
        update) net_newest "$T_servers_update" && scr_fleet_update ;;
        restart)
            net_newest "$T_servers_restart" && ui_confirm "$T_servers_restart_title" "$(tf T_servers_restart_text "$(fleet_rolling_order | paste -sd, - | sed 's/,/, /g')")$(net_online)$(net_logins)" no "$T_servers_restart_button" "$T_screen_cancel" && net_do "$T_servers_restart" fleet_restart
            ;;
        setall) net_newest "$T_servers_setall" && scr_set_all ;;
        sync)
            fleet_sync_ask
            ;;
        language) scr_language ;;
        esac
        ASK_OPEN=${#ASK_PID[@]}
    done
}
fleet_sync_ask() {
    fleet_newest || { scr_sync_clash "$T_servers_sync"; return; }
    net_do "$T_servers_sync" fleet_sync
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
        [ -z "$v" ] || t+=" $([ -z "$(fleet_fact "$n" version)" ] && tf T_server_last_answer "$(when "$v")" || tf T_server_last_answer_version "$(when "$v")" "$(fleet_fact "$n" version)")"
        [ -z "$(fleet_fact "$n" fix)" ] || menu_add fix "$T_server_fix" "$T_server_fix_help"
        menu_add again "$T_server_again"
        menu_add edit "$T_server_edit" "$T_server_edit_help"
        [ "$(fleet_count)" -lt 2 ] || menu_add remove "$T_server_remove" "$T_server_remove_help"
        M_INTRO=$t
        return
    fi
    case $NS_KIND in ok) t="$C_OK$G_DOT$C_0 $T_server_healthy" ;; warn) t="$C_WARN$G_DOT$C_0 ${NS_WORD^}" ;; err) t="$C_ERR$G_DOT$C_0 ${NS_WORD^}" ;; *) t="$C_D$G_DOT$C_0 $(tf T_server_asking "$G_ELL")" ;; esac
    t=${t%.}
    v=$(fleet_fact "$n" version)
    [ -z "$NS_CLIENTS" ] || tn_ T_server_clients "$NS_CLIENTS" "$NS_CLIENTS"
    case ${NS_CLIENTS:+clients}${v:+version} in
    clients) tf_ T_server_facts_clients "$t" "$R" ;;
    version) tf_ T_server_facts_version "$t" "$v" ;;
    clientsversion) tf_ T_server_facts_both "$t" "$R" "$v" ;;
    *) tf_ T_server_facts "$t" ;;
    esac
    t=$R v=$(role_words "$n")
    M_INTRO="$t ${v^}. $(role_about "$(case $(fleet_field "$n" 8) in witness | spare) fleet_field "$n" 8 ;; *) echo "$role" ;; esac)")"
    v=$(fleet_fact "$n" version)
    menu_add facts "$T_server_details"
    case $role:$(fleet_field "$n" 8) in relay:* | *:witness) ;; *) [ "$(fleet_fact "$n" active)" = inactive ] || menu_add perf "$T_perf_title" "$T_perf_tells" ;; esac
    menu_add logs "$T_server_logs" "$T_server_logs_help"
    [ "$(fleet_fact "$n" active)" = inactive ] || menu_add restart "$T_server_restart"
    [ "$(fleet_fact "$n" active)" = active ] && [ "$(fleet_field "$n" 7)" = "" ] && [ "$role" = edge ] && menu_add stop "$T_server_stop" "$T_server_stop_help"
    [ "$(fleet_fact "$n" active)" != inactive ] || menu_add start "$T_server_start"
    newer=$(fleet_top)
    if [ -n "$v" ] && [ -n "$newer" ] && [ "$v" != "$newer" ] && ver_lt "$v" "$newer"; then menu_add update "$(tf T_server_update "$newer")" "$(tf T_server_update_help "$T_servers_update")"; fi
    prev=$(fleet_fact "$n" previous_version)
    [ -z "$prev" ] || menu_add rollback "$(tf T_server_rollback "$prev")" "$T_server_rollback_help"
    case $role in all | core) menu_add backup "$T_server_backup" "$T_server_backup_help" ;; esac
    menu_add edit "$T_server_edit"
    [ "$(fleet_count)" -lt 2 ] || menu_add remove "$T_server_remove"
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
        ui_menu "$(crumb "$T_servers_title" "$n")" "" "$def" || return
        def=$REPLY_KEY
        v=$(fleet_fact "$n" fsd_clients)
        who=''; [ "${v:-0}" = 0 ] || who=" $(tn T_server_clients_resume "$v" "$v")"
        case $def in
        facts) node_details "$n"; ui_view "$(crumb "$T_servers_title" "$n" "$T_server_details")" ;;
        logs) scr_node_logs "$n" ;;
        perf)
            if [ "$n" = "$(fleet_self)" ]; then v=''; else v=$n; fi
            if perf_can "$v"; then scr_perf "$v"; else ui_msg "$(crumb "$T_network_title" "$n" "$T_perf_title")" "$PERF_NO" warn; fi
            ;;
        fix) mapfile -t VIEW_LINES <<<"$(fleet_fact "$n" why)"$'\n\n'"$(fleet_fact "$n" fix)"; ui_print ;;
        again) fleet_refresh "$n" ;;
        restart) ui_confirm "$(tf T_server_restart_title "$n")" "$T_server_restart_text${who:- $T_server_no_clients}$(net_logins "$n")" yes "$T_server_restart_button" "$T_screen_cancel" && node_do "$(tf T_server_restarting "$n")" "$(tf T_server_restarted "$n")" "$n" restart ;;
        stop) ui_confirm "$(tf T_server_stop_title "$n")" "$(tf T_server_stop_text "$T_server_start")${who:+ $(tn T_server_clients_move "$v" "$v")}" no "$T_server_stop_button" "$T_screen_cancel" && node_do "$(tf T_server_stopping "$n")" "$(tf T_server_stopped "$n")" "$n" stop ;;
        start) node_do "$(tf T_server_starting "$n")" "$(tf T_server_started "$n")" "$n" start ;;
        update) v=$(fleet_top); ui_confirm "$(tf T_server_update_title "$n" "$v")" "$(tf T_server_update_text "$v")$who$(net_logins "$n")" yes "$T_server_update_button" "$T_screen_cancel" && scr_do "$(tf T_server_updating "$n")" "$(tf T_server_updated "$n" "$v")" fs_update_node "$n" "$v" && fleet_refresh "$n" ;;
        rollback)
            v=$(fleet_fact "$n" previous_version)
            ui_confirm "$(tf T_server_rollback_title "$v" "$n")" "$(tf T_server_rollback_text "$v")$who$(net_logins "$n")" no "$T_server_rollback_button" "$T_screen_cancel" && node_do "$(tf T_server_rolling_back "$v" "$n")" "$(tf T_server_rolled_back "$n" "$v")" "$n" rollback
            ;;
        backup) node_do "$(tf T_server_backing_up "$n")" "$(tf T_server_backed_up "$n" "$DATA/backups")" "$n" backup ;;
        edit) scr_node_edit "$n" ;;
        remove)
            net_newest "$(tf T_server_removing "$n")" || continue
            fleet_remove_look "$n" || { ui_msg "$(tf T_server_removing "$n")" "$FLEET_NO" warn; continue; }
            ui_confirm "$(tf T_server_remove_title "$n")" "$FLEET_ASK" no "$T_server_remove_button" "$T_server_remove_keep" || continue
            net_do "$(tf T_server_removing "$n")" fleet_remove_node "$n" force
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
    VIEW_LINES=("$C_B$T_facts_server$C_0")
    v=$(fct since_epoch)
    det "$T_facts_state" "$([ "$NS_KIND" != ok ] || [ -z "$v" ] && echo "${NS_WORD^}" || tf T_facts_state_since "${NS_WORD^}" "$(when "$v")")"
    det "$T_facts_version" "$([ -z "$(fct previous_version)" ] && fct version || tf T_facts_version_kept "$(fct version)" "$(fct previous_version)")"
    det "$T_facts_role" "$(role_words "$n"). $(role_about "$(case $(fleet_field "$n" 8) in witness | spare) fleet_field "$n" 8 ;; *) fleet_field "$n" 3 ;; esac)")"
    det "$T_facts_region" "$(fleet_field "$n" 6)"
    if [ -n "$(fct cluster_id)" ]; then
        det "$T_facts_group" "$([ -z "$(fct cluster_leader)" ] && tf T_facts_member "$(fct cluster_id)" "$(fct cluster_node)" || tf T_facts_member_leads "$(fct cluster_id)" "$(fct cluster_node)" "$(fct cluster_leader)")$([ "$(fct cluster_writable)" != false ] || echo ", $C_ERR$T_facts_member_few$C_0")"
        det "" "$([ -z "$(fct cluster_halted)" ] || echo "$C_ERR$(tf T_facts_halted "$(fct cluster_halted)")$C_0")"
    fi
    det "$T_facts_edge_number" "$(fleet_field "$n" 5)"
    det "$T_facts_online" "$NS_CLIENTS"
    case $(fleet_field "$n" 3) in all | core) det "$T_facts_join_link" "$(fct join_link)" ;; esac
    VIEW_LINES+=("" "$C_B$T_facts_addresses$C_0")
    det "$T_facts_for_clients" "$(fleet_field "$n" 4)"
    det "$T_facts_ssh" "$([ "$(fleet_ssh "$n")" = "$(fleet_field "$n" 2)" ] && fleet_field "$n" 2 || tf T_facts_ssh_here "$(fleet_field "$n" 2)" "$(fleet_ssh "$n")")"
    det "$T_facts_in_group" "$(fleet_field "$n" 9)"
    VIEW_LINES+=("" "$C_B$T_facts_machine$C_0")
    [ -z "$(fct disk_free_mb)" ] || { mb_ "$(fct disk_free_mb)"; det "$T_facts_disk_free" "$R"; }
    [ -z "$(fct mem_free_mb)" ] || { mb_ "$(fct mem_free_mb)"; det "$T_facts_memory_free" "$R"; }
    det "$T_facts_load" "$(fct load)"
    det "$T_facts_clock" "$(case $(fct clock_synced) in yes) echo "$T_facts_clock_ok" ;; no) echo "$C_WARN$T_facts_clock_wrong$C_0" ;; esac)"
    det "$T_facts_system" "$(fct os), $(fct arch)$([ -z "$(fct hostname)" ] || echo ", $(fct hostname)")"
    v=$(fct seen)
    [ -z "$v" ] || VIEW_LINES+=("" "$C_D$(tf T_facts_said "$(when "$v")")$C_0")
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
    ui_wait "$(tf T_server_logs_busy "$1")" pid_gone "$LOG_PID"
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
    printf 'SSH_KIND=other SSH_WHY=%q SSH_FIX=\n' "$([ -n "$e" ] && tf T_target_look_failed "$e" || echo "$T_target_look_silent")" >"$RUN/look.why"
    return 1
}
# scr_target TITLE TEXT ADDRESS [ROLE]: asks for a machine, logs in and looks what is there -> TARGET, TF. Status 1: back.
scr_target() {
    local title=$1 text=$2 t=${3:-root@}
    run_dir
    while :; do
        ui_input "$title" "$text" "$t" "" v_ssh || return 1
        t=$REPLY
        while :; do
            ui_wait "$(tf T_target_busy "$t")" look_at "$t"
            case $? in
            0)
                facts_target <"$RUN/look"
                TARGET=$t
                fleet_vet "$(free_name)" "${4:-voter}" && return 0
                ui_msg "$title" "$VET_NO" warn
                break
                ;;
            130) break ;;
            esac
            SSH_KIND=other SSH_WHY="$(tf T_target_no_reach "$t")" SSH_FIX=''
            # shellcheck disable=SC1091 # written by look_at
            [ ! -r "$RUN/look.why" ] || . "$RUN/look.why"
            menu_reset
            menu_add again "$T_target_again"
            if [ "$SSH_KIND" = key ]; then
                if ssh_pubkey >/dev/null; then menu_add copy "$T_target_key_copy" "$(tf T_target_key_copy_help "${t%%@*}" "${t#*@}")"
                else menu_add make "$T_target_key_make" "$T_target_key_make_help"; fi
            fi
            [ -z "$SSH_FIX" ] || menu_add show "$T_target_show"
            menu_add other "$T_target_other"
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
        printf '%s\n\n' "$(tf T_target_key_going "$f" "$SSH_DEST")"
        ssh-copy-id -i "$f" ${port:+-p "$port"} -o StrictHostKeyChecking=accept-new "$SSH_DEST" </dev/tty ||
            printf '\n%s\n  %s\n' "$T_target_key_failed" "$(cat "$f")"
    fi
    printf '\n%s' "$T_target_enter"
    read -r _ </dev/tty
    ui_start
}
free_name() { # the name the machine in TF has, or the next one that nobody in the network has
    local n=${TF[hostname]%%.*} i=2
    v_node "$n" >/dev/null || n=server
    [ -z "$(fleet_field "$n" 1)" ] || { while [ -n "$(fleet_field "$n-$i" 1)" ]; do i=$((i + 1)); done; n=$n-$i; }
    printf '%s' "$n"
}
v_new_node() { v_node "$1" || return 1; [ -z "$(fleet_field "$1" 1)" ] || { tf T_target_name_taken "$1"; return 1; }; }
machine_words() { if [ "${TF[installed]:-0}" = 1 ]; then tf T_target_machine_openfsd "${TF[os]:-Linux}" "${TF[arch]:-}" "${TF[version]:-}"; else tf T_target_machine "${TF[os]:-Linux}" "${TF[arch]:-}"; fi; } # the machine in TF

add_says() { # ROLE: what adding it does, and to whom
    local t=''
    case $1 in
    edge | relay) tf T_add_says_client "$(fleet_version)" ;;
    witness) tf T_add_says_witness "$(fleet_version)" ;;
    *)
        [ "$1" != voter ] || t=$(edges_text)
        printf '%s' "$(tf T_add_says_core "$(fleet_version)")${t:- $T_add_says_nothing}"
        ;;
    esac
}
scr_add_server() {
    local t name role=edge host region='' caddr def=go say role_is
    local -a found
    scr_target "$T_add_title" "$T_add_which" "${ADD_T:-}" edge || return
    ADD_T=$TARGET t=$TARGET
    name=$(free_name) host=$(target_host "$t") caddr=$(target_caddr)
    while :; do
        fleet_vet "$name" "$role"
        menu_reset
        role_word_ "$role"; role_is=$R
        mapfile -t found < <(printf '%s\n' "${TF[primary_ip]:-}" "${TF[public_ip]:-}" | grep . | sort -u)
        [ -n "$VET_NO" ] || menu_add go "$T_add_add" "$(add_says "$role")"
        form_row ssh "$T_add_machine" "$t" "$(machine_words)."
        form_row name "$T_add_name" "$name" "$T_add_name_help"
        form_row role "$T_roles_pick" "$role_is" "$(role_about "$role")"
        [ "$role" = witness ] || form_row host "$T_add_host" "$host" "$T_add_host_text $([ ${#found[@]} = 2 ] && tf T_add_host_found_two "${found[@]}" || tf T_add_host_found "${found[0]:-}")"
        case $role in
        edge | relay) form_row region "$T_add_region" "$region" "$([ "$role" = relay ] && echo "$T_add_region_relay" || echo "$T_add_region_edge")" ;;
        *) form_row caddr "$T_add_caddr" "$caddr" "$T_add_caddr_help" ;;
        esac
        [ "$def" != go ] || [ -z "$VET_NO" ] || def=name
        if [ -n "$VET_NO" ]; then say=$C_ERR$VET_NO$C_0; elif [ -n "$VET_ASK" ]; then say=$C_WARN$VET_ASK$C_0; else say=$T_add_found; fi
        ui_menu "$T_add_title" "$say" "$def" || return
        def=$REPLY_KEY
        case $def in
        go)
            [ -z "$VET_ASK" ] || ui_confirm "$T_add_take_title" "$VET_ASK" no "$T_add_take_button" "$T_screen_cancel" || continue
            net_newest "$T_add_title" || continue
            fleet_vet "$name" "$role" || continue
            fleet_add_ask "$role"
            CORE_FORCE=''
            [ -z "$FLEET_ASK" ] || { ui_confirm "$T_add_now_title" "$FLEET_ASK" no "$T_add_now_button" "$T_screen_cancel" || continue; CORE_FORCE=1; }
            net_do "$(tf T_add_adding "$name")" fleet_add "$t" "$name" "$role" "$host" "${region:-}" "$(case $role in edge | relay) ;; *) echo "$caddr" ;; esac)" && { ADD_T=''; return; }
            ;;
        ssh) scr_target "$T_add_title" "$T_add_which_other" "$t" edge && ADD_T=$TARGET t=$TARGET name=$(free_name) host=$(target_host "$TARGET") caddr=$(target_caddr) ;;
        name) ui_input "$T_add_name" "$T_add_name_help" "$name" "" v_new_node && name=$REPLY ;;
        role) scr_role "$role" && role=$REPLY_KEY ;;
        host) ui_input "$T_add_host" "$T_add_host_text" "$host" "" v_host && host=$REPLY ;;
        region) ui_input "$T_add_region" "$T_add_region_text" "$region" "" v_region && region=$REPLY ;;
        caddr) ui_input "$T_add_caddr" "$T_add_caddr_text" "$caddr" "" v_caddr && caddr=$REPLY ;;
        esac
    done
}
scr_role() { # ROLE -> REPLY_KEY
    local r more='' roles="edge relay"
    if fleet_has_cluster; then
        roles+=" voter witness spare"
        r=$(fleet_nodes | awk -F'\t' '$8=="voter" || $8=="witness"' | grep -c .)
        [ $((r % 2)) = 0 ] || more="$(tn T_roles_votes "$r" "$r") $T_roles_votes_help"
    else more=$(tf T_roles_group "$T_servers_group"); fi
    menu_reset
    for r in $roles; do menu_add "$r" "$(case $r in edge) echo "$T_roles_pick_edge" ;; relay) echo "$T_roles_pick_relay" ;; voter) echo "$T_roles_pick_voter" ;; witness) echo "$T_roles_pick_witness" ;; *) echo "$T_roles_pick_spare" ;; esac)" "$(role_about "$r")"; done
    ui_menu "$T_roles_pick" "$more" "$1"
}

scr_make_group() {
    local title=$T_network_group id a1 i def=go no ask online
    local -a T=() NM=() A=() H=() M=() S=() O=()
    fleet_group_may || { ui_msg "$title" "$FLEET_NO" warn; return; }
    if group_cut; then
        if group_works; then
            menu_reset
            menu_add keep "$T_network_group_keep" "$T_network_group_keep_tells$(edges_text)"
            menu_add back "$T_network_group_back" "$(group_back_text)"
            ui_menu "$title" "$(tf T_network_group_works "${GP[3]}" "${GP[7]}")" keep || return
            if [ "$REPLY_KEY" = keep ]; then net_do "$title" fleet_group_finish
            else ui_confirm "$T_network_group_back_ask" "$(group_back_text)" no "$T_network_go_back" "$T_network_cancel" && net_do "$T_network_group_back" fleet_group_cancel; fi
            return
        fi
        ui_confirm "$title" "$(tf T_network_group_cut "$(group_back_text)")" yes "$T_network_group_back" "$T_network_not_now" || return
        net_do "$T_network_group_back" fleet_group_cancel || return
    fi
    for i in 2 3; do
        scr_target "$title" "$([ $i = 2 ] && echo "$T_network_group_second_ask" || echo "$T_network_group_third_ask")" "${GROUP_T[i]:-}" || return
        GROUP_T[i]=$TARGET
        [ $i != 3 ] || [ "${TF[mark]:-}" != "${M[2]:-}" ] || { ui_msg "$title" "$(tf T_network_group_same_machine "$TARGET" "${T[2]}")" warn; GROUP_T[3]=''; return; }
        T[i]=$TARGET NM[i]=$(free_name) A[i]=$(target_caddr) H[i]=$(target_host "$TARGET") M[i]=${TF[mark]:-} S[i]=$(machine_words) O[i]="$(declare -p TF)"
    done
    [ "${NM[2]}" != "${NM[3]}" ] || NM[3]+=-2 # cloud images: every machine is called debian
    id=$(group_id) a1=$(in_url "$(primary_ip)"):$CLUSTER_PORT
    R3=voter
    online=$(net_online)
    while :; do
        no='' ask=''
        for i in 2 3; do
            eval "${O[i]/declare -A TF/TF}"
            fleet_vet "${NM[i]}" "$([ $i = 2 ] && echo voter || echo "$R3")" || no+="${T[i]}: $VET_NO "
            [ -z "$VET_ASK" ] || ask+="${T[i]}: $VET_ASK "
        done
        [ "${NM[2]}" != "${NM[3]}" ] || no+=$(tf T_network_group_same_name "${NM[2]}")
        menu_reset
        [ -n "$no" ] || menu_add go "$T_network_group_go" "$T_network_group_go_tells$(edges_text)$online $T_network_group_go_fails"
        form_row id "$T_network_group_id" "$id" "$T_network_group_id_tells"
        form_row a1 "$T_network_group_this" "$a1" "$T_network_group_this_ask $T_network_group_private"
        for i in 2 3; do
            menu_sep "$([ $i = 2 ] && tf T_network_group_second "${T[i]}" || tf T_network_group_third "${T[i]}")"
            form_row "n$i" "$T_network_name" "${NM[i]}" "${S[i]}."
            [ $i = 2 ] || form_row r3 "$T_network_group_kind" "$([ "$R3" = voter ] && echo "$T_network_group_kind_voter" || echo "$T_network_group_kind_witness")" "$(role_about "$R3")"
            form_row "a$i" "$T_network_core_address" "${A[i]}" "$T_network_core_address_tells"
            [ $i = 3 ] && [ "$R3" = witness ] || form_row "h$i" "$T_network_host" "${H[i]}" "$T_network_host_tells"
        done
        [ "$def" != go ] || [ -z "$no" ] || def=n2
        ui_menu "$title" "$([ -n "$no" ] && echo "$C_ERR$no$C_0" || { [ -n "$ask" ] && echo "$C_WARN$ask$C_0" || echo "$T_network_group_found"; })" "$def" || return
        def=$REPLY_KEY i=${def:1}
        case $def in
        go)
            [ -z "$ask" ] || ui_confirm "$T_network_group_take" "$ask" no "$T_network_group_take_yes" "$T_network_cancel" || continue
            net_do "$title" fleet_make_group "$id" "$a1" "${T[2]}" "${NM[2]}" "${A[2]}" "${H[2]}" "${T[3]}" "${NM[3]}" "${A[3]}" "${H[3]}" "$R3" && { GROUP_T=(); return; }
            ;;
        id) ui_input "$T_network_group_id" "$T_network_group_id_ask" "$id" "" v_node && id=$REPLY ;;
        r3) menu_reset; menu_add voter "$T_network_group_voter" "$(role_about voter)"; menu_add witness "$T_network_group_witness" "$(role_about witness)"; ui_menu "$T_network_group_third_kind" "" "$R3" && R3=$REPLY_KEY ;;
        a1) ui_input "$T_network_group_this" "$T_network_group_this_ask" "$a1" "" v_caddr && a1=$REPLY ;;
        n?) ui_input "$T_network_name" "$T_network_name_tells" "${NM[i]}" "" v_new_node && NM[i]=$REPLY ;;
        a?) ui_input "$T_network_core_address" "$T_network_core_address_tells" "${A[i]}" "" v_caddr && A[i]=$REPLY ;;
        h?) ui_input "$T_network_host" "$T_network_host_tells" "${H[i]}" "" v_host && H[i]=$REPLY ;;
        esac
    done
}

scr_node_edit() { # NAME
    local n=$1 ssh host region name def=name title changed
    title=$(crumb "$T_network_title" "$n" "$T_network_edit")
    ssh=$(fleet_field "$n" 2) host=$(fleet_field "$n" 4) region=$(fleet_field "$n" 6) name=$n
    while :; do
        changed=''
        [ "$ssh|$host|$region|$name" = "$(fleet_field "$n" 2)|$(fleet_field "$n" 4)|$(fleet_field "$n" 6)|$n" ] || changed=1
        menu_reset
        [ -z "$changed" ] || menu_add go "$T_network_edit_save" "$([ "$host|$region" = "$(fleet_field "$n" 4)|$(fleet_field "$n" 6)" ] && echo "$T_network_edit_no_restart" || tf T_network_edit_restart "$n")"
        form_row name "$T_network_name" "$name" "$T_network_name_tells"
        form_row ssh "$T_network_ssh" "$ssh" "$T_network_ssh_tells"
        [ "$(fleet_field "$n" 3)" = witness ] || form_row host "$T_network_host" "$host" "$(case $(fleet_field "$n" 3) in all | core) echo "$T_network_host_in_link" ;; *) echo "$T_network_host_tells" ;; esac)"
        case $(fleet_field "$n" 3) in edge | relay) form_row region "$T_network_region" "$region" "$T_network_region_tells" ;; esac
        ui_menu "$title" "" "$def" || return
        def=$REPLY_KEY
        case $def in
        go)
            net_newest "$(tf T_network_edit_title "$n")" || continue
            net_do "$(tf T_network_edit_title "$n")" fleet_edit "$n" "$ssh" "$host" "$([ "$region" = "$(fleet_field "$n" 6)" ] || echo "${region:--}")" "$name" || continue
            NET_NODE=$name
            return
            ;;
        name) ui_input "$T_network_name" "$T_network_name_tells" "$name" "" v_node && { [ "$REPLY" = "$n" ] || [ -z "$(fleet_field "$REPLY" 1)" ] || { ui_msg "$T_network_name" "$(tf T_network_name_taken "$REPLY")" warn; continue; }; name=$REPLY def=go; } ;;
        ssh) ui_input "$T_network_ssh" "$T_network_ssh_ask" "$ssh" "" v_ssh && ssh=$REPLY def=go ;;
        host) ui_input "$T_network_host" "$T_network_host_ask" "$host" "" v_host && host=$REPLY def=go ;;
        region) ui_input "$T_network_region" "$T_network_region_ask" "$region" "" v_region && region=$REPLY def=go ;;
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
        else R=$C_WARN$T_network_all_differs$C_0; fi
        row_ $((lw + 2)) "${CAT_L[$k]}" 0 "$R"
        menu_add "$k" "$R" "${CAT_H[$k]}"
    done
}
scr_set_all() {
    local def='' k n v i title=$T_network_all say
    local -a names files
    local -A V SAME
    cat_load
    while :; do
        ui_wait "$T_network_all_reading" set_all_read || return
        names=() files=() V=() SAME=()
        for n in $(fleet_names); do [ ! -s "$RUN/envs/$n" ] || { names+=("$n"); files+=("$RUN/envs/$n"); }; done
        [ ${#names[@]} -gt 0 ] || { ui_msg "$title" "$T_network_all_no_answer" err; return; }
        while IFS=$'\x1f' read -r i k v; do V["$i|$k"]=$v; done < <(env_all "${files[@]}")
        set_all_items
        ui_menu "$title" "$T_network_all_intro" "$def" || return
        def=$REPLY_KEY k=$def say=''
        if [ -z "${SAME[$k]}" ]; then
            for i in "${!names[@]}"; do set_ "$k" "${V["$i|$k"]:-}" 1; say+=", $(tf T_network_all_value_on "$R" "${names[i]}")"; done
            say=" $(tf T_network_all_values "${say#, }")"
        fi
        cfg_ask "$(crumb "$T_network_all_everywhere" "${CAT_L[$k]}")" "$k" "$([ -n "${SAME[$k]}" ] && echo "${V["0|$k"]:-}")" "$([ -n "${SAME[$k]}" ] && echo 1 || echo 2)" "$say" || continue
        if [ -n "${SAME[$k]}" ]; then set_ "$k" "${V["0|$k"]:-}" 1; say="$(tf T_network_all_value_now "$R") "; else say=''; fi
        set_ "$k" "$NEW" 1
        n=$(fleet_count)
        ui_confirm "$(tf T_network_all_ask "${CAT_L[$k]}" "$R")" "$say$(tn T_network_all_restart "$n" "$n" "$(fleet_rolling_order | paste -sd, - | sed 's/,/, /g')")$(net_online)$(net_logins)" yes "$T_network_all_yes" "$T_network_cancel" || continue
        net_do "$(tf T_network_all_title "${CAT_L[$k]}")" fleet_set_all "$k=$NEW"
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
    local n v behind='' def='' title=$T_network_update cur t
    fleet_refresh
    busy "$T_network_update_asking_releases$G_ELL"
    fleet_choose
    cur=$(fleet_top)
    for n in $(fleet_names); do v=$(fleet_fact "$n" version); [ -z "$v" ] || [ "$v" = "$cur" ] || behind+=", $(tf T_network_update_runs "$n" "$v")"; done
    while :; do
        menu_reset
        if [ -n "$REL_TAG" ]; then
            menu_add go "$(tf T_network_update_to "$REL_TAG")$G_ELL" "$(tf T_network_published "$(when "$REL_PUB")")"
            menu_add notes "$T_network_what_is_new"
        fi
        [ -z "$behind" ] || menu_add same "$(tf T_network_update_same "$cur")$G_ELL" "$T_network_update_same_tells"
        menu_add other "$T_network_update_other$G_ELL"
        menu_add back "$T_network_back"
        if [ -n "$behind" ]; then t=$(tf T_network_update_behind "$cur" "${behind#, }")
        elif [ -n "$(net_away)" ]; then t=$(tf T_network_update_level_answering "$cur")
        else t=$(tf T_network_update_level "$cur"); fi
        [ -z "$FLEET_V_WHY" ] || t+=" ${FLEET_V_WHY%.}."
        ui_menu "$title" "$t" "$def" || return
        def=$REPLY_KEY
        case $def in
        go) v=$REL_TAG ;;
        same) v=$cur ;;
        notes)
            busy "$T_network_asking_github$G_ELL"
            mapfile -t VIEW_LINES < <(rel_notes "$REL_TAG")
            [ ${#VIEW_LINES[@]} -gt 0 ] || VIEW_LINES=("$(tf T_network_no_notes "https://github.com/$REPO/releases/tag/$REL_TAG")")
            ui_view "$(tf T_network_new_in "$REL_TAG")"
            continue
            ;;
        other)
            ui_input "$title" "$T_network_update_which" "${REL_TAG:-}" "" v_newer || continue
            v=v${REPLY#v}
            ;;
        *) return ;;
        esac
        ui_confirm "$(tf T_network_update_ask "$v")" "$(tf T_network_update_tells "$(fleet_rolling_order | paste -sd, - | sed 's/,/, /g')" "$v")$(net_online)$(net_logins)$([ -z "$(net_away)" ] || echo " $(tf T_network_update_without "$(net_away)")")" yes "$T_network_update_yes" "$T_network_cancel" || continue
        net_do "$title" fleet_update "$v"
        return
    done
}
net_away() { local n; for n in $(fleet_names); do [ "$(fleet_fact "$n" unreachable)" != 1 ] || echo "$n"; done | paste -sd, - | sed 's/,/, /g'; }
v_newer() { # VERSION: for the whole network
    local n
    ver_is_release "v${1#v}" || { echo "$T_network_update_version_wrong"; return 1; }
    n=$(fleet_newer "v${1#v}")
    [ -z "$n" ] || { tf T_network_update_older "$n"; return 1; }
}

# The console on a machine that is no server: only the network. It needs no root.
net_console() {
    ui_start || die "$T_network_needs_terminal"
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
    local cur new prev t def='' u undone at from to
    while :; do
        cur=$(bin_version) prev=''
        upd_newer "$cur" && new=$R || new=''
        update_settings
        [ -x "$SHARE/openfsd.prev" ] && { prev=$(cat "$SHARE/openfsd.prev.version" 2>/dev/null); prev=${prev:-$(bin_version "$SHARE/openfsd.prev")}; }
        menu_reset
        if update_unfinished && ! upd_running; then
            if [ "$(conf_or UPDATE_KIND "")" = waits ]; then menu_add finish "$T_network_updates_look_again" "$(tf T_network_updates_look_again_tells "$(upd_mark TO)")"
            else menu_add finish "$T_network_updates_finish" "$(tf T_network_updates_finish_tells "$(upd_mark TO)" "$(upd_mark FROM)")"; fi
            [ -n "$def" ] || def=finish
        fi
        [ -z "$new" ] || menu_add install "$(tf T_network_updates_install "$new")$G_ELL" "$T_network_updates_install_tells"
        t=$(conf_or LAST_CHECK "")
        menu_add check "$T_network_updates_check" "" "$C_D$([ -n "$t" ] && tf T_network_updates_checked "$(when "$(epoch "$t")")" || echo "$T_network_updates_never_checked")$C_0"
        t=$(conf_or AUTO_UPDATE on)
        case $t in on) u=$T_network_updates_on ;; off) u=$T_network_updates_off ;; *) u=$t ;; esac
        menu_add auto "$T_network_updates_auto" "$([ "$t" = on ] && echo "$T_network_updates_auto_on" || echo "$T_network_updates_auto_off")" "$u"
        menu_add channel "$T_network_updates_channel" "$T_network_updates_channel_tells" "$U_CHANNEL"
        if [ "$t" = on ]; then
            menu_add window "$T_network_updates_window" "$T_network_updates_window_tells" "$([ "$U_WINDOW" = any ] && echo "$T_network_updates_window_any" || tf T_network_updates_hours "$U_WINDOW")"
            menu_add soak "$T_network_updates_soak" "$T_network_updates_soak_tells" "$(tf T_network_updates_hours "$U_SOAK")"
            [ "$(fleet_count)" -lt 2 ] || menu_add stagger "$T_network_updates_stagger" "$T_network_updates_stagger_tells" "$(tf T_network_updates_minutes "$U_STAGGER")"
        fi
        # what was taken back because it did not work is no way back
        undone=$(upd_undone)
        if [ -n "$prev" ] && { [ -z "$undone" ] || ! upd_undone_is "$prev"; }; then
            if ver_lt "$prev" "$cur"; then menu_add rollback "$(tf T_network_updates_back "$prev")$G_ELL" "$T_network_updates_back_tells"
            else menu_add rollback "$(tf T_network_updates_again "$prev")$G_ELL" "$T_network_updates_again_tells"; fi
        fi
        t=$(tf T_network_updates_runs "$cur")
        u=$(conf_or UPDATE_STATUS "")
        [ -z "$new" ] || t+=" $C_WARN$(tf T_network_updates_out_now "$new")$C_0"
        case $(conf_or UPDATE_KIND ""):$u in
        *: | new:* | undone:*) ;;
        unfinished:*)
            if upd_running; then t+=$'\n'$(tf T_network_updates_running "$(upd_mark TO)")
            else t+=$'\n'"$C_WARN$G_WARN$C_0 $(tf T_network_updates_cut "$(upd_mark FROM)" "$(upd_mark TO)")"; fi
            ;;
        waits:openfsd*) t+=$'\n'"$C_WARN$G_WARN$C_0 $u." ;; # (its name has no capital letter)
        waits:*) t+=$'\n'"$C_WARN$G_WARN$C_0 ${u^}." ;;
        updated:*)
            read -r at from _ to < <(conf_or LAST_UPDATE ""; echo) # TIME FROM -> TO
            at=$(when "$(epoch "$at")")
            if [ -n "$to" ] && ver_lt "$to" "$from"; then t+=$'\n'$(tf T_network_updates_went "$from" "$to" "$at")
            else t+=$'\n'$(tf T_network_updates_updated "$from" "$to" "$at"); fi
            ;;
        *) [ -n "$new" ] || t+=$'\n'$(tf T_network_updates_last_check "$u") ;;
        esac
        [ -z "$undone" ] || t+=$'\n'"$C_WARN$G_WARN$C_0 $undone."
        t=$NOTE$t NOTE=''
        ui_menu "$T_network_updates_title" "$t" "${def:-${new:+install}}" || return
        def=$REPLY_KEY
        case $def in
        install) scr_update_offer "$cur" "$new" ;;
        finish) def=''; scr_do "$T_network_updates_finishing" "$T_network_updates_finished" sh_finish ;;
        check)
            busy "$T_network_asking_github$G_ELL"
            update_look
            case $? in
            0) scr_update_offer "$cur" "$REL_TAG" "$REL_PUB" ;;
            1)
                if [ "$REL_KIND" = refused ] && [ -n "$REL_OUT" ]; then
                    new=$REL_OUT
                    ui_confirm "$(tf T_network_updates_out "$new")" "$(tf T_network_updates_retry_ask "$cur")" no "$T_network_updates_retry" "$T_network_updates_leave" && scr_update_offer "$cur" "$new"
                else ui_msg "$T_network_updates_none" "$REL_WHY." "$(case $REL_KIND in newest | ahead) echo ok ;; *) echo warn ;; esac)"; fi
                ;;
            *) ui_msg "$T_network_updates_not_checked" "$REL_WHY. $T_network_updates_try_later" err ;;
            esac
            ;;
        auto) if [ "$(conf_or AUTO_UPDATE on)" = on ]; then u=off; else u=on; fi; upd_conf AUTO_UPDATE $u && cmd_auto_update_units; if [ $u = on ]; then say_ok "$T_network_updates_auto_now_on"; else say_ok "$T_network_updates_auto_now_off"; fi ;;
        channel)
            menu_reset
            menu_add stable "stable" "$T_network_updates_stable"
            menu_add beta "beta" "$T_network_updates_beta"
            menu_add dev "dev" "$T_network_updates_dev"
            ui_menu "$(crumb "$T_network_updates_title" "$T_network_updates_channel")" "" "$U_CHANNEL" && upd_conf CHANNEL "$REPLY_KEY" && say_ok "$(tf T_network_updates_channel_now "$REPLY_KEY")"
            ;;
        window) ui_input "$(crumb "$T_network_updates_title" "$T_network_updates_window")" "$(tf T_network_updates_window_ask "$(date '+%H:%M')")" "$U_WINDOW" "" v_window && upd_conf WINDOW "$REPLY" && say_ok "$([ "$REPLY" = any ] && echo "$T_network_updates_window_now_any" || tf T_network_updates_window_now "$REPLY")" ;;
        soak) ui_input "$(crumb "$T_network_updates_title" "$T_network_updates_soak")" "$T_network_updates_soak_ask" "$U_SOAK" "" v_soak && upd_conf SOAK_HOURS "$REPLY" && say_ok "$(tf T_network_updates_soak_now "$REPLY")" ;;
        stagger) ui_input "$(crumb "$T_network_updates_title" "$T_network_updates_stagger_title")" "$T_network_updates_stagger_ask" "$U_STAGGER" "" v_stagger && upd_conf STAGGER_MIN "$REPLY" && say_ok "$(tf T_network_updates_stagger_now "$REPLY")" ;;
        rollback)
            who_notices
            if ver_lt "$prev" "$cur"; then
                ui_confirm "$(tf T_network_updates_back_ask "$prev")" "$T_network_updates_restarts $R"$'\n\n'"$(back_tells "$prev")"$'\n\n'"$(tf T_network_updates_back_after "$cur")" no "$T_network_go_back" "$T_network_cancel" || continue
            else
                ui_confirm "$(tf T_network_updates_again_ask "$prev")" "$T_network_updates_restarts $R" no "$(tf T_network_updates_again_yes "$prev")" "$T_network_cancel" || continue
            fi
            scr_do "$(tf T_network_updates_going "$prev")" "$(tf T_network_updates_runs_now "$prev")" sh_rollback "$cur" "$prev"
            ;;
        esac
    done
}
upd_undone_is() { # VERSION: is it the one that was taken back here (upd_undone)?
    local v
    read -r _ v _ < <(conf_or UPDATE_FAILED ""; echo)
    [ "$v" = "$1" ]
}
sh_update() { # TAG: when it is taken back, the last line says why, not only that the old one runs
    local t
    (cmd_update --version "$1") && return 0
    t=$(upd_undone)
    if [ -n "$t" ] && upd_undone_is "$1"; then
        srv_state
        if [ "$ST_KIND" = err ]; then log "$t. $(tf T_network_updates_old_back "$(bin_version)")"; else log "$t. $(tf T_network_updates_old_runs "$(bin_version)")"; fi
    fi
    return 1
}
sh_finish() { update_lock || { log "$T_network_updates_other_running"; return 1; }; update_settle && health; }
sh_rollback() { # NOW BEFORE, as in the question
    update_lock || { log "$T_network_updates_other_running"; return 1; }
    rollback_ready
    case $? in 0) rollback_go "$1" "$2" ;; 2) health ;; *) return 1 ;; esac
}
scr_update_offer() { # CURRENT NEW [PUBLISHED]
    local cur=$1 new=$2 def=go many=0 t
    [ "$(fleet_count)" -lt 2 ] || many=1
    who_notices; t=$R
    while :; do
        menu_reset
        [ $many = 0 ] || menu_add net "$T_network_updates_offer_all$G_ELL" "$T_network_updates_offer_all_tells"
        menu_add go "$([ $many = 0 ] && echo "$T_network_updates_offer_go" || echo "$T_network_updates_offer_only_this")"
        menu_add notes "$T_network_what_is_new"
        menu_add no "$T_network_not_now"
        ui_menu "$(tf T_network_updates_out "$new")" "${3:+$(tf T_network_published "$(when "$3")") }$(tf T_network_updates_offer_runs "$cur")"$'\n\n'"$T_network_updates_offer_tells ${t:+$t }$(tf T_network_updates_offer_undo "$new" "$cur")" "$def" || return 0
        def=$REPLY_KEY
        case $def in
        notes)
            busy "$T_network_asking_github$G_ELL"
            mapfile -t VIEW_LINES < <(rel_notes "$new")
            [ ${#VIEW_LINES[@]} -gt 0 ] || VIEW_LINES=("$(tf T_network_no_notes "https://github.com/$REPO/releases/tag/$new")")
            ui_view "$(tf T_network_new_in "$new")"
            ;;
        net) scr_fleet_update; return 0 ;;
        go) scr_do "$(tf T_network_update_to "$new")" "$(tf T_network_updates_runs_now "$new")" sh_update "$new"; return 0 ;;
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
    local k v w lw=15
    VIEW_LINES=()
    local -A F=()
    while IFS='=' read -r k v; do F[$k]=$v; done < <(cmd_facts 2>/dev/null)
    for k in "$T_network_server_state" "$T_network_server_version" "$T_network_server_role" "$T_network_server_group" "$T_network_server_online" "$T_network_server_join_link" \
        "$T_network_server_website" "$T_network_server_disk" "$T_network_server_memory" "$T_network_server_load" "$T_network_server_clock" "$T_network_server_system" \
        "$T_network_server_settings" "$T_network_server_database" "$T_network_server_key" "$T_network_server_backups" "$T_network_server_log"; do
        vlen_ "$k"
        [ "$N" -lt $lw ] || lw=$((N + 1))
    done
    det() { [ -z "$2" ] || { row_ $lw "$1" 0 ""; VIEW_LINES+=("  ${R% }$2"); }; }
    srv_state; state_text
    VIEW_LINES+=("$C_B$T_network_server_part_server$C_0")
    det "$T_network_server_state" "$R"
    det "$T_network_server_version" "$([ -z "${F[previous_version]:-}" ] && echo "${F[version]:-?}" || tf T_network_server_version_kept "${F[version]:-?}" "${F[previous_version]}")"
    det "$T_network_server_role" "$([ "${F[role]:-all}" = all ] && echo "$T_network_server_role_all" || tf T_network_server_role_part "${F[role]}")"
    if [ -n "${F[cluster_id]:-}" ]; then
        if [ "${F[cluster_writable]:-}" = true ]; then det "$T_network_server_group" "$(tf T_network_server_group_works "${F[cluster_id]}" "${F[cluster_node]}" "${F[cluster_leader]:-?}")"
        else det "$T_network_server_group" "$(tf T_network_server_group_cut "${F[cluster_id]}" "${F[cluster_node]}" "${F[cluster_leader]:-?}" "$C_ERR" "$C_0")"; fi
        det "" "$(tf T_network_server_group_level "${F[cluster_level]:-?}" "${F[compat]:-1}")"
        [ -z "${F[cluster_halted]:-}" ] || det "" "$C_ERR$(tf T_network_server_group_halted "${F[cluster_halted]}")$C_0"
    fi
    det "$T_network_server_online" "${F[fsd_clients]:-0}"
    det "$T_network_server_join_link" "${F[join_link]:-}"
    det "$T_network_server_website" "$(web_addr || echo "$T_network_server_website_none")"
    VIEW_LINES+=("" "$C_B$T_network_server_part_machine$C_0")
    mb_ "${F[disk_free_mb]:-0}"; det "$T_network_server_disk" "$R"
    mb_ "${F[mem_free_mb]:-0}"; det "$T_network_server_memory" "$R"
    w=$(nproc 2>/dev/null)
    det "$T_network_server_load" "$(tn T_network_server_load_of "${w:-0}" "${F[load]:-?}" "${w:-?}")"
    w=$(when "$(now)")
    case ${F[clock_synced]:-} in yes) w=$(tf T_network_server_clock_set "$w") ;; no) w=$(tf T_network_server_clock_not_set "$w" "$C_WARN" "$C_0") ;; esac
    det "$T_network_server_clock" "$w"
    det "$T_network_server_system" "${F[os]:-?}, ${F[arch]:-?}, $(hostname)"
    VIEW_LINES+=("" "$C_B$T_network_server_part_files$C_0")
    det "$T_network_server_settings" "$ENVF"
    det "$T_network_server_database" "$(show_value OPENFSD_DB "$(env_or OPENFSD_DB "$DATA/openfsd.db")")"
    det "$T_network_server_key" "$(v2_key_path)"
    det "$T_network_server_backups" "$(backup_dirs | paste -sd' ' -)"
    det "$T_network_server_log" "$LOGF"
}
scr_server() {
    local def='' title=$T_network_server_title
    while :; do
        hdr_refresh
        state_text; [ "$ST_KIND" = ok ] || R="$C_WARN$G_WARN$C_0 $R"
        menu_reset
        if [ "$ST_KIND" = err ]; then
            menu_add start "$T_network_server_start"
            [ "$ST_WORD" = stopped ] || menu_add stop "$T_network_server_stop_trying" "$T_network_server_stop_trying_tells"
        else
            menu_add restart "$T_network_server_restart$G_ELL"
            menu_add stop "$T_network_server_stop$G_ELL"
        fi
        menu_add details "$T_network_server_details" "$T_network_server_details_tells"
        case $(node_role) in edge | relay) ;; *) menu_add everyone "$T_network_server_everyone$G_ELL" "$T_network_server_everyone_tells" ;; esac
        menu_add setup "$T_network_server_setup$G_ELL" "$T_network_server_setup_tells"
        R=$NOTE$R NOTE=''
        ui_menu "$title" "$R" "$def" || return
        def=$REPLY_KEY
        case $def in
        start) srv_start ;;
        restart) srv_restart ;;
        stop) if [ "$ST_KIND" = err ]; then scr_do "$T_network_server_stopping" "$T_network_server_stopped" sh_stop; else srv_stop; fi ;;
        details) busy "$T_network_server_looking$G_ELL"; scr_details_build; ui_view "$(crumb "$title" "$T_network_server_details")" scr_details_build 10 ;;
        everyone)
            need_admin "$T_network_server_everyone" || continue
            ui_confirm "$T_network_server_everyone_ask" "$T_network_server_everyone_ask_tells" no "$T_network_server_everyone" "$T_network_cancel" || continue
            if api POST /api/v1/config/resetsecretkey; then api_forget; say_ok "$T_network_server_everyone_done"; else ui_msg "$T_network_server_everyone_not_done" "$(api_err)" err; fi
            ;;
        setup) setup_console ;;
        esac
    done
}

# ---- language ----------------------------------------------------------------------------

lang_save() { # LANGUAGE, or nothing: the terminal's
    if [ "$LANG_CONF" = "$CONF" ]; then
        if [ -n "$1" ]; then upd_conf LANGUAGE "$1"; else KV_MODE=0640 as_root_kv unset "$CONF" LANGUAGE; fi
    elif [ -n "$1" ]; then mkdir -p "${LANG_CONF%/*}" && kv_set "$LANG_CONF" LANGUAGE "$1"
    else kv_unset "$LANG_CONF" LANGUAGE; fi
}
scr_language() {
    local l i=0 own
    lang_find "$(kv_get "$LANG_CONF" LANGUAGE)"
    own=$R
    lang_terminal
    menu_reset
    for l in $TEXT_LANGS; do
        [ "$l" != "$R" ] || menu_add auto "$(tf T_language_automatic "${TEXT_NAMES[i]}")" "$T_language_automatic_tells"
        i=$((i + 1))
    done
    i=0
    for l in $TEXT_LANGS; do menu_add "$l" "${TEXT_NAMES[i]}" ""; i=$((i + 1)); done
    ui_menu "$T_language_title" "$T_language_about" "${own:-auto}" || return 0
    l=$REPLY_KEY
    [ "$l" != auto ] || l=''
    lang_save "$l" || { ui_msg "$T_language_title" "$(tf T_common_not_saved "$LANG_CONF")" err; return 0; }
    if [ -n "$l" ]; then R=$l; else lang_terminal; fi
    lang_use "$R"
    ui_glyphs
    CAT_L=() # the settings' names and help are read again
    say_ok "$T_language_done"
}
home_language() { [ "$TEXT_LANGS" = "${TEXT_LANGS%% *}" ] || menu_add language "$T_language_title" "$T_language_tells"; } # else there is nothing to choose

# ---- performance: the live page ----------------------------------------------------------
#
# Three parts, joined by pipes. perf_feed runs on the server's machine (over SSH for another server) and says twice a
# second what the server and the machine count. perf_draw (awk) keeps the history and draws every view into files.
# scr_perf shows the file of the view that is wanted, so a view changes at once and a slow line never holds the keys.
PERF_EVERY=0.5
perf_get() { # URL TOKEN (it does not show in the list of programs)
    if [ -n "$2" ]; then curl -s -m 2 -w '\nhttp %{http_code}\n' -H @<(printf 'Authorization: Bearer %s\n' "$2") "$1" 2>/dev/null
    else curl -s -m 2 -w '\nhttp %{http_code}\n' "$1" 2>/dev/null; fi
}
perf_feed() { # until nobody reads it any more
    local base tok body after=0 pid='' page n=0 l st out
    local -a f
    base=$(http_base) || { echo "begin"; echo "http 0"; echo "end"; return 1; }
    tok=$(env_or OPENFSD_METRICS_TOKEN "")
    page=$(($(getconf PAGESIZE 2>/dev/null || echo 4096) / 1024))
    trap '' PIPE # a closed pipe is seen where it is written to
    while :; do
        body=$(perf_get "$base/metrics/live?after=$after" "$tok")
        case $body in *$'\ntick '*) l=${body##*$'\ntick '} after=${l%% *} ;; esac
        out="begin"$'\n'$body$'\n'
        if [ -r /proc/stat ]; then
            while read -r l; do case $l in cpu*) out+=$l$'\n' ;; *) break ;; esac; done </proc/stat
            read -r l </proc/loadavg && out+="load $l"$'\n'
            f=(0 0)
            while read -r l st _; do case $l in MemTotal:) f[0]=$st ;; MemAvailable:) f[1]=$st; break ;; esac; done </proc/meminfo
            out+="mem ${f[*]}"$'\n'
            # its number: asked again when it is gone, and now and then
            if [ -z "$pid" ] || [ ! -d "/proc/$pid" ] || [ $((n % 60)) = 0 ]; then
                pid=$(systemctl show -p MainPID --value openfsd 2>/dev/null)
                [ "${pid:-0}" != 0 ] || pid=''
            fi
            if [ -n "$pid" ] && read -r l 2>/dev/null <"/proc/$pid/stat"; then
                read -ra f <<<"${l##*) }"
                out+="proc $pid $((f[11] + f[12])) $((f[21] * page)) ${f[17]}"$'\n'
            fi
        fi
        printf '%send\n' "$out" 2>/dev/null || return 0
        n=$((n + 1))
        sleep "$PERF_EVERY"
    done
}
perf_draw() { # DIR: the figures on standard input; "VIEW a|b" on standard output for every view that was drawn
    local awk=(awk) blocks shades sw bar track colors=0
    ! awk -W version 2>&1 </dev/null | grep mawk >/dev/null || awk=(awk -W interactive) # or it waits for a full buffer
    if [ "${G_UTF:-0}" = 1 ] && [ "${TERM:-}" != linux ]; then
        blocks='▁ ▂ ▃ ▄ ▅ ▆ ▇ █' shades='· ░ ▒ ▓ █' sw='■' bar='━' track='─'
    else blocks='_ _ - - = = # #' shades='. : + * #' sw='#' bar='=' track='-'; fi
    case $C_ACC in *'38;5;'*) colors=256 ;; ?*) colors=16 ;; esac
    export "${!T_perf_@}" T_common_seconds T_common_minutes TEXT_PLURAL # (it runs in a pipe, so nobody else gets them)
    LC_ALL=C PERF_DIR=$1 PERF_UTF=${G_UTF:-0} PERF_EVERY=$PERF_EVERY PERF_COLORS=$colors PERF_BLOCKS=$blocks PERF_SHADES=$shades \
        PERF_SWATCH=$sw PERF_BAR=$bar PERF_TRACK=$track PERF_C_0=$C_0 PERF_C_B=$C_B PERF_C_D=$C_D PERF_C_ACC=$C_ACC PERF_C_SEL=$C_SEL \
        PERF_C_OK=$C_OK PERF_C_WARN=$C_WARN PERF_C_ERR=$C_ERR PERF_G_OK=$G_OK PERF_G_WARN=$G_WARN PERF_G_NO=$G_NO \
        exec "${awk[@]}" -f <(perf_awk)
}
perf_can() { # [NAME]: has it such a page? If not: why, in PERF_NO
    local can
    PERF_NO=''
    if [ -z "${1:-}" ]; then
        case $(node_role) in relay) PERF_NO=$T_perf_no_relay ;; esac
        ! is_witness || PERF_NO=$T_perf_no_witness
        [ -n "$PERF_NO" ] || [ -n "$(http_addr)" ] || PERF_NO=$T_perf_no_website
        [ -z "$PERF_NO" ]
        return
    fi
    case $(fleet_field "$1" 3):$(fleet_field "$1" 8) in relay:* | *:witness) PERF_NO=$(tf T_perf_no_clients "$1"); return 1 ;; esac
    can=$(fleet_fact "$1" ctl_can)
    [ -n "$can" ] || can=$(node_ctl "$1" facts 2>/dev/null </dev/null | sed -n 's/^ctl_can=//p')
    list_has "${can// /,}" perf-feed && return 0
    PERF_NO=$(tf T_perf_no_answer "$1")
    return 1
}
perf_source() { if [ -z "$1" ]; then perf_feed; else node_ctl "$1" perf-feed; fi; } # NAME
perf_open() { # NAME: starts the feed and the drawing. PERF_FD says what was drawn; PERF_PID is the first of them
    rm -f "$PERF_DIR"/v* "$PERF_DIR/err"
    PERF_FLIP=()
    exec {PERF_FD}< <(perf_source "$1" 2>"$PERF_DIR/err" </dev/null | perf_draw "$PERF_DIR" 2>>"$PERF_DIR/err")
    PERF_PID=$!
}
perf_close() {
    [ -n "${PERF_FD:-}" ] || return 0
    exec {PERF_FD}<&-
    kill "$PERF_PID" 2>/dev/null
    PERF_FD=''
}
perf_want() { printf '%s %s %s %s\n' "$W" "$UI_AVAIL" "$view" "$step" >"$PERF_DIR/ctl.new" && mv -f "$PERF_DIR/ctl.new" "$PERF_DIR/ctl"; }
perf_help() { # -> VIEW_LINES, as wide as the window is now
    local url
    local -a WRAP
    ui_size
    tf_ T_perf_help_source_is "$(http_base 2>/dev/null)/metrics/live"; url=$R
    VIEW_LINES=()
    set -- "$T_perf_help_tick" "$T_perf_help_tick_is" "$T_perf_help_thread" "$T_perf_help_thread_is" \
        "$T_perf_help_work" "$T_perf_help_work_is" "$T_perf_help_graphs" "$T_perf_help_graphs_is" \
        "$T_perf_help_took" "$T_perf_help_took_is" "$T_perf_help_voice" "$T_perf_help_voice_is" "$T_perf_help_source" "$url"
    while [ $# -gt 0 ]; do wrap_ $((W > 100 ? 100 : W)) "$2"; VIEW_LINES+=("$C_B$1$C_0" "${WRAP[@]}" ""); shift 2; done
}
scr_perf() { # [NAME]: how a server does, live; without a name the one on this machine
    local name=${1:-} view=1 step=1 paused=0 dirty=1 title v f gone=0 again=0 i
    local UI_MAXW=240 # this page uses all of a wide window
    local -a PERF_FLIP=()
    run_dir
    PERF_DIR=$(mktemp -d "$RUN/perf.XXXXXX") || return
    if [ -n "$name" ]; then title=$(crumb "$T_network_title" "$name" "$T_perf_title"); else title=$T_perf_title; fi
    UI_RESIZED=1
    ui_size
    body_
    UI_TITLE=$title
    busy "$T_perf_busy$G_ELL"
    perf_want
    perf_open "$name"
    while :; do
        # what was drawn since the last look
        while [ $gone = 0 ] && read -t 0 -u "$PERF_FD"; do
            if ! read -r -t 2 -u "$PERF_FD" v f; then gone=1 again=$((SECONDS + 3)) dirty=1; break; fi
            [ $paused = 0 ] || continue
            PERF_FLIP[v]=$f
            [ "$v" != "$view" ] || dirty=1
        done
        if [ $gone = 1 ] && [ $SECONDS -ge $again ]; then perf_close; perf_open "$name"; gone=0; fi
        if [ "$UI_RESIZED" = 1 ]; then ui_size; body_; perf_want; dirty=1; fi
        if [ $dirty = 1 ] && ! ui_behind; then
            dirty=0
            f=$PERF_DIR/p$view
            [ $paused = 1 ] || f=$PERF_DIR/v$view.${PERF_FLIP[view]:-}
            if [ $gone = 1 ]; then
                v=$(tail -n 1 "$PERF_DIR/err" 2>/dev/null)
                if [ -n "$v" ]; then tf_ T_perf_stopped_why "${v%.}"; else R=$T_perf_stopped; fi
                wrap_ $((W - 2)) "$R$G_ELL"
                UI_BODY=("$C_ERR$G_NO$C_0 ${WRAP[0]}" "${WRAP[@]:1}")
            elif [ -s "$f" ]; then mapfile -t UI_BODY <"$f"; fi
            UI_TITLE=$title
            UI_HINT="$T_perf_keys_view  $([ $paused = 1 ] && echo "$T_perf_keys_go_on" || echo "$T_perf_keys_pause")  $T_perf_keys_time  $T_perf_keys_help  $T_common_hint_back"
            if [ $paused = 1 ]; then UI_STEP="$C_WARN$T_perf_paused$C_0"; else UI_STEP="$C_OK$G_DOT$C_0$C_D $T_perf_live"; fi
            ui_draw
        fi
        ui_key 0.1 || continue
        i=$view
        case $KEY in
        [1-6]) view=$KEY ;;
        tab | right | down | l | j) view=$((view % 6 + 1)) ;;
        left | up | h | k) view=$(((view + 4) % 6 + 1)) ;;
        space | p)
            paused=$((1 - paused)) dirty=1
            [ $paused = 0 ] || for v in 1 2 3 4 5 6; do cp -f "$PERF_DIR/v$v.${PERF_FLIP[v]:-}" "$PERF_DIR/p$v" 2>/dev/null; done
            ;;
        + | =) case $step in 60) step=20 ;; 20) step=6 ;; 6) step=2 ;; *) step=1 ;; esac; perf_want ;;
        - | _) case $step in 1) step=2 ;; 2) step=6 ;; 6) step=20 ;; *) step=60 ;; esac; perf_want ;;
        '?') perf_help; UI_STEP=''; ui_view "$(crumb "$title" "$T_perf_help_title")"; UI_RESIZED=1; continue ;; # (KEY is what closed it)
        resize) dirty=1 ;;
        esac
        case $KEY in esc | q) break ;; esac
        [ "$view" = "$i" ] || { dirty=1; perf_want; }
    done
    UI_STEP=''
    perf_close
    rm -rf "$PERF_DIR"
    UI_RESIZED=1 # back to the usual width
}
cmd_performance() { # [SERVER]
    [ $# -le 1 ] || bad_use "$T_perf_one_server"
    case ${1:-} in -*) bad_use "$(tf T_cli_unknown_option "$1")" ;; esac
    if [ -n "${1:-}" ] && [ "$1" != "$(fleet_self)" ]; then
        [ -n "$(fleet_field "$1" 1)" ] || wrong "$(tf T_perf_no_such_server "$1")"
        perf_can "$1" || die "$PERF_NO"
    else
        set --
        perf_can || die "$PERF_NO"
    fi
    ui_open || die "$(tf T_perf_needs_terminal "$(http_base)/metrics")"
    ui_start
    scr_perf "$@"
    ui_stop
}
perf_awk() { # the program of perf_draw
    cat <<'PERFAWK'
# Reads what perf_feed says, keeps the history and draws the views: view N goes to the file vN.a or vN.b in PERF_DIR,
# never the one that was named last, and then "N a" or "N b" is said on standard output. In PERF_DIR/ctl is what the
# screen wants: columns, rows, view, samples per column. Bytes, not characters (LC_ALL=C): vis() counts columns.
function env(n) { return ENVIRON["PERF_" n] }
function sp(n) { return n > 0 ? sprintf("%" n "s", "") : "" }
function rep(s, n,   r) { r = ""; while (n-- > 0) r = r s; return r }
function vis(s) { gsub(/\033\[[0-9;]*m/, "", s); if (UTF) gsub(/[\200-\277]/, "", s); return length(s) }
function fit(s, w,   n) {
    n = vis(s)
    if (n <= w) return s sp(w - n)
    gsub(/\033\[[0-9;]*m/, "", s)
    if (length(s) != vis(s)) gsub(/[\200-\377]+/, "*", s)
    return substr(s, 1, w > 0 ? w : 0)
}
function lfit(s, w,   n) { n = vis(s); return n < w ? sp(w - n) s : fit(s, w) }
# ---- texts: T_perf_... of install.sh, as its tf and tn make them ----
function tx(n) { return ENVIRON[n] }
function tf(n, a, b, c,   s, r, i, k, o, A) {
    s = ENVIRON[n]; A[1] = a; A[2] = b; A[3] = c; r = ""; k = 0
    split(ENVIRON[n "_o"], o, " ") # a translation with its arguments in another order
    while ((i = index(s, "%")) > 0) {
        r = r substr(s, 1, i - 1)
        if (substr(s, i + 1, 1) == "%") r = r "%"
        else { k++; r = r A[k in o ? o[k] : k] }
        s = substr(s, i + 2)
    }
    return r s
}
function tn(n, x, a, b) { return tf(n (PLURAL == "one_other" && x == 1 ? "_one" : "_other"), a, b) }
function max(a, b) { return a > b ? a : b }
function min(a, b) { return a < b ? a : b }

# ---- numbers as people read them ----
function num(x,   s, r) {
    if (x == "") return "-"
    if (x >= 999999.5) return sprintf("%.1f M", x / 1000000)
    if (x > 0 && x < 9.95) { s = sprintf("%.1f", x); sub(/\.0$/, "", s); return s }
    s = sprintf("%d", x + 0.5); r = ""
    while (length(s) > 3) { r = "," substr(s, length(s) - 2) r; s = substr(s, 1, length(s) - 3) }
    return s r
}
function count(x,   s) { s = num(int(x + 0.5)); return s }
function ms(x) { return x == "" ? "-" : (x < 9.995 ? sprintf("%.2f ms", x) : x < 99.95 ? sprintf("%.1f ms", x) : num(x) " ms") }
function pct(x) { return x == "" ? "-" : (x > 0 && x < 9.95 ? sprintf("%.1f %%", x) : sprintf("%d %%", x + 0.5)) }
function bits(x) { return x == "" ? "-" : (x >= 1e9 ? sprintf("%.1f Gbit/s", x / 1e9) : x >= 9.95e6 ? sprintf("%d Mbit/s", x / 1e6 + 0.5) : x >= 1e6 ? sprintf("%.1f Mbit/s", x / 1e6) : sprintf("%d kbit/s", x / 1e3 + 0.5)) }
function mb(x) { return x == "" ? "-" : (x >= 10239.5 ? sprintf("%d GB", x / 1024 + 0.5) : x >= 1024 ? sprintf("%.1f GB", x / 1024) : sprintf("%d MB", x + 0.5)) }
function show(k, x) { return k == "ms" ? ms(x) : k == "%" ? pct(x) : k == "b" ? bits(x) : k == "mb" ? mb(x) : num(x) }
function scale(k, x) { # the number at the top of a graph: it is a round one
    if (k == "ms") return (x + 0) " ms"
    if (k == "%") return x " %"
    if (k == "b") return x >= 1e9 ? x / 1e9 " Gbit" : x >= 1e6 ? x / 1e6 " Mbit" : x / 1e3 " kbit"
    if (k == "mb") return x >= 1024 ? int(x / 102.4 + 0.5) / 10 " GB" : x " MB"
    return x < 1 ? x : num(x)
}
function nice(x, least,   e) { # the next of 1, 2, 5, 10...
    if (x < least) x = least
    e = 1
    while (e * 10 <= x) e *= 10
    while (e > x) e /= 10
    return x <= e * 1.0001 ? e : x <= e * 2.0001 ? e * 2 : x <= e * 5.0001 ? e * 5 : e * 10
}

# ---- drawing: cells of one row, a colour is only said when it changes ----
function cell(st, ch) { if (st != CUR) { OUT = OUT (CUR != "" ? C0 : "") st; CUR = st } OUT = OUT ch }
function row(   r) { r = OUT (CUR != "" ? C0 : ""); OUT = CUR = ""; return r }
function add(s) { if (NL < H) L[++NL] = s }
function gap() { if (ROOMY && NL < H) L[++NL] = "" }
function swatch(p) { return PC[p] SW C0 }
# A graph of a series, a column per STEP samples, the newest on the right: solid up to the average, pale up to the
# highest. Rows G[1..h], each w wide. hi: the series of the highest ("": the same).
function area(name, hi, w, h, top,   c, r, i, a, b, x, n, s, upto, first, base, z) {
    upto = int(NS / STEP)
    for (c = 1; c <= w; c++) {
        first = (upto - w + c) * STEP
        s = n = 0; b = -1
        for (i = first; i < first + STEP; i++) {
            if (i < 1 || i > NS || i <= NS - HN) continue
            x = V[name, i % HN]
            if (x == "") continue
            s += x; n++
            if (hi != "") x = V[hi, i % HN]
            if (x > b) b = x
        }
        GA[c] = n ? s / n / top * h * 8 : -1
        GB[c] = b / top * h * 8
        if (n && s > 0 && GA[c] < 1) GA[c] = 1
        if (n && GB[c] < GA[c]) GB[c] = GA[c]
    }
    for (r = 1; r <= h; r++) {
        base = (h - r) * 8
        for (c = 1; c <= w; c++) {
            if (GA[c] < 0) { cell("", " "); continue }
            a = int(GA[c] - base + 0.5); b = int(GB[c] - base + 0.5)
            if (a >= 8) cell(CA, BL[8])
            else if (b <= 0 && a <= 0) { if (r == h) cell(CD, BL[1]); else cell("", " ") }
            else if (a <= 0) cell(CP, BL[b > 8 ? 8 : b])
            else if (b > a && BG && b >= 8) cell(CA BGP, BL[a])
            else cell(CA, BL[a])
        }
        G[r] = row()
    }
}
# Columns made of parts, one on the other. SK[c, p], p = 1..PN: the parts of column c; -1 in SK[c, 1]: no such column.
function stack(w, h, top,   c, r, p, base, sum, z, n, m, one, two, lg, sm, lo) {
    for (c = 1; c <= w; c++) {
        SE[c, 0] = 0; sum = 0
        for (p = 1; p <= PN; p++) { sum += SK[c, p]; SE[c, p] = int(sum / top * h * 8 + 0.5) }
        if (sum > 0 && SE[c, PN] == 0) { SE[c, PN] = 1 }
    }
    for (r = 1; r <= h; r++) {
        base = (h - r) * 8
        for (c = 1; c <= w; c++) {
            if (SK[c, 1] < 0) { cell("", " "); continue }
            if (SE[c, PN] <= base) { if (r == h) cell(CD, BL[1]); else cell("", " "); continue }
            # A cell has two colours at most: those of the two parts with the most of it. Where the column ends in
            # this cell only one, as the rest of it is empty.
            n = min(8, SE[c, PN] - base); one = two = lg = sm = 0
            for (p = 1; p <= PN; p++) {
                m = min(8, SE[c, p] - base) - max(0, SE[c, p - 1] - base)
                if (m <= 0) continue
                if (m > lg) { two = one; sm = lg; one = p; lg = m }
                else if (m > sm) { two = p; sm = m }
            }
            if (!PARTS) cell(CA, BL[n])
            else if (n < 8 || !two) cell(PC[one], BL[n])
            else { lo = min(one, two); z = max(1, min(7, SE[c, lo] - base)); cell(PC[lo] PB[one + two - lo], BL[z]) }
        }
        G[r] = row()
    }
}
# A line of w cells divided among n shares F[1..n] (together at most 1); the rest is a pale track.
function meter(w, n,   i, c, e, k, r) {
    k = e = 0
    for (i = 1; i <= n; i++) {
        e += F[i]
        c = int(e * w + 0.5)
        if (F[i] > 0 && c == k && k < w && e * w - k > 0.2) c++
        if (c > w) c = w
        if (c > k) cell(FC[i], rep(BAR, c - k))
        if (c > k) k = c
    }
    if (k < w) cell(CD, rep(TRACK, w - k))
    return row()
}
# A graph with its words on the left and its scale on the right, as h lines of BLK k. Every line is w wide.
function strip(k, w, h, name, kind, ser, hi, least, sub1, sub2, fixed,   lw, rw, gw, top, r, l) {
    lw = w < 60 ? 22 : 25; rw = w < 50 ? 0 : 9; gw = w - lw - 2 - rw
    top = fixed ? fixed : nice(peak(hi != "" ? hi : ser, gw * STEP) * 1.02, least)
    area(ser, hi, gw, h, top)
    for (r = 1; r <= h; r++) {
        l = ""
        if (r == 1) { l = show(kind, last(ser)); l = CB fit(name, lw - vis(l) - 1) C0 " " CB l C0 }
        else if (r == 2) l = CD lfit(sub1, lw) C0
        else if (r == 3) l = CD lfit(sub2, lw) C0
        BLK[k, r] = fit(l, lw) "  " G[r] (rw ? " " CD fit(r == 1 ? scale(kind, top) : r == h ? "0" : "", rw - 1) C0 : "")
    }
}
# Strips 1..n of h lines in cols columns of width cw, and under them the time.
function tall(k) { return PLH + (int((k - 1) / PLC) < PLX) }
function place(n, cols, cw, space,   i, c, r, s) {
    for (i = 1; i <= n; i += cols) {
        for (r = 1; r <= tall(i); r++) {
            s = BLK[i, r]
            for (c = 1; c < cols; c++) s = s "    " (i + c <= n ? BLK[i + c, r] : "")
            add(s)
        }
        if (space && i + cols <= n) add("")
    }
    s = ruler(cw)
    if (cols == 2) s = s "    " s
    add(s)
}
function span(s) { return s < 120 ? tf("T_common_seconds", s) : tf("T_common_minutes", int(s / 60 + 0.5)) }
function ends(gw, s,   a, b) { # under a graph of gw columns: when its left end was, s seconds ago
    a = tf("T_perf_ago", span(int(s + 0.5))); b = tx("T_perf_now")
    return a sp(gw - vis(a) - vis(b)) b
}
function ruler(w,   lw, rw, gw) { # what the left and right ends of a strip's graph are
    lw = w < 60 ? 22 : 25; rw = w < 50 ? 0 : 9; gw = w - lw - 2 - rw
    return CD sp(lw + 2) ends(gw, gw * STEP * EVERY) sp(rw) C0
}
# How many strips of the n fit, in how many columns and how high: PLN PLC PLW PLH PLS
function plan(n, rows,   per) {
    PLC = W >= 136 && n > 1 ? 2 : 1
    PLW = PLC == 2 ? int((W - 4) / 2) : W
    rows -= 1 # the time
    per = int((n + PLC - 1) / PLC)
    while (per > 1 && per * 2 > rows) per--
    PLS = rows >= per * 4 - 1
    PLH = int((rows - (PLS ? per - 1 : 0)) / per)
    if (PLH < 1) PLH = 1
    PLX = rows - (PLS ? per - 1 : 0) - per * PLH
    if (PLH >= 12) { PLH = 12; PLX = 0 }
    PLN = min(n, per * PLC)
}

# ---- history ----
function put(name, v) { V[name, NS % HN] = v }
function last(name) { return V[name, NS % HN] }
function peak(name, n,   i, m, x) { m = 0; for (i = max(1, NS - n + 1); i <= NS; i++) { x = V[name, i % HN]; if (x > m) m = x } return m }
function mean(name, n,   i, s, k, x) { s = k = 0; for (i = max(1, NS - n + 1); i <= NS; i++) { x = V[name, i % HN]; if (x != "") { s += x; k++ } } return k ? s / k : "" }
function total(name, n,   i, s) { s = 0; for (i = max(1, NS - n + 1); i <= NS; i++) s += V[name, i % HN]; return s }
function has(k) { return k in M }
function rate(k) { return DT > 0 && k in M && k in P && M[k] >= P[k] ? (M[k] - P[k]) / DT : "" }
function delta(k) { return k in M && k in P && M[k] > P[k] ? M[k] - P[k] : 0 }

# How long ticks take, as a histogram with steps of 4 % over the last TW ticks: any share of them is read from it.
function bin(us) { return us < 1 ? 0 : int(log(us) / LSTEP) }
function tick(   i, p, o, b) {
    if ($2 + 0 <= TL) return
    TL = $2 + 0; NT++
    i = NT % TN
    if (NT > TW) { o = (NT - TW) % TN; HB[bin(T[o, "t"])]--; if (T[o, "l"] > LATE) HL-- }
    T[i, "t"] = $6; T[i, "l"] = $5; T[i, "w"] = $4
    HB[bin($6)]++
    if ($5 > LATE) HL++
    for (p = 1; p <= PN; p++) T[i, p] = 0
    for (p = 10; p <= NF; p++) if ((o = TP[p - 9]) > 0) T[i, o] += $p
    # of this sample
    SN++; SS += $6; if ($6 > SM) SM = $6
    if ($5 > SLM) SLM = $5
    if ($9 > SVW) SVW = $9
    b = $6 / 1000
    for (p = 1; p < HR && b < HE[p]; p++);
    SH[p]++
}
function share(q,   n, i, c) { # the time that q of the ticks are under, ms
    n = min(NT, TW)
    if (!n) return ""
    c = 0
    for (i = 0; i <= 420; i++) { c += HB[i]; if (c >= q * n) return exp((i + 1) * LSTEP) / 1000 }
    return ""
}

# ---- a sample is complete ----
function sample(   k, p, sum, d, i, n, tot, idle) {
    NS++
    UP = CODE == 200
    if (UP) {
        if (has("now_us")) {
            DT = ("now_us" in P) && P["process_start_time_seconds"] == M["process_start_time_seconds"] ? (M["now_us"] - P["now_us"]) / 1e6 : 0
            if (DT < 0) DT = 0
        }
        sum = 0
        for (i = 1; i <= NP; i++) { X[i] = delta("openfsd_loop_seconds_total{part=\"" PK[i] "\"}"); sum += X[i] }
        d = delta("openfsd_loop_seconds_total{part=\"wait\"}"); sum += d
        if (DT > 0 && sum > 0) {
            for (i = 1; i <= NP; i++) put("p" i, X[i] / sum * 100)
            put("busy", 100 - d / sum * 100)
            put("loops", rate("openfsd_loop_passes_total"))
        }
        PERIOD = has("openfsd_v2_tick_period_seconds") ? M["openfsd_v2_tick_period_seconds"] * 1000 : 0
        put("tick", SN ? SS / SN / 1000 : ""); put("tickmax", SN ? SM / 1000 : "")
        put("late", SN ? SLM / 1000 : ""); put("vwait", SN ? SVW / 1000 : "")
        for (i = 1; i <= HR; i++) put("h" i, SN ? SH[i] / SN : "")
        put("skipped", delta("openfsd_v2_ticks_skipped_total"))
        if (has("openfsd_v2_connections")) put("clients", M["openfsd_v2_sessions{role=\"pilot\"}"] + M["openfsd_v2_sessions{role=\"atc\"}"] + M["openfsd_v2_sessions{role=\"observer\"}"])
        put("pin", rate("openfsd_v2_received_packets_total")); put("pout", rate("openfsd_v2_sent_packets_total"))
        put("bin", (k = rate("openfsd_v2_received_bytes_total")) == "" ? "" : k * 8); put("bout", (k = rate("openfsd_v2_sent_bytes_total")) == "" ? "" : k * 8)
        put("sin", rate("openfsd_v2_states_received_total")); put("sout", rate("openfsd_v2_state_records_sent_total"))
        put("min", rate("openfsd_v2_messages_received_total")); put("mout", rate("openfsd_v2_messages_sent_total"))
        VOICE = M["openfsd_v2_voice_enabled"] + 0
        put("talk", M["openfsd_v2_voice_transmitting"]); put("vin", rate("openfsd_v2_voice_received_datagrams_total")); put("vout", rate("openfsd_v2_voice_sent_datagrams_total"))
        put("http", rate("openfsd_http_connections_accepted_total"))
        put("queue", M["openfsd_worker_queue_depth"])
        n = delta("openfsd_store_latency_seconds_count")
        if (n) STORE = delta("openfsd_store_latency_seconds_sum") / n * 1000
        for (i = 1; i <= NLOSS; i++) put("x" i, delta(LK[i]))
        for (i = 1; i <= NDROP; i++) put("d" i, delta("openfsd_v2_voice_dropped_total{reason=\"" DK[i] "\"}"))
        k = 0
        for (i = 1; i <= NHS; i++) k += delta(HK[i])
        put("hs", k)
        for (k in M) P[k] = M[k]
        STARTED = 1
    } else {
        for (i in BLANK) put(i, "")
        for (i = 1; i <= NP; i++) put("p" i, "")
        for (i = 1; i <= HR; i++) put("h" i, "")
        for (i = 1; i <= NLOSS; i++) put("x" i, "")
        for (i = 1; i <= NDROP; i++) put("d" i, "")
        delete P["now_us"]
    }
    # the machine
    NC = 0
    for (i = 0; ("cpu" i) in Q; i++) {
        NC++
        tot = Q["cpu" i, "t"] - QP["cpu" i, "t"]; idle = Q["cpu" i, "i"] - QP["cpu" i, "i"]
        CORE[NC] = tot > 0 ? 100 - idle / tot * 100 : 0
        if (CORE[NC] < 0) CORE[NC] = 0
    }
    tot = Q["cpu", "t"] - QP["cpu", "t"]; idle = Q["cpu", "i"] - QP["cpu", "i"]
    put("cpuall", NC && tot > 0 && (("cpu", "t") in QP) ? 100 - idle / tot * 100 : "")
    put("steal", NC && tot > 0 && (("cpu", "t") in QP) ? (Q["cpu", "s"] - QP["cpu", "s"]) / tot * 100 : "")
    put("cpu", NC && tot > 0 && Q["pid"] != "" && Q["pid"] == QP["pid"] ? max(0, (Q["proc"] - QP["proc"]) / (tot / NC) * 100) : "")
    put("rss", Q["pid"] != "" ? Q["rss"] / 1024 : "")
    put("memused", Q["memtotal"] ? (Q["memtotal"] - Q["memfree"]) / 1024 : "")
    for (k in Q) QP[k] = Q[k]
}

# ---- the words at the top of every view ----
function tabs(v,   i, s, n, long) {
    n = 0
    for (i = 1; i <= NV; i++) n += vis(VN[i]) + 5
    long = n <= W
    for (i = 1; i <= NV; i++) {
        if (i == v) s = s (CSEL != "" ? CSEL " " i " " VN[i] " " C0 : "[" i " " VN[i] "]")
        else s = s " " CD i C0 (long ? " " VN[i] : "") " "
        s = s (long ? " " : "")
    }
    add(s)
}
# How it is, in one sentence. KIND ok, warn, err.
function verdict(   n, q, b, r, k) {
    n = int(10 / EVERY)
    if (!UP) { KIND = "err"; return CODE == 404 ? tx("T_perf_old") : CODE == 401 || CODE == 403 ? tx("T_perf_refused") : STARTED ? tx("T_perf_silent_before") : tx("T_perf_silent") }
    b = mean("busy", n); k = mean("tick", n) # none: nobody is connected, so there are no ticks
    if (PERIOD && k != "") {
        q = share(0.99); r = total("skipped", n)
        if (r > 0) { KIND = "err"; return tn("T_perf_behind", r, count(r)) }
        if (q > PERIOD) { KIND = "err"; return tf("T_perf_slow", ms(PERIOD)) }
        if (q > PERIOD / 2) { KIND = "warn"; return tf("T_perf_nearly", pct(q / PERIOD * 100)) }
    }
    if (M["openfsd_overloaded"] > 0) { KIND = "warn"; return tx("T_perf_overloaded") }
    if (b != "" && b > 80) { KIND = "warn"; return tf("T_perf_limit_near", pct(b)) }
    if (VOICE && peak("vwait", n) > 60) { KIND = "warn"; return tf("T_perf_voice_waits", ms(peak("vwait", n))) }
    KIND = "ok"
    if (b == "") return tx("T_perf_first")
    if (W < 60 || H < 10) return tf("T_perf_well_busy", pct(b))
    if (PERIOD && k != "") return tf("T_perf_well_ticks", ms(k), ms(PERIOD), pct(100 - b))
    return tf("T_perf_well", pct(100 - b))
}
function icon(k) { return k == "ok" ? COK GOK C0 : k == "warn" ? CWARN GWARN C0 : CERR GNO C0 }
function say(s,   w, line, n, a, i) { # an icon and a sentence, on as many lines as it needs
    s = verdict(); n = split(s, a, " "); line = ""; w = 0
    for (i = 1; i <= n; i++) {
        if (vis(line) + vis(a[i]) + 1 > W - 2) { add((w++ ? "  " : icon(KIND) " ") line); line = "" }
        line = line (line == "" ? "" : " ") a[i]
    }
    add((w ? "  " : icon(KIND) " ") line)
}
function text(s, st,   n, a, i, line) { # words over as many lines as they need
    n = split(s, a, " "); line = ""
    for (i = 1; i <= n; i++) {
        if (vis(line) + vis(a[i]) + 1 > W) { add(st line C0); line = "" }
        line = line (line == "" ? "" : " ") a[i]
    }
    add(st line C0)
}
function note(mark, s,   n, a, i, line, w) { # the same, for under the graphs: kept until they are laid out
    n = split(s, a, " "); line = ""; w = 0
    for (i = 1; i <= n; i++) {
        if (vis(line) + vis(a[i]) + 1 > W - 2) { ND[++NN] = (w++ ? "  " : mark " ") line; line = "" }
        line = line (line == "" ? "" : " ") a[i]
    }
    ND[++NN] = (w ? "  " : mark " ") line
}
function notes(   i) { for (i = 1; i <= NN; i++) add(ND[i]) }
function head(v) { NL = NN = 0; ROOMY = H >= 17; tabs(v); gap() }
function begun() { return STARTED && NS > 1 }

# ---- the views ----
function overview(   n, k, l) {
    head(1); say(); gap()
    if (!begun()) return
    n = 0
    if (PERIOD) O[++n] = "tick"
    O[++n] = "busy"
    if (PERIOD) O[++n] = "clients"
    if (NC) O[++n] = "cpu"
    if (PERIOD) { O[++n] = "pout"; O[++n] = "pin" }
    if (VOICE) O[++n] = "vwait"
    if (NC) O[++n] = "rss"
    plan(n, H - NL)
    for (k = 1; k <= PLN; k++) {
        l = O[k]
        if (l == "tick") strip(k, PLW, tall(k), tx("T_perf_tick"), "ms", "tick", "tickmax", 1, W < 60 ? tf("T_perf_limit", ms(PERIOD)) : tf("T_perf_under", ms(share(0.99))), W < 60 ? "" : tf("T_perf_limit", ms(PERIOD)))
        else if (l == "busy") strip(k, PLW, tall(k), tx("T_perf_main_thread"), "%", "busy", "", 5, tf("T_perf_highest", pct(peak("busy", 120))), tx("T_perf_all_it_can"))
        else if (l == "clients") strip(k, PLW, tall(k), tx("T_perf_people"), "n", "clients", "", 5, people("T_perf_pilots", "pilot"), people("T_perf_controllers", "atc"))
        else if (l == "cpu") strip(k, PLW, tall(k), tx("T_perf_processor"), "%", "cpu", "", 10, tf("T_perf_one_core", NC), tf("T_perf_machine", pct(last("cpuall"))))
        else if (l == "pout") strip(k, PLW, tall(k), tx("T_perf_packets_out"), "n", "pout", "", 10, bits(last("bout")))
        else if (l == "pin") strip(k, PLW, tall(k), tx("T_perf_packets_in"), "n", "pin", "", 10, bits(last("bin")))
        else if (l == "vwait") strip(k, PLW, tall(k), tx("T_perf_voice_wait"), "ms", "vwait", "", 1, tf("T_perf_talking_now", count(last("talk"))), tx("T_perf_longest_here"))
        else strip(k, PLW, tall(k), tx("T_perf_memory"), "mb", "rss", "", 64, NC ? tf("T_perf_of_size", mb(Q["memtotal"] / 1024)) : "")
    }
    place(PLN, PLC, PLW, PLS)
}
function people(n, role,   x) { x = M["openfsd_v2_sessions{role=\"" role "\"}"]; return tn(n, x, count(x)) }
function join(s, t) { return s == "" ? t : vis(s) + vis(t) + 3 <= W ? s "   " t : s }
function noticks() {
    text(UP && has("openfsd_ready") ? tx("T_perf_no_ticks") : tx("T_perf_no_ticks_yet"), CD)
}
function legend(   p, n, w, in_) { # LG[1..n]: what the colours are
    if (!PARTS) return 0
    in_ = W < 60 ? 0 : 9; n = 1; LG[1] = sp(in_); w = in_
    for (p = 1; p <= PN; p++) {
        if (w + vis(PL[p]) + 2 > W) { LG[++n] = sp(in_); w = in_ }
        LG[n] = LG[n] (w > in_ ? "   " : "") swatch(p) " " PL[p]; w += vis(PL[p]) + 5
    }
    return n > 1 && H < 13 ? 0 : n
}
function ticks(   w, h, c, p, i, top, r, rows, x, n, s, m, lab, tot, a, b, k) {
    head(2)
    if (!PERIOD || !NT) { say(); gap(); noticks(); return }
    if (H >= 13) { text(tx("T_perf_ticks_about"), CD); gap() }
    w = W - 9
    rows = H - NL >= HR + 11 ? HR + 2 : 0 # the table below
    k = legend()
    h = min(24, H - NL - 3 - k - rows)
    if (h < 2) h = 2
    m = 0
    for (c = 1; c <= w; c++) {
        i = NT - w + c
        if (i < 1) { SK[c, 1] = -1; for (p = 2; p <= PN; p++) SK[c, p] = 0; continue }
        n = 0
        for (p = 1; p <= PN; p++) { SK[c, p] = T[i % TN, p] / 1000; n += SK[c, p] }
        if (n > m) m = n
    }
    top = nice(m * 1.02, 1)
    if (top > PERIOD * 0.6 && m <= PERIOD) top = PERIOD
    stack(w, h, top)
    for (r = 1; r <= h; r++) add(CD lfit(r == 1 ? scale("ms", int(top * 10 + 0.5) / 10) : r == h ? "0" : "", 8) C0 " " G[r])
    add(CD sp(9) ends(w, w * PERIOD / 1000) C0)
    for (r = 1; r <= k; r++) add(LG[r])
    if (NL + 1 < H) add("")
    n = total("skipped", 120)
    s = tf(W >= 112 ? "T_perf_typical_tick" : "T_perf_typical", CB ms(share(0.5)) C0)
    s = join(s, tf("T_perf_longest", CB ms(peak("tickmax", 120)) C0))
    x = n ? CERR GNO C0 " " tf("T_perf_left_out", count(n)) : COK GOK C0 " " tx("T_perf_none_left_out")
    if (n) { s = join(s, x); x = "" }
    s = join(s, tf("T_perf_under", CB ms(share(0.99)) C0))
    s = join(s, tf("T_perf_limit", CB ms(PERIOD) C0))
    add(x != "" ? join(s, x) : s)
    if (H - NL < HR + 2) return
    add("")
    k = W - 14 - 25
    add(CD fit(tx("T_perf_head_took"), 14) fit(tf("T_perf_head_last", span(int(k * STEP * EVERY + 0.5))), k) "  " fit(tx("T_perf_head_share"), 23) C0)
    for (r = 1; r <= HR; r++) {
        lab = r == 1 ? tf("T_perf_took_over", HE[1]) : r == HR ? tf("T_perf_took_under", HE[HR - 1]) : tf("T_perf_took_from", HE[r], HE[r - 1])
        a = 0; x = 0
        for (i = max(1, NS - 119); i <= NS; i++) if (V["h" r, i % HN] != "") { a += V["h" r, i % HN]; x++ }
        a = x ? a / x : 0
        for (c = 1; c <= k; c++) {
            b = x = 0
            for (i = (int(NS / STEP) - k + c) * STEP; i < (int(NS / STEP) - k + c + 1) * STEP; i++)
                if (i >= 1 && i <= NS && i > NS - HN && V["h" r, i % HN] != "") { b += V["h" r, i % HN]; x++ }
            if (x) b /= x
            cell(b == 0 ? "" : CA, b == 0 ? " " : HM[b < 0.1 ? 1 : b < 0.3 ? 2 : b < 0.6 ? 3 : b < 0.9 ? 4 : 5])
        }
        F[1] = a; FC[1] = CA
        add(CD fit(lab, 14) C0 row() "  " meter(14, 1) " " lfit(a > 0 && a < 0.001 ? "<0.1 %" : pct(a * 100), 8))
    }
}
function loopview(   w, p, i, k, s, n, sum, busy, h, c, r, top, m, bw, nw, a, x, kw, wide) {
    head(3)
    if (!begun() || last("busy") == "") { say(); return }
    n = int(5 / EVERY)
    busy = mean("busy", n)
    if (H >= 13) { text(tx("T_perf_work_about"), CD); gap() }
    sum = 0
    for (i = 1; i <= NP; i++) { A[i] = mean("p" i, n) + 0; sum += A[i] }
    for (p = 1; p <= PN; p++) F[p] = 0
    for (i = 1; i <= NP; i++) { p = TP2[i]; F[p] += A[i] / 100; FC[p] = PC[p] }
    s = tx("T_perf_main_thread") "  " CB pct(busy) C0
    add(s "  " meter(W - vis(s) - 2, PN))
    if (NL + 1 < H) add("")
    # a line for each part: its share of the work, how much of a second, and how that went
    wide = W >= 120
    bw = W >= 96 ? 20 : W >= 60 ? 12 : 9
    nw = W < 52 ? 16 : 22
    kw = W - 2 - nw - bw - 7 - 13 - (wide ? 40 : 0) - 2
    if (H - NL > NP) add(CD fit("  " tx("T_perf_head_work"), nw + 2) fit(tx("T_perf_head_part"), bw + 7) (W < 52 ? "" : " " lfit(tx("T_perf_head_second"), 12)) (kw > 5 ? "  " fit(tf("T_perf_head_last", span(int(kw * EVERY + 0.5))), kw) : "") C0)
    n = 0
    for (i = 1; i <= NP; i++) { x = 0; for (p = 1; p <= NP; p++) if (A[p] > A[i] || A[p] == A[i] && p < i) x++; RANK[i] = x }
    k = H - NL
    for (i = 1; i <= NP; i++) {
        if (RANK[i] >= k) continue
        p = TP2[i]
        x = sum > 0 ? A[i] / sum : 0
        F[1] = x; FC[1] = PC[p]
        s = swatch(p) " " fit(PT[i], nw) meter(bw, 1) lfit(pct(x * 100), 7) (W < 52 ? "" : " " lfit(ms(A[i] * 10), 12))
        if (kw > 5) { m = max(0.1, peak("p" i, kw)); s = s "  " spark("p" i, kw, m, PC[p]) }
        if (wide) s = s "  " CD fit(PW[i], 38) C0
        add(s)
    }
    h = min(24, H - NL - 2)
    if (h < 3) return
    add("")
    w = W - 9; m = 0
    for (c = 1; c <= w; c++) {
        for (p = 1; p <= PN; p++) SK[c, p] = 0
        a = 0
        for (i = (int(NS / STEP) - w + c) * STEP; i < (int(NS / STEP) - w + c + 1) * STEP; i++) {
            if (i < 1 || i > NS || V["busy", i % HN] == "") continue
            a++
            for (p = 1; p <= NP; p++) SK[c, TP2[p]] += V["p" p, i % HN]
        }
        if (!a) { SK[c, 1] = -1; continue }
        s = 0
        for (p = 1; p <= PN; p++) { SK[c, p] /= a; s += SK[c, p] }
        if (s > m) m = s
    }
    top = min(100, nice(m * 1.02, 2))
    stack(w, h, top)
    for (r = 1; r <= h; r++) add(CD lfit(r == 1 ? top " %" : r == h ? "0" : "", 8) C0 " " G[r])
    add(CD sp(9) ends(w, w * STEP * EVERY) C0)
}
function spark(name, w, top, st,   c, x) { # one line
    for (c = 1; c <= w; c++) {
        x = NS - w + c < 1 ? "" : V[name, (NS - w + c) % HN]
        if (x == "") cell("", " ")
        else if (x <= 0) cell(CD, BL[1])
        else { x = int(x / top * 8 + 0.5); cell(st, BL[x < 1 ? 1 : x > 8 ? 8 : x]) }
    }
    return row()
}
function traffic(   n, k, i, s) {
    head(4)
    if (!has("openfsd_v2_connections") || !begun()) { say(); if (STARTED) { gap(); text(tx("T_perf_no_traffic"), CD) } return }
    n = 8
    O[1] = "pin"; O[2] = "pout"; O[3] = "bin"; O[4] = "bout"; O[5] = "sin"; O[6] = "sout"; O[7] = "min"; O[8] = "mout"
    for (i = 1; i <= NLOSS; i++) if ((s = total("x" i, 120))) note(CWARN GWARN C0, tn(LT[i], s, CB count(s) C0))
    if (!NN) note(COK GOK C0, tx("T_perf_lost_nothing"))
    s = total("hs", 120)
    if (s) note(" ", tn("T_perf_lost_connections", s, CB count(s) C0))
    plan(n, H - NL - max(1, min(NN, int((H - NL) / 4))) - ROOMY)
    if (PLC == 1) for (i = 1; i < 8; i += 2) { s = O[i]; O[i] = O[i + 1]; O[i + 1] = s } # what goes out is more
    for (k = 1; k <= PLN; k++) {
        i = O[k]
        if (i == "pin") strip(k, PLW, tall(k), tx("T_perf_packets_in"), "n", i, "", 10, last("clients") > 0 ? tf("T_perf_each_client", num(last("pin") / last("clients"))) : "")
        else if (i == "pout") strip(k, PLW, tall(k), tx("T_perf_packets_out"), "n", i, "", 10, last("clients") > 0 ? tf("T_perf_each_client", num(last("pout") / last("clients"))) : "")
        else if (i == "bin") strip(k, PLW, tall(k), tx("T_perf_data_in"), "b", i, "", 1e4, tf("T_perf_since_start", mb(M["openfsd_v2_received_bytes_total"] / 1048576)))
        else if (i == "bout") strip(k, PLW, tall(k), tx("T_perf_data_out"), "b", i, "", 1e4, tf("T_perf_since_start", mb(M["openfsd_v2_sent_bytes_total"] / 1048576)))
        else if (i == "sin") strip(k, PLW, tall(k), tx("T_perf_positions_in"), "n", i, "", 5, tx("T_perf_from_aircraft"))
        else if (i == "sout") strip(k, PLW, tall(k), tx("T_perf_positions_out"), "n", i, "", 5, tf("T_perf_in_view", count(M["openfsd_v2_visible_pairs"])))
        else if (i == "min") strip(k, PLW, tall(k), tx("T_perf_messages_in"), "n", i, "", 5, tx("T_perf_messages_are"))
        else strip(k, PLW, tall(k), tx("T_perf_messages_out"), "n", i, "", 5, tx("T_perf_messages_are"))
    }
    place(PLN, PLC, PLW, PLS)
    gap()
    notes()
}
function voiceview(   n, k, i, s) {
    head(5)
    if (!begun()) { say(); return }
    if (!VOICE) { text(has("openfsd_v2_connections") ? tx("T_perf_voice_off") : tx("T_perf_no_voice"), CD); return }
    n = 5
    for (i = 1; i <= NDROP; i++) if ((s = total("d" i, 120))) note(CWARN GWARN C0, tn(DT2[i], s, CB count(s) C0))
    if (!NN) note(COK GOK C0, tx("T_perf_drop_none"))
    if (!M["openfsd_v2_voice_terrain"]) note(" ", tx("T_perf_no_terrain"))
    plan(n, H - NL - max(1, min(NN, int((H - NL) / 4))) - ROOMY)
    for (k = 1; k <= PLN; k++) {
        if (k == 1) strip(k, PLW, tall(k), tx("T_perf_longest_wait"), "ms", "vwait", "", 1, tx("T_perf_voice_here"))
        else if (k == 2) strip(k, PLW, tall(k), tx("T_perf_talking"), "n", "talk", "", 5, tn("T_perf_hear_them", M["openfsd_v2_voice_listeners"], count(M["openfsd_v2_voice_listeners"])), tn("T_perf_have_radio", M["openfsd_v2_voice_sessions"], count(M["openfsd_v2_voice_sessions"])))
        else if (k == 3) strip(k, PLW, tall(k), tx("T_perf_voice_out"), "n", "vout", "", 10, tf("T_perf_room_for", count(M["openfsd_v2_voice_budget_datagrams"] * 50)), "")
        else if (k == 4) strip(k, PLW, tall(k), tx("T_perf_voice_in"), "n", "vin", "", 10, tf("T_perf_transmissions", count(M["openfsd_v2_voice_transmissions_total"])))
        else strip(k, PLW, tall(k), tx("T_perf_voice_thread"), "%", "p5", "", 2, tx("T_perf_share_voice"), "")
    }
    place(PLN, PLC, PLW, PLS)
    gap()
    notes()
}
# Threads now, and at most (older servers do not say the second).
function ofmost(k) { return has(k "_max") ? tf("T_perf_of_most", count(M[k]), count(M[k "_max"])) : count(M[k]) }
function machine(   n, k, i, s, c, a, b, l, r) {
    head(6)
    if (!begun() && !NC) { say(); return }
    if (NC) {
        # every core as a small bar
        s = tx("T_perf_cores") " "
        for (i = 1; i <= NC && i <= W - 30; i++) { c = int(CORE[i] / 100 * 8 + 0.5); s = s (i > 1 && NC <= 32 ? " " : "") (CORE[i] < 2 ? CD : CA) BL[c < 1 ? 1 : c] C0 }
        add(s "  " CB pct(last("cpuall")) C0 (last("steal") > 1 ? "  " CWARN GWARN C0 " " tf("T_perf_taken", pct(last("steal"))) : ""))
        gap()
        n = 4
    } else { text(tx("T_perf_only_linux"), CD); gap(); n = 0 }
    l = H - NL >= 19 ? 7 : H - NL >= 12 ? 3 : 0
    O[1] = "cpu"; O[2] = "cpuall"; O[3] = "rss"; O[4] = "memused"
    if (n) {
        plan(n, H - NL - l)
        for (k = 1; k <= PLN; k++) {
            i = O[k]
            if (i == "cpu") strip(k, PLW, tall(k), tx("T_perf_own"), "%", i, "", 10, tf("T_perf_one_core", NC), tn("T_perf_threads", Q["threads"], Q["threads"]))
            else if (i == "cpuall") strip(k, PLW, tall(k), tx("T_perf_all_programs"), "%", i, "", 10, tx("T_perf_of_machine"), tf("T_perf_load", Q["load"]), 100)
            else if (i == "rss") strip(k, PLW, tall(k), tx("T_perf_own_memory"), "mb", i, "", 64, tf("T_perf_highest", mb(peak(i, 120))))
            else strip(k, PLW, tall(k), tx("T_perf_memory_used"), "mb", i, "", 64, tf("T_perf_of_size", mb(Q["memtotal"] / 1024)), tf("T_perf_free", mb(Q["memfree"] / 1024)), nice(1, 1) * Q["memtotal"] / 1024)
        }
        place(PLN, PLC, PLW, PLS)
        gap()
    }
    if (!STARTED) return
    r = 0
    FA[++r] = "T_perf_row_database"; FB[r] = STORE == "" ? "-" : ms(STORE)
    FA[++r] = "T_perf_row_jobs"; FB[r] = count(M["openfsd_worker_queue_depth"])
    FA[++r] = "T_perf_row_workers"; FB[r] = ofmost("openfsd_worker_threads")
    if (has("openfsd_v2_snapshot_threads")) { FA[++r] = "T_perf_row_builders"; FB[r] = ofmost("openfsd_v2_snapshot_threads") }
    if (NT) { FA[++r] = "T_perf_row_late"; FB[r] = ms(mean("late", 20)) }
    if (last("loops") != "") { FA[++r] = "T_perf_row_loops"; FB[r] = tf("T_perf_loops", num(last("loops"))) }
    FA[++r] = "T_perf_row_website"; FB[r] = count(M["openfsd_http_connections"])
    if (M["openfsd_fsd_connections"] > 0) { FA[++r] = "T_perf_row_plaintext"; FB[r] = tf("T_perf_plaintext", count(M["openfsd_fsd_connections"])) }
    if (has("openfsd_cluster_writable")) { FA[++r] = "T_perf_row_core"; FB[r] = M["openfsd_cluster_writable"] > 0 ? tx("T_perf_core_saves") : tx("T_perf_core_cannot") }
    for (i = 1; i <= r; i++) FA[i] = tx(FA[i])
    n = W >= 96 ? 2 : 1
    for (i = 1; i <= r; i++) {
        s = CD fit(FA[i], 27) C0 FB[i]
        if (n == 2 && i < r && vis(FB[i]) < 20 && vis(FB[i + 1]) < 20) {
            s = CD fit(FA[i], 27) C0 fit(FB[i], 21) CD fit(FA[i + 1], 27) C0 FB[i + 1]
            i++
        }
        if (vis(s) > W) text(FA[i] " " FB[i], ""); else add(s)
    }
}

function draw(v,   f, i) {
    if (v == 1) overview(); else if (v == 2) ticks(); else if (v == 3) loopview(); else if (v == 4) traffic(); else if (v == 5) voiceview(); else machine()
    FLIP[v] = FLIP[v] == "a" ? "b" : "a"
    f = env("DIR") "/v" v "." FLIP[v]
    printf "" > f
    for (i = 1; i <= NL; i++) print L[i] > f
    close(f)
    print v, FLIP[v]
    fflush()
}
function want(   f, s, a) {
    f = env("DIR") "/ctl"
    if ((getline s < f) > 0 && split(s, a, " ") == 4) { W = a[1]; H = a[2]; VIEW = a[3]; STEP = a[4] }
    close(f)
}

BEGIN {
    UTF = env("UTF") + 0; PLURAL = ENVIRON["TEXT_PLURAL"]; EVERY = env("EVERY") + 0; NV = 6
    C0 = env("C_0"); CB = env("C_B"); CD = env("C_D"); CA = env("C_ACC"); CSEL = env("C_SEL")
    COK = env("C_OK"); CWARN = env("C_WARN"); CERR = env("C_ERR")
    GOK = env("G_OK"); GWARN = env("G_WARN"); GNO = env("G_NO")
    split(env("BLOCKS"), BL, " "); split(env("SHADES"), HM, " ")
    SW = env("SWATCH"); BAR = env("BAR"); TRACK = env("TRACK")
    split("T_perf_view_overview T_perf_view_ticks T_perf_view_work T_perf_view_traffic T_perf_view_voice T_perf_view_machine", VN, " ")
    for (i = 1; i <= NV; i++) VN[i] = tx(VN[i])
    BG = PARTS = env("COLORS") == 256
    # The parts of the main thread's work, in the order they are stacked; the last is all the rest. These five and the
    # grey can be told from each other, two at a time, also by people who see fewer colours, on black and on white.
    PN = 6
    split("25 166 69 93 126 244", a, " ")
    for (i = 1; i <= PN; i++) { PC[i] = PARTS ? "\033[38;5;" a[i] "m" : CA; PB[i] = PARTS ? "\033[48;5;" a[i] "m" : "" }
    CP = PARTS ? "\033[38;5;67m" : CD; BGP = PARTS ? "\033[48;5;67m" : ""
    if (!PARTS && C0 == "") CP = ""
    NP = split("receive interest snapshot send voice fsd web sweatbox other", PK, " ")
    split("T_perf_part_receive T_perf_part_interest T_perf_part_snapshot T_perf_part_send T_perf_part_voice T_perf_part_fsd T_perf_part_web T_perf_part_sweatbox T_perf_part_other", PT, " ")
    split("T_perf_part_receive_is T_perf_part_interest_is T_perf_part_snapshot_is T_perf_part_send_is T_perf_part_voice_is T_perf_part_fsd_is T_perf_part_web_is T_perf_part_sweatbox_is T_perf_part_other_is", PW, " ")
    for (i = 1; i <= NP; i++) { PT[i] = tx(PT[i]); PW[i] = tx(PW[i]) }
    for (i = 1; i <= PN; i++) PL[i] = PT[i < PN ? i : NP]
    for (i = 1; i <= NP; i++) TP2[i] = i > PN - 1 ? PN : i
    HR = split("33 10 3 1 0.3 0.1 0", HE, " ")
    HN = 3700; TN = 4096; TW = 1800; LSTEP = log(1.04); LATE = 5000
    NLOSS = 0
    loss("openfsd_v2_receive_kernel_drops_total", "T_perf_lost_kernel")
    loss("openfsd_v2_states_rejected_total", "T_perf_lost_positions")
    loss("openfsd_v2_rate_limited_total", "T_perf_lost_messages")
    loss("openfsd_v2_login_failures_total", "T_perf_lost_logins")
    loss("openfsd_v2_abuse_disconnects_total", "T_perf_lost_abuse")
    loss("openfsd_fsd_output_overflows_total", "T_perf_lost_plaintext")
    NHS = 0
    HK[++NHS] = "openfsd_v2_handshakes_shed_total"
    HK[++NHS] = "openfsd_v2_handshakes_dropped_total{reason=\"address_rate\"}"
    HK[++NHS] = "openfsd_v2_handshakes_dropped_total{reason=\"limit\"}"
    NDROP = split("overload budget late old path socket cut rate stale refused muted malformed closed", DK, " ")
    split("T_perf_drop_overload T_perf_drop_budget T_perf_drop_late T_perf_drop_old T_perf_drop_path T_perf_drop_socket T_perf_drop_cut T_perf_drop_rate T_perf_drop_stale T_perf_drop_refused T_perf_drop_muted T_perf_drop_malformed T_perf_drop_closed", DT2, " ")
    n = split("busy loops tick tickmax late vwait skipped clients pin pout bin bout sin sout min mout talk vin vout http queue hs", a, " ")
    for (i = 1; i <= n; i++) BLANK[a[i]] = 1
    W = 76; H = 17; VIEW = 1; STEP = 1; NEXT = 0
}
function loss(k, t) { LK[++NLOSS] = k; LT[NLOSS] = t }

/^openfsd_/ { v = $NF; k = $0; sub(/ [^ ]*$/, "", k); M[k] = v; next }
$1 == "tick" { tick(); next }
$1 == "tick_parts" { for (i = 2; i <= NF; i++) { TP[i - 1] = $i == "wait" ? 0 : PN; for (j = 1; j < PN; j++) if (PK[j] == $i) TP[i - 1] = j } next }
$1 == "now_us" || $1 == "process_start_time_seconds" {
    # a server that started again counts from the beginning
    if ($1 == "process_start_time_seconds" && ($1 in M) && M[$1] != $2) TL = 0
    M[$1] = $2; next
}
$1 == "begin" { for (k in Q) delete Q[k]; SN = SS = SM = SLM = SVW = 0; for (i = 1; i <= HR; i++) SH[i] = 0; CODE = 0; next }
$1 ~ /^cpu[0-9]*$/ { t = 0; for (i = 2; i <= 9 && i <= NF; i++) t += $i; Q[$1] = 1; Q[$1, "t"] = t; Q[$1, "i"] = $5 + $6; Q[$1, "s"] = $9; next }
$1 == "load" { Q["load"] = $2; next }
$1 == "mem" { Q["memtotal"] = $2; Q["memfree"] = $3; next }
$1 == "proc" { Q["pid"] = $2; Q["proc"] = $3; Q["rss"] = $4; Q["threads"] = $5; next }
$1 == "http" { CODE = $2 + 0; next }
$1 == "end" {
    sample(); want()
    draw(VIEW)
    # and one of the others, so that each is there at once when it is chosen
    if (NS == 1 || NS == 2) { for (i = 1; i <= NV; i++) if (i != VIEW) draw(i) }
    else { NEXT = NEXT % NV + 1; if (NEXT == VIEW) NEXT = NEXT % NV + 1; draw(NEXT) }
}
PERFAWK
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
    stopped) menu_add start "$w $T_network_home_start" ;;
    "does not start")
        if [ "${HEALTH_KIND:-}" = start ] && [ "${WHY_KIND:-}" = port ]; then
            menu_add start "$w $T_network_home_start_again" "$(tf T_network_home_port_taken "$WHY_BY")"
        else menu_add start "$w $T_network_home_start_again"; fi
        home_undo && menu_add undo "$w $T_network_home_undo" "$R"
        menu_add errors "$w $T_network_home_errors" "$T_network_home_errors_tells"
        ;;
    "running, with a problem") menu_add errors "$w $T_network_home_errors" "$T_network_home_warnings_tells" ;;
    esac
    [ -z "$H_FREE" ] || [ "$H_FREE" -ge $DISK_LOW_MB ] || menu_add disk "$w $(tf T_network_home_disk "$H_FREE")" "$T_network_home_disk_tells"
    [ -z "$H_UNDONE" ] || menu_add undone "$w $T_network_home_undone" "$H_UNDONE."
    [ "$ST_KIND" != err ] || return 0 # the rest can wait until it runs
    [ -z "$H_NEW" ] || menu_add new "$w $(tf T_network_updates_out "$H_NEW")" "$([ "$(conf_or AUTO_UPDATE on)" = on ] && echo "$T_network_home_new_auto" || echo "$T_network_home_new_by_hand")"
    [ -z "$H_PORT" ] || menu_add port "$w $(tf T_network_home_port "$H_PORT")$G_ELL" "$(home_port_text) $T_network_home_port_close" "$([ "${H_PORT_N:-0}" = 0 ] || echo "$C_WARN$(tn T_network_home_port_connected "$H_PORT_N" "$H_PORT_N")$C_0")"
    [ $BK_DUE = 0 ] || menu_add backup "$w $BK_WHY" "$T_network_home_backup_tells"
    [ "$H_CLOCK" != no ] || menu_add clock "$w $T_network_home_clock" "$T_network_home_clock_tells"
}
home_port_text() { printf '%s%s' "$T_network_home_port_tells" "$(case ${H_PORT_N:-} in "") ;; 0) echo " $T_network_home_port_nobody" ;; *) echo " $(tn T_network_home_port_users "$H_PORT_N" "$H_PORT_N")" ;; esac)"; }
home_items() {
    local dot=$C_OK t="" n
    case $ST_KIND in warn) dot=$C_WARN ;; err) dot=$C_ERR ;; esac
    menu_reset
    M_TOP=1 M_REFRESH=home_fill M_TICK=5
    state_text; t="$dot$G_DOT$C_0 $R"
    if [ -n "$ON_ALL" ]; then
        if [ "$ON_DEMO" = 0 ]; then tn_ T_network_home_online "$ON_ALL" "$ON_ALL"; else tn_ T_network_home_online_demo "$ON_ALL" "$ON_ALL" "$ON_DEMO"; fi
        t+=" $R"
    fi
    [ "${BK_DUE:-0}" = 1 ] || [ -z "${BK_AT:-}" ] || t+=" $(tf T_network_home_last_backup "$(span $(($(now) - BK_AT)))")"
    M_INTRO=${H_NOTE:-}$t
    home_todo
    n=${#M_KEYS[@]}
    # a line between the two, where there is room for all of it
    [ "$n" = 0 ] || [ $((n + 24)) -gt "${ROWS:-24}" ] || menu_sep ""
    if [ "$ST_WORD" != "not installed" ]; then
        menu_add clients "$T_network_home_clients" "$T_network_home_clients_tells" "$C_D$ON_ALL$C_0"
        menu_add users "$T_network_home_users" "$T_network_home_users_tells"
        [ "$ST_KIND" = err ] || menu_add perf "$T_perf_title" "$T_perf_tells"
        menu_add share "$T_network_home_share" "$T_network_home_share_tells"
        menu_add site "$T_network_home_site" "$T_network_home_site_tells"
        menu_add config "$T_network_home_config" "$T_network_home_config_tells"
        menu_add backups "$T_network_home_backups" "$T_network_home_backups_tells" "$C_D$([ -z "${BK_AT:-}" ] || tf T_network_home_backups_age "$(span $(($(now) - BK_AT)))")$C_0"
        menu_add updates "$T_network_updates_title" "$T_network_home_updates_tells" "$([ -n "$H_NEW" ] && echo "$C_WARN$(tf T_network_home_updates_out "$H_NEW")$C_0" || echo "$C_D$H_VERSION$C_0")"
        menu_add logs "$T_network_home_logs" "$T_network_home_logs_tells" "$([ "${H_ERRORS:-0}" = 0 ] || echo "$C_WARN$(tn T_network_home_logs_errors "$H_ERRORS" "$H_ERRORS")$C_0")"
        menu_add network "$T_network_title" "$T_network_home_network_tells" "$([ "${H_NODES:-0}" -lt 2 ] || echo "$C_D$(tn T_network_home_network_servers "$H_NODES" "$H_NODES")$C_0")"
        menu_add server "$T_network_server_title" "$T_network_home_server_tells"
    else
        menu_add network "$T_network_title" "$T_network_home_network_only_tells"
    fi
    home_language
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
    log "$T_network_home_clock_waits"
    return 1
}
console() {
    local def=''
    ui_start || die "$T_network_home_needs_terminal"
    log_start
    run_dir
    busy "$T_network_home_looking$G_ELL"
    home_look
    while :; do
        H_NOTE=$NOTE NOTE=''
        [ "$ST_KIND" != err ] || def='' # what to do about it is at the top
        home_items
        [ -n "$def" ] && [ "$H_SLOW" = 0 ] && M_TICK=0.05 # drawn with what was known; then it looks at once
        ui_menu "$T_network_home_title" "" "$def" || break
        def=$REPLY_KEY
        case $def in
        start) srv_start ;;
        undo) ui_confirm "$T_network_home_undo_ask" "$(home_undo && echo "$R")"$'\n\n'"$T_network_home_undo_ask_tells" yes "$T_network_home_undo_yes" "$T_network_cancel" && scr_do "$T_network_home_undoing" "$T_network_home_undo_done" sh_restore_env "${HI_FILE[0]:-}" ;;
        errors) scr_logs errors ;;
        undone) scr_updates ;;
        new) busy "$T_network_asking_github$G_ELL"; REL_PUB=''; update_look; scr_update_offer "$H_VERSION" "${REL_TAG:-$H_NEW}" "$REL_PUB" ;;
        port)
            ui_confirm "$(tf T_network_home_port_ask "$H_PORT")" "$(home_port_text) $T_network_home_port_ask_tells" no "$T_network_home_port_yes" "$T_network_home_port_no" && scr_do "$(tf T_network_home_port_closing "$H_PORT")" "$T_network_home_port_closed" sh_close_port "$H_PORT"
            ;;
        clock) scr_do "$T_network_home_clock_setting" "$T_network_home_clock_done" sh_clock ;;
        clients) scr_clients ;;
        users) scr_users ;;
        share) scr_share ;;
        site) scr_site ;;
        config) scr_config ;;
        backups | backup | disk) scr_backups ;;
        updates) scr_updates ;;
        logs) scr_logs ;;
        perf) if perf_can; then scr_perf; else ui_msg Performance "$PERF_NO" warn; fi ;;
        network) scr_network ;;
        server) scr_server ;;
        language) scr_language ;;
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
        tar -tzf "$b" openfsd/openfsd >/dev/null 2>&1 || { log "$(tf T_install_no_bundle "$b")"; return 1; }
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
                log "$(tf T_install_no_release "linux-$ARCH")"
                echo none >"$RUN/why"
                return 1
            elif ver_is_dev "$tag" && [ "$ch" != dev ]; then
                log "$(tf T_install_dev_build "$tag")"
            fi
        fi
        # (with the texts that rel_fetch says)
        b=$(as_root bash -c "$(declare -f rel_fetch fetch sha256_of have log tf tf_; for t in "${!T_release_@}"; do declare -p "$t"; done); REPO=$REPO GH_DL=$GH_DL LOGF=$LOGF; rel_fetch $tag $ARCH $CACHE/$tag") || return 1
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
        log "$(tf T_install_over_damaged "$REL_TAG")"
        return 0
    fi
    rel_look "$cur" "${I_CHANNEL:-$(conf_or CHANNEL stable)}" 0
    case $? in
    0) ver_is_release "$cur" || REL_WHY=$(tf T_install_from_source_stays "$cur" "$REL_TAG") ;;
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
    have sudo || die "$T_install_no_sudo"
    { [ -t 2 ] || sudo -n true 2>/dev/null; } || die "$T_install_needs_root"
    d=$(mktemp -d /tmp/openfsd-installer.XXXXXX) || die "$T_install_no_tmp"
    { echo 'shopt -s extglob'; declare -f; } >"$d/functions" || die "$T_install_no_tmp"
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
    [ -n "$I_BUNDLE$I_SOURCE$I_REF" ] || die "$(tf T_install_failed_download "$SETUP_WHY" "openfsd-linux-$ARCH.tar.gz" "$RUN_LOG")"
    die "$(tf T_install_failed "$SETUP_WHY" "$RUN_LOG")"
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
            ins_fits "$d/install.sh" "$v" "$@" || { rm -rf "$d"; die "$T_install_nothing_changed"; }
            log "$([ -n "$v" ] && tf T_install_hand_over "$v" || echo "$T_install_hand_over_unknown")"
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
        log "$([ -n "$v" ] && tf T_install_no_option "$v" "$a" || tf T_install_no_option_unknown "$a")"
        return 1
    done
    # the first installers could lose an older server's accounts when something went wrong half-way
    grep -q '^legacy_settle()' "$f" && return 0
    legacy_scan
    [ "$LG_N" = 0 ] && [ -z "${W_MIGRATE_ARG:-}" ] && return 0
    a=${LG["0|title"]:-$W_MIGRATE_ARG}
    log "$([ -n "$v" ] && tf T_install_no_safe_move "$a" "$v" || tf T_install_no_safe_move_unknown "$a")"
    return 1
}
cmd_install() {
    local nostart=0 noconsole=0 nohttps=0 answers=0 host='' e was
    local -a given=("$@")
    # the copy we were started from is not needed any more: bash has read all of it
    case ${OPENFSDCTL_HANDED_OVER:-} in /tmp/openfsd-installer.*) rm -rf "$OPENFSDCTL_HANDED_OVER" ;; esac
    I_BUNDLE='' I_SOURCE='' I_REF='' I_VERSION='' I_NAME='' I_CHANNEL=''
    val() { need_val "$@"; e=$("$3" "$2") || { e=${e%.}; bad_use "$(tf T_install_bad_value "$1" "$2" "${e,}")"; }; } # OPTION VALUE VALIDATOR
    # everything is checked before anything is changed
    while [ $# -gt 0 ]; do
        case $1 in --yes | -y | --bundle | --source | --from-source | --version | --channel | --name | --no-start | --no-console) ;; *) answers=1 ;; esac
        case $1 in
        --yes | -y) ASSUME_YES=1 ;;
        --bundle) need_val "$@"; I_BUNDLE=$2; shift ;;
        --source) need_val "$@"; if [ -d "$2" ]; then I_SOURCE=$2; else I_REF=$2; fi; shift ;;
        --from-source) I_REF=$REF ;;
        --version) need_val "$@"; I_VERSION=v${2#v}; ver_is_release "$I_VERSION" || bad_use "$(tf T_install_bad_version "$1" "$2")"; shift ;;
        --channel) need_val "$@"; ch_valid "$2" || bad_use "$T_install_bad_channel"; I_CHANNEL=$2; shift ;;
        --name) val "$1" "${2:-}" v_name; I_NAME=$2; shift ;;
        --host) val "$1" "${2:-}" v_host; host=$(norm_host "$2"); shift ;;
        --domain) val "$1" "${2:-}" v_domain; W_DOMAIN=$(norm_host "$2"); shift ;;
        --no-https) nohttps=1 ;;
        --web-port) val "$1" "${2:-}" v_port; W_WEB=:$((10#$2)); shift ;;
        --client-port) val "$1" "${2:-}" v_port; W_V2=:$((10#$2)); shift ;;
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
        -*) bad_use "$(tf T_cli_unknown_option "$1")" ;;
        *) bad_use "$(tf T_cli_unknown_argument "$1")" ;;
        esac
        shift
    done
    [ -z "$I_BUNDLE" ] || [ -f "$I_BUNDLE" ] || wrong "$(tf T_install_no_file "$I_BUNDLE")"
    [ -z "$I_SOURCE" ] || { [ -f "$I_SOURCE/Makefile" ] && [ -f "$I_SOURCE/install.sh" ]; } || wrong "$(tf T_install_no_source "$I_SOURCE")"
    case $I_REF in /* | ./* | ../*) wrong "$(tf T_install_no_folder "$I_REF")" ;; esac
    [ "${W_FRESH:-0}" = 0 ] || [ -z "${W_MIGRATE_ARG:-}" ] || bad_use "$T_install_fresh_and_migrate"
    if [ -n "${W_DOMAIN:-}" ]; then W_HOST=${host:-$W_DOMAIN} W_HTTPS=caddy; elif [ -n "$host" ]; then W_HOST=$host; fi
    [ $nohttps = 0 ] || W_HTTPS=none
    W_ADMIN_PW=${W_ADMIN_PW:-${OPENFSD_ADMIN_PASSWORD:-}}
    e=$(v_pw_opt "$W_ADMIN_PW") || die "$(tf T_install_bad_password "${e%.}")"
    if [ "$OS" != Linux ]; then
        printf '%s\n' "$(tf T_install_not_linux "$OS" "$REPO" "https://github.com/$REPO/releases")"
        return 1
    fi
    [ "$HAS_SYSTEMD" = 1 ] || log "$T_install_no_systemd"
    ins_elevate "${given[@]}"
    ui_open || true
    [ "$noconsole" = 1 ] && UI_TTY=0
    run_dir
    RUN_LOG=${RUN_LOG:-$(mktemp /tmp/openfsd-install.XXXXXX)}
    STOP_NOTE=$T_install_stopped
    [ "$UI_TTY" = 1 ] && ui_start

    if installed && [ -z "$I_BUNDLE$I_SOURCE$I_REF$I_VERSION" ] && [ "$nostart$answers" = 00 ] && [ "$UI_TTY" = 1 ] && ! went_back; then
        menu_reset
        was=$(bin_version)
        [ -n "$was" ] || menu_add repair "$T_install_again_repair" "$T_install_again_repair_tells"
        menu_add console "$T_install_again_console" "$T_install_again_console_tells"
        [ -z "$was" ] || menu_add update "$T_install_again_update" "$T_install_again_update_tells"
        menu_add setup "$T_install_again_setup" "$T_install_again_setup_tells"
        menu_add quit "$T_install_quit"
        ui_menu "$T_install_again" "$([ -n "$was" ] && tf T_install_again_runs "$was" || echo "$T_install_again_damaged")" "$([ -n "$was" ] && echo console || echo repair)" || { ui_stop; return 0; }
        case $REPLY_KEY in
        repair) ;;
        console) ui_stop; console; return ;;
        update) ui_stop; cmd_update; return ;;
        setup) cmd_setup; return ;;
        *) ui_stop; return 0 ;;
        esac
    fi

    steps_reset
    step_add "$T_install_step_tools" ins_tools
    if [ -n "$I_SOURCE$I_REF" ]; then step_add "$(tf T_install_step_build "${I_SOURCE:-$I_REF}")" ins_get_bundle
    elif [ -n "$I_BUNDLE" ]; then step_add "$(tf T_install_step_bundle "$(basename "$I_BUNDLE")")" ins_get_bundle
    elif [ -z "$I_VERSION" ] && installed && [ -z "$(bin_version)" ]; then step_add "$T_install_step_download_again" ins_get_bundle
    elif [ -z "$I_VERSION" ] && installed; then step_add "$(tf T_install_step_look "$(bin_version)")" ins_get_bundle
    elif [ -z "$I_VERSION" ]; then step_add "$(tf T_install_step_download_latest "$ARCH")" ins_get_bundle
    else step_add "$(tf T_install_step_download "$I_VERSION" "$ARCH")" ins_get_bundle; fi
    if ! steps_run "$T_install_title" "$(tf T_install_machine "$OS_NAME" "$ARCH")"; then
        [ "$(cat "$RUN/why" 2>/dev/null)" = none ] && ! installed || ins_failed
        # there is no release for this kind of processor: it can be built here
        if [ "$UI_TTY" = 1 ]; then
            ui_confirm "$T_install_build_ask" "$(tf T_install_build_ask_tells "linux-$ARCH")" yes "$T_install_build_yes" "$T_install_quit" || { ui_stop; echo "$T_install_unchanged"; return 1; }
        else
            [ "${OPENFSD_BUILD_FALLBACK:-1}" = 1 ] || ins_failed
        fi
        I_REF=$REF
        steps_reset
        step_add "$(tf T_install_step_build "$REF")" ins_get_bundle
        steps_run "$T_install_title" "$T_install_building" || ins_failed
    fi
    ins_hand_over "${given[@]}"
    steps_reset
    if [ -e "$RUN/keep" ]; then
        [ "$UI_TTY" = 1 ] || log "$(cat "$RUN/keep")"
        STOP_NOTE=$T_install_stopped
    elif installed && [ "$nostart" = 0 ] && was=$(bin_version) && [ -n "$was" ] && health; then
        step_add "$T_install_step_update" ins_update
        STOP_NOTE=$T_install_stopped STOP_WAS=$was
    else
        step_add "$T_install_step_install" ins_install
        STOP_NOTE=$T_install_stopped_half
    fi
    step_add "$T_install_step_name" ins_name
    INS_OPEN=1
    steps_run "$T_install_title" "$(tf T_install_machine "$OS_NAME" "$ARCH")" || { ui_stop; setup_why; die "$(tf T_install_failed_half "$SETUP_WHY" "$RUN_LOG")"; }
    INS_OPEN=0 STOP_WAS=''
    if [ "$nostart" = 1 ]; then ui_stop; [ -e "$RUN/keep" ] || log "$T_install_done_not_started"; return 0; fi

    if [ "$UI_TTY" = 1 ]; then
        if is_set_up; then STOP_NOTE=$T_install_stopped_settings; else STOP_NOTE=$T_install_stopped_setup; fi
        setup_run welcome
        case $? in
        0) ui_stop; setup_summary_text ;;
        1)
            ui_stop
            # the older one may be a service of our name: running, it is still not ours
            if [ "$LG_N" != 0 ] && { unit_taken || ! systemctl is-active -q openfsd 2>/dev/null; }; then echo "$T_install_older_untouched"; fi
            if is_set_up; then echo "$T_install_settings_unchanged"; else echo "$T_install_not_started"; fi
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
        legacy_pick "$W_MIGRATE_ARG" || die "$T_install_nothing_changed"
        W_MIGRATE=$REPLY
    else
        own_db_exists && ! went_back && return 0
        for ((n = 0; n < LG_N; n++)); do
            [ "${LG["$n|src"]}" = none ] && continue
            if [ -n "${LG["$n|parts"]:-}" ]; then found+=("$n"); else log "$(tf T_install_older_database "${LG["$n|db"]}" "${LG["$n|db"]}")"; fi
        done
        if [ ${#found[@]} -gt 1 ]; then
            for n in "${found[@]}"; do log "  ${LG["$n|title"]}: ${LG["$n|db"]:-${LG["$n|src"]}}"; done
            die "$T_install_older_many"
        fi
        [ ${#found[@]} = 1 ] || return 0
        W_MIGRATE=${found[0]}
    fi
    legacy_look "$W_MIGRATE" || die "$(tf T_install_older_unreadable "${LG["$W_MIGRATE|title"]}" "$RUN_LOG")"
    log "$(tn T_install_moving "${LG["$W_MIGRATE|accounts"]}" "${LG["$W_MIGRATE|title"]}" "${LG["$W_MIGRATE|accounts"]}")"
}

# migrate-legacy [DATABASE]: replace this server's accounts and settings with an older server's
cmd_migrate_legacy() { # [DATABASE]
    local n i k
    case ${1:-} in -*) bad_use "$(tf T_cli_unknown_option "$1")" ;; esac
    [ $# -le 1 ] || bad_use "$T_cli_move_one"
    need_root
    installed || die "$T_cli_move_install_first"
    run_dir
    log_start
    update_lock 60 || die "$UPDATE_BUSY"
    root_fn legacy_settle || die "$T_cli_move_see_above"
    legacy_scan
    if [ -n "${1:-}" ]; then
        legacy_pick "$1" || die "$T_install_nothing_changed"
        n=$REPLY
    else
        n=''
        for ((i = 0; i < LG_N; i++)); do
            [ "${LG["$i|src"]}" = none ] && continue
            [ -z "$n" ] || die "$T_cli_move_many"
            n=$i
        done
        [ -n "$n" ] || die "$T_cli_move_none"
    fi
    legacy_look "$n" || die "$(tf T_cli_move_unreadable "$RUN_LOG")"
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
    step_add "$T_cli_move_step_try" sa_old_try "$n"
    step_add "$T_cli_move_step_ports" ports_free "$n"
    step_add "$T_cli_move_step_stop" root_fn legacy_stop "$n"
    step_add "$(tn T_cli_move_step_import "${LG["$n|accounts"]}" "${LG["$n|accounts"]}")" sa_old_import "$n"
    step_add "$T_cli_move_step_start" cml_start
    step_add "$T_cli_move_step_answers" sa_answers
    step_add "$T_cli_move_step_retire" sa_old_retire
    if steps_run "$T_cli_move_title" "$(tf T_cli_move_from "${LG["$n|title"]}")"; then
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
    for a in "$@"; do case $a in --yes | -y) ASSUME_YES=1 ;; *) bad_use "$(tf T_cli_unknown_argument "$a")" ;; esac; done
    need_root
    run_dir
    as_root test -f "$OLDD/parts" || die "$T_cli_back_none"
    if [ "${ASSUME_YES:-0}" != 1 ] && { exec 4<>/dev/tty; } 2>/dev/null; then
        printf '%s ' "$(tf T_cli_back_ask "$(as_root cat "$OLDD/title")")" >&4
        read -r a <&4
        exec 4>&-
        case $a in y* | Y*) ;; *) echo "$T_cli_unchanged"; return 1 ;; esac
    fi
    update_lock 60 || die "$UPDATE_BUSY"
    if root_fn legacy_unfinished; then root_fn legacy_settle; return; fi
    root_fn legacy_back || return 1
    log "$(tf T_cli_back_done "$DATA")"
}

cmd_auto_update_config() { # what automatic updates do; with arguments, changes it (all of them are looked at first)
    local why k v
    local -a sets=()
    while [ $# -gt 0 ]; do
        case $1 in
        on | off) sets+=("AUTO_UPDATE=$1") ;;
        --channel) need_val "$@"; why=$(v_channel "$2") || bad_use "$(tf T_cli_takes "$1" "$why")"; sets+=("CHANNEL=$2"); shift ;;
        --window) need_val "$@"; why=$(v_window "$2") || bad_use "$(tf T_cli_takes "$1" "$why")"; sets+=("WINDOW=$2"); shift ;;
        --soak) need_val "$@"; why=$(v_soak "$2") || bad_use "$(tf T_cli_takes "$1" "$why")"; sets+=("SOAK_HOURS=$2"); shift ;;
        --stagger) need_val "$@"; why=$(v_stagger "$2") || bad_use "$(tf T_cli_takes "$1" "$why")"; sets+=("STAGGER_MIN=$2"); shift ;;
        *) bad_use "$(tf T_cli_unknown_argument "$1")" ;;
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
        printf '%s%s%s\n\n' "$C_B" "$T_cli_auto_on" "$C_0"
    else
        printf '%s%s%s\n%s\n\n' "$C_B" "$T_cli_auto_off" "$C_0" "$T_cli_auto_off_tells"
    fi
    case $U_CHANNEL in stable) v=$T_cli_auto_stable ;; beta) v=$T_cli_auto_beta ;; *) v=$T_cli_auto_dev ;; esac
    st_row "$T_cli_auto_channel" "$U_CHANNEL: $v"
    st_row "$T_cli_auto_window" "$([ "$U_WINDOW" = any ] && echo "$T_cli_auto_window_any" || tf T_cli_auto_window_hours "$U_WINDOW")"
    st_row "$T_cli_auto_soak" "$([ "$(fleet_count)" -gt 1 ] && tf T_cli_auto_soak_network "$U_SOAK" "$U_STAGGER" || tf T_cli_auto_soak_hours "$U_SOAK")"
    v=$(epoch "$(conf_or LAST_CHECK "")") && st_row "$T_cli_auto_last" "$(when "$v")"
    v=$(conf_or UPDATE_STATUS "")
    k=$(upd_undone)
    [ -z "$v" ] || [ "$v" = "$k" ] || st_row "$T_cli_auto_result" "$v"
    [ -z "$k" ] || st_row "$T_cli_auto_undone" "$k" "$C_WARN"
    [ -z "$U_NOTE" ] || st_row "$T_cli_auto_note" "${U_NOTE#. }"
    printf '\n%s\n' "$T_cli_auto_change"
}

fleet_known() { # NAME: a server of the network, or the end
    [ -n "$1" ] || bad_use "$T_cli_fleet_which"
    [ -z "$(fleet_field "$1" 1)" ] || return 0
    fleet_need
    wrong "$(tf T_cli_fleet_unknown "$1" "$(fleet_names | paste -sd, - | sed 's/,/, /g')")"
}
fleet_need() { # a network to manage
    [ "$(fleet_count)" = 0 ] || return 0
    installed && die "$T_cli_fleet_none"
    die "$T_cli_fleet_no_network"
}
fleet_heads() { local R; row_ "$@"; printf '%s\n' "$R"; } # WIDTH HEADING...: the first line of a table
fleet_table() { # list|status
    local n w kind
    if [ "$1" = list ]; then
        fleet_heads 16 "$T_cli_col_name" 26 "$T_cli_col_ssh" 8 "$T_cli_col_role" 24 "$T_cli_col_address" 6 "$T_cli_col_number" 0 "$T_cli_col_member"
        fleet_nodes | awk -F'\t' 'BEGIN{f="%-16s %-26s %-8s %-24s %-6s %s\n"} {printf f,$1,$2,$3,$4,$5,$7=="-"?"-":$7" ("$8")"}'
        return
    fi
    fleet_refresh
    fleet_heads 16 "$T_cli_col_name" 8 "$T_cli_col_role" 16 "$T_cli_col_version" 8 "$T_cli_col_clients" 0 "$T_cli_col_status"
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
    if [ "$3" = true ]; then printf '%s\n' "$(tf T_cli_problem_ghost_runs "$1" "$2" "${2%:*}")"; else printf '%s\n' "$(tf T_cli_problem_ghost_off "$1" "$2")"; fi
}
fleet_problems() {
    local n num other
    for n in $(fleet_names); do
        fleet_state "$n"
        case $NS_KIND in ok | '') ;; *) printf '%s: %s\n' "$n" "${NS_WHY:-$NS_WORD}" ;; esac
    done
    while IFS=$'\t' read -r num n other; do
        printf '%s\n' "$(tf T_cli_problem_same_number "$other" "$n" "$num")"
    done < <(fleet_clashes)
    while read -r n num other; do ghost_text "$n" "$num" "$other"; done < <(fleet_ghosts)
    for n in $(fleet_names); do
        [ "$(fleet_fact "$n" cluster_cut)" != 1 ] || printf '%s\n' "$(tf T_cli_problem_group_cut "$n")"
    done
    fleet_same_list || printf '%s\n' "$T_cli_problem_lists"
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
    log "$(tf T_cli_looking_at "$1")"
    target_ask "$1" >"$RUN/look" 2>"$RUN/look.err" </dev/null
    facts_target <"$RUN/look" || { log "$(tf T_cli_cannot_look_at "$1" "$(tail -n 1 "$RUN/look.err")")"; return 1; }
}
# The address clients use for the machine in TF: what is used for SSH, unless that is a private address or a nickname.
target_host() { # TARGET
    local h=${1#*@}
    case $h in \[*) h=${h%%]*} h=${h#[} ;; *:*:*) ;; *:*) h=${h%:*} ;; esac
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
    other=$(no_brackets "${other%:*}")
    if is_private_ip "$ip" && ! is_private_ip "${other:-$(primary_ip)}" && [ -n "${TF[public_ip]:-}" ]; then ip=${TF[public_ip]}; fi
    printf '%s:%s' "$(in_url "$ip")" "$CLUSTER_PORT"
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
        -*) bad_use "$(tf T_cli_unknown_option "$1")" ;;
        *) [ -z "$t" ] || bad_use "$(tf T_cli_unknown_argument "$1")"; t=$1 ;;
        esac
        shift
    done
    [ -n "$t" ] || bad_use "$T_cli_fleet_which_ssh"
    why=$(v_ssh "$t") || bad_use "$(tf T_cli_fleet_bad_ssh "$t" "$why")"
    case $role in
    edge | relay) [ -z "$caddr" ] || bad_use "$(tf T_cli_add_no_cluster_addr --cluster-addr "$role")" ;;
    voter | witness | spare)
        [ -z "$region" ] || bad_use "$(tf T_cli_add_no_region --region "$role")"
        [ -z "$caddr" ] || why=$(v_caddr "$caddr") || bad_use "$(tf T_cli_takes --cluster-addr "$why")"
        fleet_has_cluster || die "$T_cli_add_no_group"
        ;;
    *) bad_use "$T_cli_add_bad_role" ;;
    esac
    [ -z "$region" ] || why=$(v_region "$region") || bad_use "$(tf T_cli_takes --region "$why")"
    [ -z "$host" ] || why=$(validate OPENFSD_V2_PUBLIC_HOST "$host") || bad_use "$(tf T_cli_takes --host "$why")"
    [ -z "$name" ] || why=$(v_node "$name") || bad_use "$(tf T_cli_takes --name "$why")"
    [ -z "$name" ] || [ -z "$(fleet_field "$name" 1)" ] || wrong "$(tf T_cli_fleet_name_taken "$name")"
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
        [ "${ASSUME_YES:-0}" = 0 ] && [ -t 0 ] && [ -t 2 ] || die "$T_cli_add_replace"
        ask_first "$T_cli_add_replace_ask"
    fi
    host=${host:-$(target_host "$t")}
    case $role in voter | witness | spare) caddr=${caddr:-$(target_caddr)} ;; esac
    fleet_add_ask "$role"
    CORE_FORCE=''
    if [ -n "$FLEET_ASK" ]; then
        if [ $force = 0 ]; then
            echo "$FLEET_ASK" >&2
            [ "${ASSUME_YES:-0}" = 0 ] && [ -t 0 ] && [ -t 2 ] || die "$T_cli_add_force"
            ask_first "$T_cli_add_force_ask"
        fi
        CORE_FORCE=1
    fi
    if [ -n "$caddr" ]; then log "$(tf T_cli_add_member "$name" "$role" "$host" "$caddr")"
    elif [ -n "$region" ]; then log "$(tf T_cli_add_in_region "$name" "$role" "$host" "$region")"
    else log "$(tf T_cli_add_at "$name" "$role" "$host")"; fi
    fleet_add "$t" "$name" "$role" "$host" "$region" "$caddr" || return 1
    echo "$ROLL_SAID"
}
v_region() { case $1 in *[!A-Za-z0-9._-]*) echo "$T_cli_region_expected"; return 1 ;; esac; [ ${#1} -le 31 ] || { echo "$T_cli_region_too_long"; return 1; }; }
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
        -*) bad_use "$(tf T_cli_unknown_option "$1")" ;;
        *) rest+=("$1") ;;
        esac
        shift
    done
    set -- "${rest[@]}"
    if [ $cancel = 1 ]; then
        no_args "$@"
        group_cut || die "$T_cli_group_nothing_to_cancel"
        run_dir
        ask_first "$(group_back_text) $T_cli_group_cancel_ask" if-asked
        fleet_group_cancel || return 1
        echo "$ROLL_SAID"
        return
    fi
    if group_cut && group_works; then
        for a in "${1:-}" "$(if [ $# -gt 3 ]; then printf '%s' "$5"; else printf '%s' "${2:-}"; fi)"; do
            [ -z "$a" ] || [ "$a" = "${GP[2]}" ] || [ "$a" = "${GP[6]}" ] || die "$(tf T_cli_group_works "${GP[3]}" "${GP[2]}" "${GP[7]}" "${GP[6]}")"
        done
        ask_first "$(tf T_cli_group_keep_ask "${GP[3]}" "${GP[7]}")$(edges_text)" if-asked
        fleet_group_finish || return 1
        echo "$ROLL_SAID"
        return
    fi
    # cut short before the group worked: the same servers once more
    if [ $# = 0 ] && group_cut && { run_dir; group_plan_read; }; then set -- "${GP[@]:2:9}"; replace=1; fi # (whether to take them was asked then)
    case $# in
    2 | 3) t2=$1 n2='' a2='' h2='' t3=$2 n3='' a3='' h3='' r3=${3:-voter} ;;
    8 | 9) t2=$1 n2=$2 a2=$3 h2=$4 t3=$5 n3=$6 a3=$7 h3=$8 r3=${9:-voter} ;;
    *) bad_use "$T_cli_group_servers" ;;
    esac
    for a in "$addr" "$a2" "$a3"; do [ -z "$a" ] || v_caddr "$a" >/dev/null || bad_use "$(tf T_cli_group_bad_address "$a" "10.0.0.5:$CLUSTER_PORT")"; done
    case $r3 in voter | witness) ;; *) bad_use "$(tf T_cli_group_bad_kind "$r3")" ;; esac
    [ -z "$id" ] || a=$(v_node "$id") || bad_use "$(tf T_cli_takes --id "$a")"
    fleet_group_may || die "$FLEET_NO"
    run_dir
    fleet_ensure_self
    fleet_newest || return 1
    addr=${addr:-$(in_url "$(primary_ip)"):$CLUSTER_PORT}
    target_look "$t2" || return 1
    n2=${n2:-${TF[hostname]%%.*}} a2=${a2:-$(target_caddr)} h2=${h2:-$(target_host "$t2")} mark=${TF[mark]:-}
    fleet_vet "$n2" voter || die "$t2: $VET_NO"
    [ -z "$VET_ASK" ] || [ $replace = 1 ] || die "$t2: $VET_ASK $T_cli_group_replace"
    target_look "$t3" || return 1
    n3=${n3:-${TF[hostname]%%.*}} a3=${a3:-$(target_caddr)} h3=${h3:-$(target_host "$t3")}
    [ "$mark" != "${TF[mark]:-}" ] || die "$(tf T_cli_group_same_machine "$t2" "$t3")"
    [ "$n2" != "$n3" ] || [ $# -gt 3 ] || n3=$n3-2 # cloud images: every machine is called debian
    [ "$n2" != "$n3" ] || die "$(tf T_cli_group_same_name "$n2")"
    fleet_vet "$n3" "$r3" || die "$t3: $VET_NO"
    [ -z "$VET_ASK" ] || [ $replace = 1 ] || die "$t3: $VET_ASK $T_cli_group_replace"
    id=${id:-$(group_id)}
    printf '%s\n' "$(tf T_cli_group_plan "$id" "$(fleet_self)" "$addr" "$n2" "$a2" "$n3" "$a3" "$r3")" >&2
    ask_first "$T_cli_group_ask$(edges_text)" if-asked
    fleet_make_group "$id" "$addr" "$t2" "$n2" "$a2" "$h2" "$t3" "$n3" "$a3" "$h3" "$r3" || return 1
    echo "$ROLL_SAID"
}
group_id() { local i; i=$(conf_or SERVER_NAME openfsd | tr 'A-Z ' 'a-z-' | tr -cd 'a-z0-9.-' | cut -c1-40); printf '%s' "${i:-openfsd}"; }
cmd_fleet_set() { # NAME=VALUE... [SERVER...] [--stdin] [--yes]
    local kv why k
    local -a pairs=() given=()
    FLEET_ONLY=()
    [ $# -gt 0 ] || bad_use "$T_cli_set_nothing"
    for kv in "$@"; do
        case $kv in
        --yes | -y) ASSUME_YES=1 ;;
        --stdin) while IFS= read -r k; do [ -z "$k" ] || given+=("$k"); done ;;
        -*) bad_use "$(tf T_cli_unknown_option "$kv")" ;;
        *=*) given+=("$kv") ;;
        *) [ -n "$(fleet_field "$kv" 1)" ] || bad_use "$(tf T_cli_set_no_value "$kv")"; FLEET_ONLY+=("$kv") ;;
        esac
    done
    for kv in "${given[@]}"; do
        case $kv in *=*) ;; *) bad_use "$T_cli_set_no_value_line" ;; esac
        setting "${kv%%=*}"
        why=$(validate "$REPLY" "${kv#*=}") || wrong "$(tf T_cli_set_expected "$REPLY" "$why")"
        pairs+=("$REPLY=${kv#*=}")
    done
    [ ${#pairs[@]} -gt 0 ] || bad_use "$T_cli_set_nothing"
    for kv in "${pairs[@]}"; do
        k=${kv%%=*}
        setting_shared "$k" || [ ${#FLEET_ONLY[@]} = 1 ] || wrong "$(tf T_cli_set_one_server "${k#OPENFSD_}" "$kv")"
        case $k:$(fleet_field "${FLEET_ONLY[0]:-/}" 3) in
        OPENFSD_DEMO_PILOTS:edge | OPENFSD_DEMO_PILOTS:relay | OPENFSD_DEMO_PILOTS:witness | OPENFSD_DEMO_PILOTS:core)
            [ "${kv#*=}" = 0 ] || [ -z "${kv#*=}" ] || wrong "$(tf T_cli_set_demo_where "${FLEET_ONLY[0]}" "$(fleet_field "${FLEET_ONLY[0]}" 3)" "$(fleet_nodes | awk -F'\t' '$3=="all"{print $1}' | paste -sd, - | sed 's/,/, /g')")" ;;
        OPENFSD_SWEATBOX:edge | OPENFSD_SWEATBOX:relay | OPENFSD_SWEATBOX:witness | OPENFSD_SWEATBOX:core)
            [ "${kv#*=}" != on ] || wrong "$(tf T_cli_set_sweatbox_where "${FLEET_ONLY[0]}" "$(fleet_field "${FLEET_ONLY[0]}" 3)" "$(fleet_nodes | awk -F'\t' '$3=="all"{print $1}' | paste -sd, - | sed 's/,/, /g')")" ;;
        esac
    done
    fleet_newest || return 1
    for k in "${FLEET_ONLY[@]}"; do fleet_known "$k"; done
    ask_first "$([ ${#FLEET_ONLY[@]} = 0 ] && echo "$T_cli_set_ask_all" || tf T_cli_set_ask "${FLEET_ONLY[*]}")" if-asked
    fleet_set_all "${pairs[@]}"
    fleet_say $?
}
# Settings that make sense with the same value on every server; not addresses, files and what openfsdctl manages.
setting_shared() { # KEY
    case $1 in
    OPENFSD_V2_PUBLIC_HOST | OPENFSD_V2_LISTEN | OPENFSD_HTTP_ADDR | OPENFSD_FSD_LEGACY | OPENFSD_FSD_ADDR | OPENFSD_TRUSTED_PROXY | \
        OPENFSD_DB | OPENFSD_STORE | OPENFSD_V2_KEY | OPENFSD_LOG_FILE | OPENFSD_BACKUP_DIR | OPENFSD_FSD_WRITE_THREADS | \
        OPENFSD_AIRPORTS_FILE | OPENFSD_DNS | OPENFSD_DNS_TTL | OPENFSD_ROUTE53_ZONE) return 1 ;; # (OPENFSD_DNS is for a server with a name)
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
        --region) [ $# -ge 2 ] || bad_use "$T_cli_edit_region_value"; region=${2:--}; shift ;;
        --name) need_val "$@"; new=$2; shift ;;
        --yes | -y) ASSUME_YES=1 ;;
        -*) bad_use "$(tf T_cli_unknown_option "$1")" ;;
        *) [ -z "$n" ] || bad_use "$(tf T_cli_unknown_argument "$1")"; n=$1 ;;
        esac
        shift
    done
    fleet_known "$n"
    [ -n "$ssh$host$region$new" ] || bad_use "$T_cli_edit_what"
    [ -z "$ssh" ] || why=$(v_ssh "$ssh") || bad_use "$(tf T_cli_takes --ssh "$why")"
    [ -z "$host" ] || why=$(validate OPENFSD_V2_PUBLIC_HOST "$host") || bad_use "$(tf T_cli_takes --host "$why")"
    [ -z "$region" ] || [ "$region" = - ] || why=$(v_region "$region") || bad_use "$(tf T_cli_takes --region "$why")"
    [ -z "$new" ] || why=$(v_node "$new") || bad_use "$(tf T_cli_takes --name "$why")"
    [ -z "$new" ] || [ "$new" = "$n" ] || [ -z "$(fleet_field "$new" 1)" ] || wrong "$(tf T_cli_fleet_name_taken "$new")"
    run_dir
    fleet_newest || return 1
    fleet_known "$n"
    fleet_edit "$n" "$ssh" "$host" "$region" "$new" || return 1
    echo "$ROLL_SAID"
}
cmd_fleet_connect() { # USER@HOST: this machine manages the network that server is in
    local t=$1 n key old
    [ $# = 1 ] || bad_use "$T_cli_fleet_which_ssh"
    v_ssh "$t" >/dev/null || bad_use "$(tf T_cli_fleet_bad_ssh "$t" "$(v_ssh "$t")")"
    installed && die "$T_cli_connect_is_server"
    run_dir
    fs_connect "$t" || return 1
    ssh_to "$t" "test -x $BIN && test -x $CTL" </dev/null 2>/dev/null || die "$(tf T_cli_connect_not_installed "${t#*@}")"
    ssh_to "$t" "grep -q '^node' $ETC/fleet.conf 2>/dev/null || OPENFSD_CTL_CALLER=1 $CTL fleet init $(printf '%q' "$t")" </dev/null >&2 || return 1
    ssh_to "$t" "cat $ETC/fleet.conf" >"$RUN/their-list" 2>/dev/null </dev/null
    grep -q '^node' "$RUN/their-list" || die "$(tf T_cli_connect_no_list "${t#*@}")"
    old=$(fleet_network)
    if [ "$(fleet_count)" -gt 0 ] && [ "$(awk -F'\t' '$1=="network"{print $2}' "$RUN/their-list")" != "$old" ]; then
        ask_first "$(tf T_cli_connect_forget_ask "$old")"
    fi
    fleet_put <"$RUN/their-list" || return 1
    fleet_refresh
    # the address in the list may be one that only the servers can use among themselves
    key=$(ssh_to "$t" "OPENFSD_CTL_CALLER=1 $CTL key" 2>/dev/null </dev/null)
    n=$(fleet_nodes | awk -F'\t' -v k="$key" 'k!="" && $10==k{print $1; exit}')
    if [ -n "$n" ] && [ "$(fleet_fact "$n" unreachable)" = 1 ]; then
        fleet_ssh_here "$n" "$t" || return 1
        log "$(tf T_cli_connect_other_address "$n" "$(fleet_field "$n" 2)" "$t")"
        fleet_refresh "$n"
    fi
    printf '%s\n\n' "$(tf T_cli_connect_done "$(fleet_network)")"
    fleet_table status
    for n in $(fleet_names); do
        [ "$(fleet_fact "$n" unreachable)" != 1 ] || { printf '%s\n' "$T_cli_connect_hint"; break; }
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
        [ -z "$v" ] || bad_use "$T_cli_update_one"
        [ "$a" = "$(fleet_version)" ] || ver_is_release "$a" || { fleet_need; bad_use "$(tf T_cli_update_unknown "$a")"; }
        v=$a
    done
    fleet_need
    fleet_newest || return 1
    for a in "${FLEET_ONLY[@]}"; do fleet_known "$a"; done # the newest list may not have it any more
    if [ -z "$v" ]; then
        fleet_choose
        v=$FLEET_V
        [ -n "$v" ] || die "$T_cli_update_no_version"
        [ -z "$FLEET_V_WHY" ] || log "$FLEET_V_WHY"
    fi
    a=$(fleet_newer "$v")
    [ -z "$a" ] || die "$(tf T_cli_update_older "$v" "$a")"
    ask_first "$([ ${#FLEET_ONLY[@]} = 0 ] && tf T_cli_update_ask_all "$v" || tf T_cli_update_ask "${FLEET_ONLY[*]}" "$v")$(net_logins)" if-asked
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
        *:-*) bad_use "$(tf T_cli_unknown_option "$1")" ;;
        *) rest+=("$1") ;;
        esac
        shift
    done
    set -- "${rest[@]}"
    case $sub in
    connect) cmd_fleet_connect "$@"; return ;;
    list | status | sync | push) no_args "$@" ;;
    remove) [ $# -le 1 ] || bad_use "$T_cli_remove_one" ;;
    update) cmd_fleet_update "$@"; return ;;
    restart) for a in "$@"; do fleet_known "$a"; done ;;
    *)
        a=$(cli_words fleet | nearest "$sub") && a=" $(tf T_cli_did_you_mean "openfsdctl fleet $a")"
        bad_use "$(tf T_cli_no_command "fleet $sub")$a"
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
        if [ "$(fleet_count)" = 0 ] && installed; then echo "$T_cli_fleet_alone"; return; fi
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
            { [ "${SYNC_CLASH[0]}" = here ] && tf T_cli_sync_clash_here "${SYNC_CLASH[1]}" || tf T_cli_sync_clash "${SYNC_CLASH[@]}"; echo; } >&2
            fleet_differences "${SYNC_CLASH[@]}" | sed 's/^/  /' >&2
            printf '%s\n' "$(tf T_cli_sync_which "${SYNC_CLASH[@]}")" >&2
            return 1
        fi
        fleet_say $a
        ;;
    push) fleet_refresh; fleet_push || return 1 ;;
    restart)
        fleet_newest || return 1
        for a in "$@"; do fleet_known "$a"; done
        FLEET_ONLY=("$@")
        ask_first "$([ $# = 0 ] && echo "$T_cli_restart_ask_all" || tf T_cli_restart_ask "$*")$(net_logins ${1:+"$1"})" if-asked
        fleet_restart
        fleet_say $?
        ;;
    remove)
        fleet_known "${1:-}"
        fleet_newest || return 1
        fleet_known "$1" # the newest list may not have it any more
        fleet_remove_look "$1" || die "$FLEET_NO"
        if [ "$(fleet_fact "$1" unreachable)" = 1 ] && [ $force = 0 ]; then
            die "$(tf T_cli_remove_away "$1" "$(seen_text "$1")" "$(fleet_fact "$1" why)" "$1")"
        fi
        echo "$FLEET_ASK" >&2
        ask_first "$(tf T_cli_remove_ask "$1")" if-asked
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
    trap 'ui_end; log_clean; ins_clean; backup_clean; setup_undo; legacy_undo; run_clean' EXIT
    trap 'ui_stop; stop_note; exit 130' INT TERM HUP
    local cmd=${1:-} a
    CLI_CMD=''
    case $cmd in
    help | -h | --help)
        [ -z "${2:-}" ] && { usage; return; }
        cli_help "$2" && return
        a=$(cli_commands | nearest "$2") && wrong "$(tf T_cli_no_command "$2") $(tf T_cli_did_you_mean "openfsdctl help $a")"
        wrong "$(tf T_cli_no_command "$2") $T_cli_all_commands"
        ;;
    --version | -V)
        [ $# -gt 1 ] || { printf 'openfsdctl %s\nopenfsd %s\n' "$CTL_VERSION" "$(installed && bin_version || echo "$T_cli_not_installed")"; return; }
        ;; # with a value it is the installer's
    esac
    if [ -n "$cmd" ] && grep -qxF -- "$cmd" < <(cli_commands); then
        CLI_CMD=$cmd
        if [ "$cmd" != cluster ]; then for a in "${@:2}"; do case $a in -h | --help) cli_help "$cmd"; return ;; esac; done; fi
        cli_installed "$cmd" || die "$T_cli_install_first"
    fi
    case $cmd in version | completion | install | -*) ;; *) cli_elevate "$@" ;; esac # install: ins_elevate
    [ $# -gt 0 ] && shift
    case $cmd in
    -y) CLI_CMD=install; cmd_install --yes "$@" ;;
    --*) # curl ... | sudo bash -s -- OPTIONS: the installer's
        a=$(self_file)
        if [ "$a" = "$CTL" ] || ! grep -qxF -- "$cmd" < <(cli_options install); then bad_use "$(tf T_cli_unknown_option "$cmd")"; fi
        CLI_CMD=install
        cmd_install "$cmd" "$@"
        ;;
    "")
        if ! installed && [ "$(fleet_count)" -gt 0 ]; then # it only manages servers
            ui_open || die "$T_cli_no_terminal_fleet"
            net_console
        elif installed; then
            need_root
            ui_open || die "$T_cli_no_terminal"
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
        ui_open || die "$T_cli_console_needs_terminal"
        if installed; then console; elif [ "$(fleet_count)" -gt 0 ]; then net_console; else fleet_need; fi
        ;;
    status) cmd_status "$@" ;;
    settings) cmd_settings "$@" ;;
    completion) cmd_completion "$@" ;;
    facts) cmd_facts ;;
    health) no_args "$@"; if health; then echo healthy; else echo "$HEALTH"; return 1; fi ;;
    version) no_args "$@"; bin_version ;;
    link) no_args "$@"; join_link || { [ -z "${NO_ROOT:-}" ] || die "$T_cli_link_needs_root"; die "$T_cli_no_join_link"; } ;;
    key)
        no_args "$@"
        if [ -z "${NO_ROOT:-}" ]; then v2_pubkey; return; fi
        [[ $(join_link) =~ \#([A-Za-z0-9_-]{43}) ]] || die "$T_cli_key_needs_root"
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
    performance) cmd_performance "$@" ;;
    perf-feed) perf_feed ;;
    backup) cmd_backup "$@" ;;
    backups) no_args "$@"; cmd_backups ;;
    restore)
        local -a rest=()
        for a in "$@"; do case $a in --yes | -y) ASSUME_YES=1 ;; -*) bad_use "$(tf T_cli_unknown_option "$a")" ;; *) rest+=("$a") ;; esac; done
        [ ${#rest[@]} = 1 ] || bad_use "$T_cli_which_backup"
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
        a=$(cli_commands | nearest "$cmd") && a=" $(tf T_cli_did_you_mean "openfsdctl $a")"
        bad_use "$(tf T_cli_no_command "$cmd")$a"
        ;;
    esac
}

# BEGIN TEXTS (made by `make text` from locale/: do not edit here)
texts_list() { TEXT_LANGS='en' TEXT_NAMES=('English'); }
# shellcheck disable=SC2034,SC2317
texts_en() {
    TEXT_NAME='English' TEXT_PLURAL=one_other
    T_common_yes='Yes'
    T_common_no='No'
    T_common_error='%serror:%s %s'
    T_common_seconds='%s s'
    T_common_minutes='%s min'
    T_common_hours='%s h'
    T_common_days_one='%s day'
    T_common_days_other='%s days'
    T_common_minutes_seconds='%s min %s s'
    T_common_when='%s %s %s'
    T_common_when_year='%s %s %s %s'
    T_common_months='Jan Feb Mar Apr May Jun Jul Aug Sep Oct Nov Dec'
    T_common_key_arrows='up/down'
    T_common_key_enter='enter'
    T_common_hint_move='%s move'
    T_common_hint_select='%s select'
    T_common_hint_tick='space on/off'
    T_common_hint_continue='%s continue'
    T_common_hint_quit='q quit'
    T_common_hint_back='esc back'
    T_common_hint_find='/ find'
    T_common_hint_find_now='%s find'
    T_common_hint_cancel='esc cancel'
    T_common_hint_refresh='r refresh'
    T_common_hint_clear='ctrl-u clear'
    T_common_hint_any_key='press any key'
    T_common_hint_have_it='%s when you have it'
    T_common_hint_print='p print to copy'
    T_common_hint_scroll='%s scroll'
    T_common_update_tell='The server restarts, and the people on it are connected again within seconds. If the new version does not work, the old one comes back by itself.'
    T_common_needs_terminal='the setup needs a terminal. Without one: sudo openfsdctl install --yes with options, or sudo openfsdctl set NAME=VALUE'
    T_common_applies_later='it applies from the next restart: sudo openfsdctl restart'
    T_common_update_busy='openfsd is being updated right now. Try again in a few minutes'
    T_common_no_tmp='could not write to /tmp (is the disk full?)'
    T_common_no_program_folder='no program can be started from /tmp or %s on this machine (is the disk full, or are both mounted noexec?)'
    T_common_one_moment='One moment. This has to finish, or the server would be left half changed.'
    T_common_needs_rights='openfsdctl needs administrator rights for this.'
    T_common_no_sudo='run this as root, because sudo is not installed'
    T_common_no_rights='administrator rights are needed'
    T_common_not_saved='could not write %s (is the disk full?). The file is as it was'
    T_common_cannot_write='could not write %s (is the disk full?)'
    T_ui_window_small='Make the window larger: 40x12 or more (now %sx%s).'
    T_ui_print_back='Enter goes back to openfsdctl.'
    T_ui_working='working'
    T_ui_putting_back='putting everything back'
    T_ui_stops_after='Stopping when this step is finished. One moment.'
    T_ui_stopping='Stopping when this step is finished.'
    T_ui_stopped_before='Stopped before: %s.'
    T_ui_stopped_before_line='stopped before: %s'
    T_ui_step_failed='%s failed.'
    T_ui_step_failed_line='step failed: %s (exit %s)'
    T_ui_step_failed_log='%s failed; the end of the log (%s):'
    T_ui_terminal_gone='the connection to the terminal was lost during: %s (this step was finished; the steps after it were not started)'
    T_ui_log_file='Log: %s'
    T_machine_installing='installing packages: %s'
    T_machine_no_package_manager='there is no package manager that openfsdctl knows. Install %s yourself'
    T_release_no_tmp='This server cannot write to /tmp'
    T_release_no_list='GitHub answered, but not with a list of releases. Try again later'
    T_release_limit_until='GitHub limits how often one address can ask in an hour, and this server'\''s address has reached that limit. Try again after %s'
    T_release_limit='GitHub limits how often one address can ask in an hour, and this server'\''s address has reached that limit. Try again in an hour'
    T_release_no_repository='There is no %s on GitHub (HTTP 404)'
    T_release_github_down='GitHub answered with an error of its own (HTTP %s). Try again later'
    T_release_no_dns='GitHub could not be reached: this server cannot look up names on the internet (DNS)'
    T_release_no_connection='GitHub could not be reached: no connection from this server to api.github.com (curl error %s)'
    T_release_refused='openfsd %s is out, but this server went back from it before, so it is not offered again. To install it all the same: sudo openfsdctl update --version %s'
    T_release_held='openfsd %s came out on %s. Automatic updates wait until it is %s h old, which is on %s'
    T_release_after_another='openfsd %s is out too. It can be installed after %s'
    T_release_needs_another='openfsd %s is out, but a server on %s cannot go to it directly. It needs %s or newer first, and the channel %s has none'
    T_release_none='There is no release on the channel %s yet for this kind of machine (linux-%s)'
    T_release_none_stays='There is no release on the channel %s yet for this kind of machine (linux-%s). The server stays on openfsd %s until there is one'
    T_release_newest='openfsd %s is the newest release'
    T_release_newest_on_channel='openfsd %s is the newest release on the channel %s'
    T_release_ahead='openfsd %s is newer than every release on the channel %s (the newest there is %s)'
    T_release_not_there='there is no openfsd %s for this kind of machine (linux-%s) to download'
    T_release_no_room='openfsd %s could not be saved in %s (is the disk full?)'
    T_release_broke_off='openfsd %s could not be downloaded: there was no connection to github.com, or it was lost. Try again'
    T_release_damaged='the download of openfsd %s is damaged and was not used (its checksum is %s, not %s). Try again'
    T_release_damaged_unknown='the download of openfsd %s was not used, because the release has no checksum to compare it with (the file'\''s is %s). Try again later'
    T_release_building='building from %s'
    T_release_downloading_source='downloading the source of %s'
    T_release_no_source='the source of openfsd (%s) could not be downloaded from github.com'
    T_node_no_bundle='%s is not an openfsd bundle'
    T_node_does_not_run='the server in %s does not run on this machine'
    T_node_bundle='bundle: %s'
    T_node_waits='openfsd %s is ready. It is put in its place when the older server there is stopped'
    T_node_installed='installed openfsd %s'
    T_node_ctl_kept='%s was kept, because it is newer than the one in the bundle (interface %s, not %s)'
    T_service_does_not_start='it does not start: %s'
    T_service_stopped='stopped'
    T_service_stopped_since='stopped since %s'
    T_service_starting='starting'
    T_service_other_state='the service is %s'
    T_service_not_registered='it is not connected to the core servers yet'
    T_service_core_lost='it lost the connection to the core servers and tries to reach them again'
    T_service_cluster_silent='no core server answers it'
    T_service_no_core_leads='it reaches no core server that leads'
    T_service_no_website='its website is turned off (OPENFSD_HTTP_ADDR is empty), so openfsdctl cannot see whether the server is healthy. To turn it on for this machine only: sudo openfsdctl set http_addr=127.0.0.1:8000'
    T_service_no_answer='no answer on %s'
    T_service_no_answer_rights='no answer on %s (only root can read which address the website has: sudo openfsdctl health)'
    T_service_not_ready='it is not ready and does not say why'
    T_service_shutting_down='this machine is shutting down'
    T_service_disk_low='only %s MB are free for the database and backups in %s'
    T_service_why_memory='the machine ran out of memory'
    T_service_why_hung='it did not answer any more, so systemd stopped it'
    T_service_why_slow='it took too long to start'
    T_service_why_crashed='the program crashed'
    T_service_why_unknown='it stops right after it starts'
    T_service_why_port='port %s is used by %s'
    T_service_why_port_unknown='port %s is used by another program'
    T_service_why_low_port='%s (only system services can use ports below 1024)'
    T_service_not_starting='openfsd does not start: %s'
    T_service_waiting='waiting for openfsd, up to %s: %s'
    T_service_unhealthy_after='not healthy after %s s: %s'
    T_service_no_systemd_start='this machine has no systemd: start the server yourself'
    T_service_no_systemd_stop='this machine has no systemd: stop the server yourself'
    T_service_no_systemd_restart='this machine has no systemd: restart the server yourself'
    T_service_no_cluster='this server does not share its data with other core servers'
    T_service_no_copy='nothing was changed: no copy of the settings could be kept in %s (is the disk full?)'
    T_service_not_written='nothing was changed: the settings could not be written (is the disk full?)'
    T_service_applied='the server runs with the new settings'
    T_service_unhealthy_new='the server is not healthy with the new settings (%s): putting the old ones back'
    T_service_no_way_back='the old settings could not be put back: their copy in %s is gone. The server stays down until the setting is right: sudo openfsdctl set'
    T_service_undone='nothing was changed: %s. The server runs with the settings it had before'
    T_service_unhealthy_still='the old settings are back, but the server is not healthy with them either: %s'
    T_firewall_already_open='firewall: %s is open already'
    T_firewall_opened='firewall: opened %s'
    T_firewall_opened_from='firewall: opened %s from %s'
    T_firewall_closed='firewall: closed %s'
    T_firewall_none_here='There is no firewall to change on this machine (no ufw or firewalld is running).'
    T_firewall_lets_in='The firewall of this machine (%s) is open for the ports in this list.'
    T_firewall_elsewhere='If there is another firewall in front of this machine, such as your cloud provider'\''s, open these ports there yourself:'
    T_firewall_for_client='the openfsd client: pilots and controllers'
    T_firewall_for_https='the website, with HTTPS'
    T_firewall_for_website='the website'
    T_firewall_for_unsupported='plaintext FSD (port %s): unencrypted, officially unsupported'
    T_firewall_for_cluster='only from the other core servers'
    T_firewall_caddy_not_installed='Caddy, the web server for it, could not be installed'
    T_firewall_caddy_no_room='Caddy'\''s settings could not be saved (is the disk full?)'
    T_firewall_caddy_refuses='Caddy does not accept the website in %s (%s). That file is as it was'
    T_firewall_caddy_does_not_start='Caddy does not start with the website in %s (sudo journalctl -u caddy). That file is as it was'
    T_legacy_containers_one='%s container %s'
    T_legacy_containers_other='%s containers %s'
    T_legacy_service='the service %s'
    T_legacy_program='the program %s (process %s)'
    T_legacy_and='%s and %s'
    T_legacy_postgres='its PostgreSQL database'
    T_legacy_ask_password='Password of that database (empty for none):'
    T_legacy_no_file='there is no file %s'
    T_legacy_no_database='the old server'\''s database %s is not there'
    T_legacy_no_copy_out='could not copy %s out of the container %s'
    T_legacy_nothing_there='this old server kept its accounts in memory only: there is nothing to bring over'
    T_legacy_bad_source='the old server'\''s DATABASE_SOURCE_NAME has a form that openfsdctl does not know (it is not shown here, because it can have a password in it)'
    T_legacy_unreadable='could not read the old server'\''s %s database: %s'
    T_legacy_unreadable_on='could not read the old server'\''s %s database on %s: %s'
    T_legacy_export_yourself='check that the database runs. If openfsdctl still cannot read it, use %s, then: sudo openfsdctl migrate-legacy EXPORT'
    T_legacy_port_used='port %s is in use by %s (process %s). Stop that program, or choose another port'
    T_legacy_port_used_unknown='port %s is in use by another program. Stop that program, or choose another port'
    T_legacy_another_program='another program'
    T_legacy_bad_name='the name of a file has a tab or a line break in it, which openfsdctl cannot handle: %s'
    T_legacy_cannot_write='could not write to %s (is the disk full?)'
    T_legacy_in_the_way='%s is there already, and it was not changed'
    T_legacy_both_there='both %s and %s are there, and neither was changed'
    T_legacy_no_copy='could not copy %s to %s (is the disk full?). The database is as it was'
    T_legacy_not_replaced='could not put %s in the place of %s (is the disk full?). The database is as it was'
    T_legacy_unknown_process='process %s was not stopped, because openfsdctl could not see how to start it again later'
    T_legacy_nothing_stopped='nothing was stopped'
    T_legacy_stopped_container='stopped the container %s'
    T_legacy_stopped_service='stopped the service %s'
    T_legacy_stopped_program='stopped the program %s (process %s)'
    T_legacy_starts_again='something started the old server again, or took its port. Stop what starts it (a script, or a program that watches it), then try again'
    T_legacy_nothing_to_undo='no older server was replaced on this machine, or it is back already'
    T_legacy_back_server='bringing back %s'
    T_legacy_back_everything='bringing back everything as it was'
    T_legacy_does_not_stop='the new server does not stop'
    T_legacy_new_database_kept='the new server'\''s database is kept: %s'
    T_legacy_made_database_kept='the database this move made is kept: %s'
    T_legacy_back_failed='not everything could be put back, so nothing was started. Free some space or see %s, then: sudo openfsdctl legacy-rollback'
    T_legacy_no_room_for_new='there was no room to keep the new server'\''s program. To try the new server again, install openfsd again'
    T_legacy_back_not_started='not everything could be started again (see above). To try once more: sudo openfsdctl legacy-rollback'
    T_legacy_back_runs='the old server runs again, with its own data as it was'
    T_legacy_back_silent='the old server has its data and was started, but it does not answer on %s yet. Look at its own log'
    T_legacy_back_as_before='everything is as it was before'
    T_legacy_back_not_running='everything is in its place again, but the server does not run: %s. When that is fixed: sudo openfsdctl start'
    T_legacy_back_not_running_unknown='everything is in its place again, but the server does not run: it does not start (is the disk full?). When that is fixed: sudo openfsdctl start'
    T_legacy_busy='another openfsdctl (process %s) is moving this machine'\''s server now. Try again when it has finished'
    T_legacy_cut_short='an earlier move was not finished: putting everything back first'
    T_legacy_started_again='started %s again (its output: %s)'
    T_legacy_retired='the old server is stopped and does not start by itself any more. Nothing of it was deleted'
    T_legacy_retired_program='if a script or a cron job started the old server when the machine starts, remove it there'
    T_legacy_no_record='there is no record of this move in %s'
    T_legacy_old_database_kept='the old server'\''s database is kept: %s'
    T_legacy_own_database_kept='the database this server had is kept: %s'
    T_legacy_move_failed='The move was not finished. Putting everything back...'
    T_legacy_move_undone='Nothing was lost, and everything runs as before. The log: %s'
    T_legacy_move_half_undone='Your data was not changed, but the server does not run as before yet. The log: %s'
    T_member_no_leader='no core server leads'
    T_member_behind='core server %s is off or does not have the newest data yet'
    T_member_silent='core server %s does not say how the others are, so nobody knows whether they can do without it'
    T_member_leader_silent='core server %s, which leads, does not say how the others are, so nobody knows whether they can do without core server %s'
    T_member_name='core server %s'
    T_member_no_majority_one='%s does not answer. If core server %s stops too, too few are left, and nobody can sign in'
    T_member_no_majority_other='%s do not answer. If core server %s stops too, too few are left, and nobody can sign in'
    T_member_only_one='this is the only core server: nobody can sign in for the few seconds until it runs again'
    T_member_only_two='there are only two core servers: nobody can sign in for the few seconds until this one runs again'
    T_member_remove_no_leader='nothing was changed: no core server leads now. More than half of them have to run before one can be removed'
    T_member_remove_others_away_one='nothing was changed: %s is off. Without core server %s as well, too few would be left, and nobody could sign in. Remove the one that is off first: sudo openfsdctl cluster remove %s'
    T_member_remove_others_away_other='nothing was changed: %s are off. Without core server %s as well, too few would be left, and nobody could sign in. Remove one that is off first: sudo openfsdctl cluster remove %s'
    T_member_nobody_to_lead='no other core server can take the lead before the restart'
    T_member_hands_over='core server %s hands the lead to core server %s'
    T_terrain_failed='Hills do not block radio yet, because %s. openfsdctl tries again in a day; to try now: %s'
    T_terrain_no_space='the terrain file needs %s MB of free disk space, and %s has %s'
    T_terrain_no_download='the terrain file could not be downloaded'
    T_terrain_not_written='the terrain file could not be written to %s'
    T_terrain_damaged='the downloaded terrain file is damaged'
    T_terrain_not_placed='the terrain file could not be put in its place'
    T_terrain_cut_short='Hills do not block radio yet, because the download of the terrain file was interrupted three times. The next update tries again. To try now: %s'
    T_terrain_busy='another openfsdctl is downloading the terrain file'
    T_terrain_fetching='downloading the terrain file (%s MB)'
    T_terrain_there='terrain file: %s. The server uses it within a minute, without a restart'
    T_terrain_nothing='nothing to do: the terrain file is here already, or this server uses none (%s)'
    T_terrain_in_background='The heights of the earth, so that hills block radio, are being downloaded in the background (%s MB).'
    T_terrain_giving='giving %s the terrain file from here'
    T_terrain_not_given='%s has no terrain file yet, so hills do not block radio there. The next update of the network tries again'
    T_terrain_step_one='Check that %s has the terrain file'
    T_terrain_step_other='Check that %s have the terrain file'
    T_terrain_step_title='Terrain'
    T_terrain_step_intro='On a server that has the terrain file, hills block radio.'
    T_airports_title='Airports for the sweatbox'
    T_airports_about='With X-Plane'\''s airports, instructors can open every airport of the world in the sweatbox (training simulator).'
    T_airports_licence='The data is under the GNU General Public License, version 2 (GPL 2.0). Everybody may use it. Whoever passes it on has to keep to the licence, and your server passes it on: it sends airports to instructors.'
    T_airports_later='Not now'
    T_airports_later_hint='Nothing is downloaded. An administrator can accept the licence on the website, under Settings.'
    T_airports_read='Read the licence'
    T_airports_read_hint='The whole text of the GPL 2.0.'
    T_airports_accept='Accept the licence and download'
    T_airports_accept_hint='The server downloads the airports in the background (%s MB). The website shows how far it is, under Settings.'
    T_airports_accept_file='Accept the licence'
    T_airports_accept_file_hint='The server reads the airports from the file that its settings name.'
    T_airports_off='Turn them off'
    T_airports_off_hint='Nothing is downloaded, and the website does not offer it.'
    T_airports_licence_title='GNU General Public License, version 2'
    T_airports_licence_at='The text is here: %s'
    T_setting_v2_public_host_label='Public address'
    T_setting_v2_public_host_help='The name or IP address that people connect to. It is part of the join link: after a change, send everybody the new link.'
    T_setting_v2_public_host_default='this machine'\''s address'
    T_setting_v2_link_port_label='Port in the join link'
    T_setting_v2_link_port_help='off: the join link has only the name of the server. If the client port is not 6810, the DNS needs an SRV record: the server'\''s log shows it after the restart. Old clients cannot open a link without a port.'
    T_setting_dns_label='Program that keeps the name (DNS)'
    T_setting_dns_help='The public address, if it is a name, always leads to this server: at each start, and when its IP address changes, this program changes the DNS. route53: the one shipped with openfsd, for Amazon Route 53 (docs/aws.md). Or the full path of your own (docs/v2-server.md). off: you change the DNS yourself.'
    T_setting_dns_ttl_label='Lifetime of the name'\''s address'
    T_setting_dns_ttl_help='How long others may remember the address that the program above has set. With a short time, clients find a new address sooner.'
    T_setting_route53_zone_label='Hosted zone in Route 53'
    T_setting_route53_zone_help='The ID of the hosted zone that has the server'\''s name. With it, the program for Amazon Route 53 needs fewer permissions.'
    T_setting_route53_zone_default='found by the server'\''s name'
    T_setting_v2_hidden_label='Hide the client port'
    T_setting_v2_hidden_help='on: the server answers only programs that have its public key, which is in the join link. Everybody else gets no answer at all. Clients and servers of v2.0.0-rc.1 and older need off.'
    T_setting_v2_hidden_default='on; off in a network of several servers'
    T_setting_v2_listen_label='Client port (encrypted)'
    T_setting_v2_listen_help='Where the openfsd client connects (UDP). The port is part of the join link: after a change, send everybody the new link. off: the openfsd client cannot connect.'
    T_setting_http_addr_label='Website address and port'
    T_setting_http_addr_help='Where people open the website, and where programs use its API. 127.0.0.1:8000: only this machine reaches it, for a web server here that passes the website on.'
    T_setting_fsd_legacy_label='Plaintext FSD (officially unsupported)'
    T_setting_fsd_legacy_help='Lets clients connect without encryption and without the openfsd client. Officially unsupported: others on the way can read passwords, there is no help with it, and it may go away in any release (docs/v2-server.md). off: nobody can connect this way. 127.0.0.1:6809: only programs on this machine. 0.0.0.0:6809: everybody, as after a move from an older openfsd. Put commas between several addresses.'
    T_setting_fsd_addr_label='Plaintext FSD, old name (officially unsupported)'
    T_setting_fsd_addr_help='An older name of the setting fsd_legacy, and officially unsupported like it. If both are set, fsd_legacy counts.'
    T_setting_trusted_proxy_label='Address of the reverse proxy'
    T_setting_trusted_proxy_help='Set this if a web server of your own passes the website on: its IP address. Without it all visitors count as one address, and the limit on sign-ins stops them together. 127.0.0.1: a web server on this machine, such as the Caddy that openfsdctl sets up.'
    T_setting_p2p_label='Direct connections (peer to peer)'
    T_setting_p2p_help='Pilots near each other see each other move with less delay, because their computers connect directly (peer to peer). Only pilots who both chose it take part, and each of the two can see the other'\''s IP address. Security experts from outside have not reviewed it yet.'
    T_setting_handoff_label='Another machine may take over'
    T_setting_handoff_help='on: another machine that has this server'\''s key can take its place while people are online, with all its data. Switch it on before you move the server. Whoever has the key can then also get the whole database.'
    T_setting_take_over_label='Take over from'
    T_setting_take_over_help='The address and port of the server whose place this one takes when it starts. It needs that server'\''s key.'
    T_setting_take_over_as_label='Its address after that'
    T_setting_take_over_as_help='Where clients reach this server once it has taken over: IP address and port. auto: the program that keeps the name in the DNS says it.'
    T_setting_p2p_range_nm_label='Range of direct connections (NM)'
    T_setting_p2p_range_nm_help='Only pilots who are closer to each other than this can have a direct connection.'
    T_setting_p2p_peers_label='Direct connections per pilot'
    T_setting_p2p_peers_help='How many others one pilot can be connected to directly. The positions of everybody else come through the server.'
    T_setting_voice_label='Voice'
    T_setting_voice_help='Pilots, controllers and observers can talk to each other over their radios. off: they can only write messages.'
    T_setting_terrain_label='Terrain file'
    T_setting_terrain_help='The heights of the earth, so that hills block radio (voice). Leave it empty, and openfsdctl downloads the file once (76 MB). off: hills do not block radio, and nothing is downloaded. Or type the path of a terrain file of your own.'
    T_setting_terrain_default='the file openfsdctl downloads'
    T_setting_voice_sunspots_label='Sunspot number'
    T_setting_voice_sunspots_help='Decides how far shortwave (HF) radio reaches at each hour of the day. A higher number stands for a more active sun.'
    T_setting_flight_plan_relink_label='Flight plans are kept for'
    T_setting_flight_plan_relink_help='A pilot who connects again with the same callsign within this time still has the flight plan. After that it has to be filed again.'
    T_setting_metar_url_label='Source of weather reports'
    T_setting_metar_url_help='Where the server gets the weather reports (METAR) for pilots and controllers: a web address with {station} in the place of the airport'\''s code. off: there are no weather reports.'
    T_setting_metar_url_default='US National Weather Service'
    T_setting_winds_url_label='Source of the winds aloft'
    T_setting_winds_url_help='Where the server gets the real winds aloft for the sweatbox: a web address with {date}, {hour} and {step} in it. off: there is no real wind in the sweatbox.'
    T_setting_winds_url_default='NOAA'\''s GFS forecast'
    T_setting_demo_pilots_label='Demo traffic'
    T_setting_demo_pilots_help='Simulated aircraft that the server flies, so that you can see it working. Everybody online sees them. 0: none.'
    T_setting_demo_center_label='Demo traffic centre'
    T_setting_demo_center_help='Where the demo aircraft fly: latitude and longitude in degrees, such as 53.42,-6.27 for Dublin Airport.'
    T_setting_sweatbox_label='Sweatbox (training simulator)'
    T_setting_sweatbox_help='Controllers in training practise with aircraft that the server flies and an instructor steers (docs/sweatbox.md). auto: it is off until an administrator sends the command "sweatbox on" to SWEATBOX. on, off: that command does not count.'
    T_setting_sweatbox_min_rating_label='Sweatbox: rating of instructors'
    T_setting_sweatbox_min_rating_help='The lowest account rating that can steer the aircraft: 5 is C1, 8 is I1, 11 is a supervisor. If it is set here, the command "sweatbox rating" does not count.'
    T_setting_sweatbox_min_rating_default='8 (I1), or as set by command'
    T_setting_airports_label='Sweatbox: X-Plane'\''s airports'
    T_setting_airports_help='With them, instructors can open every airport of the world. ask: an administrator can accept their licence on the website. accept-gpl-2.0: you accept it here, and the server downloads them. off: the server never has them.'
    T_setting_airports_file_label='Sweatbox: file with the airports'
    T_setting_airports_file_help='The path of a file that the server only reads, for example one for several servers. The licence has to be accepted all the same.'
    T_setting_airports_file_default='the file that the server downloads'
    T_setting_airports_url_label='Sweatbox: address of the airports'
    T_setting_airports_url_help='Another web address of the same file. The server checks that nothing in it is different.'
    T_setting_airports_url_default='openfsd'\''s release on GitHub'
    T_setting_sweatbox_sessions_label='Sweatbox: training sessions'
    T_setting_sweatbox_sessions_help='How many training sessions there can be at the same time.'
    T_setting_sweatbox_aircraft_label='Sweatbox: aircraft per session'
    T_setting_sweatbox_aircraft_help='How many aircraft one training session can have.'
    T_setting_sweatbox_total_label='Sweatbox: aircraft in all'
    T_setting_sweatbox_total_help='How many aircraft all training sessions together can have.'
    T_setting_sweatbox_library_mb_label='Sweatbox: library (MB)'
    T_setting_sweatbox_library_mb_help='The space in the database for airports, scenarios and saved sessions. One account can use an eighth of it.'
    T_setting_v2_max_sessions_label='People online at most'
    T_setting_v2_max_sessions_help='When this many are online, the server is full and refuses more. 0: no limit.'
    T_setting_v2_max_per_ip_label='Connections per IP address'
    T_setting_v2_max_per_ip_help='How many can be online from one IP address. Raise it for an event where even more people share one internet connection. 0: no limit.'
    T_setting_v2_logins_per_min_label='Wrong passwords a minute per IP address'
    T_setting_v2_logins_per_min_help='Makes it slow to guess passwords. Right ones do not count. One address can use all of them at once. 0: no limit, and none of the other limits per address either, which is only for load tests.'
    T_setting_v2_handshakes_per_s_label='New connections per second'
    T_setting_v2_handshakes_per_s_help='When very many people connect at once, for example after a restart, the rest wait and try again by themselves, and those already online notice nothing. 0: no limit.'
    T_setting_v2_handshakes_per_s_default='500 to 2000, by CPUs'
    T_setting_fsd_max_clients_label='Plaintext FSD connections (officially unsupported)'
    T_setting_fsd_max_clients_help='How many can be online this way. 0: no limit. Connecting this way is officially unsupported.'
    T_setting_fsd_max_per_ip_label='Plaintext FSD per address (officially unsupported)'
    T_setting_fsd_max_per_ip_help='How many can be online this way from one IP address, or from one /64 network with IPv6. 0: no limit. Connecting this way is officially unsupported.'
    T_setting_fsd_logins_per_min_label='Plaintext FSD sign-ins (officially unsupported)'
    T_setting_fsd_logins_per_min_help='How many wrong passwords one IP address can try this way in a minute. 0: no limit. Connecting this way is officially unsupported.'
    T_setting_fsd_idle_timeout_label='Plaintext FSD idle time (officially unsupported)'
    T_setting_fsd_idle_timeout_help='A client that sends nothing for this long is disconnected. Connecting this way is officially unsupported.'
    T_setting_auth_queue_label='Sign-ins waiting at most'
    T_setting_auth_queue_help='When many people sign in at once, this many wait until their password is checked. The server refuses more as busy, and the openfsd client tries again by itself.'
    T_setting_fsd_flush_ms_label='Collect positions for (ms)'
    T_setting_fsd_flush_ms_help='For plaintext FSD (officially unsupported): positions wait up to this long and are then sent together, which is less work for the server. 0: each one is sent at once.'
    T_setting_fsd_flush_leading_label='Send at once after a pause'
    T_setting_fsd_flush_leading_help='For plaintext FSD (officially unsupported). 1: after a pause, the first position is sent at once, and only those after it wait to be collected. 0: all of them wait.'
    T_setting_fsd_tiers_label='Fast positions by distance'
    T_setting_fsd_tiers_help='For plaintext FSD (officially unsupported): pilots far from each other get each other'\''s fast positions less often, so the server sends less. off: every position goes to everybody in range. Or your own pairs of distance (NM) and time (ms), such as 5:400,15:1200,*:2400.'
    T_setting_fsd_write_threads_label='Threads that send, at most'
    T_setting_fsd_write_threads_help='For plaintext FSD (officially unsupported): so many threads can help the main thread to send to many clients. One starts only when the main thread is very busy. 0: it always works alone.'
    T_setting_fsd_write_threads_default='CPUs minus 1, at most 7'
    T_setting_overload_loop_lag_ms_label='Overload: delay (ms)'
    T_setting_overload_loop_lag_ms_help='If the server is later with its work than this, it counts as overloaded and refuses new sign-ins for a while (see overload_shed). 0: not checked.'
    T_setting_overload_store_ms_label='Overload: database answer (ms)'
    T_setting_overload_store_ms_help='If the database takes longer than this to answer, the server counts as overloaded and refuses new sign-ins for a while (see overload_shed). 0: not checked.'
    T_setting_overload_queue_label='Overload: jobs waiting'
    T_setting_overload_queue_help='If more work for the database and more passwords to check are waiting than this, the server counts as overloaded and refuses new sign-ins for a while (see overload_shed). 0: not checked.'
    T_setting_overload_backlog_mb_label='Overload: data waiting (MB)'
    T_setting_overload_backlog_mb_help='If more data than this waits to be sent to people on plaintext FSD (officially unsupported), the server counts as overloaded and refuses new sign-ins for a while (see overload_shed). 0: not checked.'
    T_setting_overload_shed_label='Refuse sign-ins while overloaded'
    T_setting_overload_shed_help='on: nobody new can sign in while the server is overloaded, so that it recovers for the people online, who stay. off: people can sign in, and it might get slower for everybody.'
    T_setting_shutdown_grace_ms_label='Wait when stopping (ms)'
    T_setting_shutdown_grace_ms_help='When the server stops or restarts, it waits at most this long until everybody online has been told.'
    T_setting_restart_quiet_label='Hide restarts for (seconds)'
    T_setting_restart_quiet_help='When the server restarts, the programs of the people online show nothing for this long, and go on by themselves once it is back. 0: they say at once that the connection is lost.'
    T_setting_metrics_token_label='Metrics token'
    T_setting_metrics_token_help='A password for a monitoring program, such as Prometheus, that reads /metrics from another machine. Without it, only this machine can read /metrics.'
    T_setting_metrics_token_default='none'
    T_setting_backup_dir_label='Backup folder'
    T_setting_backup_dir_help='Where the automatic backups go. It has to be in /var/lib/openfsd: systemd lets the server write nowhere else.'
    T_setting_backup_interval_label='Backup interval'
    T_setting_backup_interval_help='How often the server makes a backup of the database, such as 30m, 6h or 1d. If the database is damaged, what changed since the last backup is lost. off: no automatic backups.'
    T_setting_backup_keep_label='Backups kept'
    T_setting_backup_keep_help='How many automatic backups there are. With each new one the oldest are deleted, so a lower number deletes backups.'
    T_setting_db_label='Database'
    T_setting_db_help='Where the accounts and all other data are: a SQLite file, or postgres://... if this openfsd was built with PostgreSQL. A change does not move the data: with a new file the server starts without your accounts.'
    T_setting_store_label='Database, second name'
    T_setting_store_help='The same as the setting db. If both are set, this one counts.'
    T_setting_update_notice_label='Update notice file'
    T_setting_update_notice_help='openfsdctl writes the number of a newer version into this file, and the server tells administrators about it when they connect.'
    T_setting_update_notice_default='beside the database'
    T_setting_v2_key_label='Server key file'
    T_setting_v2_key_help='Every join link belongs to this key. If the file is lost, no join link works any more, so keep a copy of it with your backups.'
    T_setting_v2_key_default='beside the database'
    T_setting_log_file_label='Log file'
    T_setting_log_file_help='The log goes into this file, not into the journal. The file has to be in /var/lib/openfsd: systemd lets the server write nowhere else.'
    T_setting_log_file_default='the journal'
    T_setting_role_label='Role'
    T_setting_role_help='What this server does in its network: all (everything), core (keeps the accounts), edge (people connect to it) or relay (passes data on between regions). The Network screen sets it.'
    T_setting_core_label='Join links of the core servers'
    T_setting_core_help='For an edge server or a relay: the core servers it belongs to, which keep the accounts.'
    T_setting_edge_keys_label='Keys of edge servers and relays'
    T_setting_edge_keys_help='For a core server: only edge servers and relays with one of these keys can join the network.'
    T_setting_edge_id_label='Edge number'
    T_setting_edge_id_help='Every edge server and every relay in a network has a number of its own.'
    T_setting_region_label='Region'
    T_setting_region_help='The part of the world this server is in, by a name of your choice. A relay passes data on for the edge servers of its own region.'
    T_setting_relay_policy_label='Use of relays'
    T_setting_relay_policy_help='How an edge server exchanges data with the other edge servers. auto: with those of other regions through a relay, with its own region directly. always: through relays. never: directly.'
    T_setting_margin_nm_label='Edge server margin (NM)'
    T_setting_margin_nm_help='An edge server gets the traffic this far beyond what the people on it can see, so that aircraft are there before they come into view. A higher number means more data between the servers.'
    T_setting_canary_label='Test clients'
    T_setting_canary_help='For test clients that check whether people can connect. This version does not use it yet.'
    T_setting_cluster_id_label='Core servers: common name'
    T_setting_cluster_id_help='It is the same on all core servers that share their data.'
    T_setting_cluster_node_id_label='Core servers: number of this one'
    T_setting_cluster_node_id_help='Each core server has its own. The number of one that was removed is never used again.'
    T_setting_cluster_peers_label='Core servers: list'
    T_setting_cluster_listen_label='Core servers: address of this one'
    T_setting_cluster_listen_help='Where the other core servers reach this one (UDP).'
    T_setting_cluster_listen_default='as in the list'
    T_setting_cluster_dir_label='Core servers: data folder'
    T_setting_cluster_dir_help='This server'\''s copy of the data that the core servers share, and its keys.'
    T_setting_cluster_key_label='Core servers: key file'
    T_setting_cluster_key_help='The key by which the other core servers know this one. It is secret.'
    T_setting_cluster_key_default='in the data folder'
    T_setting_cluster_spare_after_label='A spare takes over after'
    T_setting_cluster_spare_after_help='When a core server has been off for this long, a spare takes its place. off: a spare never does.'
    T_validate_one_line='one line'
    T_validate_whole_number='a whole number'
    T_validate_whole_number_range='a whole number from %s to %s'
    T_validate_number_range='a number from %s to %s'
    T_validate_zero_or_one='0 or 1'
    T_validate_on_or_off='on or off'
    T_validate_duration='a time such as 90s, 30m, 6h or 1d'
    T_validate_at_least='at least %s'
    T_validate_at_most='at most %s'
    T_validate_website_needed='an address and a port, not off: openfsdctl asks the website whether the server is healthy. 127.0.0.1:8000 hides it from everybody else'
    T_validate_eight_addresses='at most 8 addresses'
    T_validate_commas='commas between the addresses'
    T_validate_listen='an address and port such as 192.0.2.7:6810, or :8000 for every address'
    T_validate_listen_or_off='an address and port such as 192.0.2.7:6810, or :6810 for every address, or off'
    T_validate_listen_fsd='an address and port such as 127.0.0.1:6809 (officially unsupported), several with commas between them, or off'
    T_validate_host='a name or an IP address, without a port, such as fsd.example.org'
    T_validate_ip='an IP address such as 127.0.0.1'
    T_validate_latlon='a latitude from -80 to 80, a comma and a longitude from -180 to 180, such as 53.42,-6.27'
    T_validate_metar='off, or a web address with {station} in it once, after the host name, such as https://example.org/metar/{station}'
    T_validate_winds='off, or a web address with {date}, {hour} and {step} in it, after the host name, such as https://example.org/gfs.{date}/{hour}/f{step}'
    T_validate_airports='a web address that begins with https://, such as https://example.org/airports-1.bin'
    T_validate_dns='off, route53, or the full path of a program, such as /usr/local/bin/my-dns'
    T_validate_zone='the ID of a hosted zone, such as Z0123456789ABCDEFGHIJ'
    T_validate_tiers='default, off, or up to 8 pairs of a distance (NM) and a time (ms), each longer than the one before and * as the last distance, such as 5:400,15:1200,*:2400'
    T_validate_one_of='one of %s'
    T_nodecmd_error='%serror:%s %s'
    T_nodecmd_usage='Usage: openfsdctl %s'
    T_nodecmd_more='More: openfsdctl help %s'
    T_nodecmd_all_commands='All commands: openfsdctl help'
    T_nodecmd_unknown_option='this command has no option "%s"'
    T_nodecmd_unknown_argument='this command does not take "%s"'
    T_nodecmd_needs_value='%s needs a value after it'
    T_nodecmd_ask='%s [y/N]'
    T_nodecmd_ask_no_terminal='nothing was changed, because there is no terminal to ask on. To do it without a question, add --yes'
    T_nodecmd_ask_no='Nothing was changed.'
    T_nodecmd_no_sudo='run this as root, because sudo is not installed'
    T_nodecmd_needs_root='only root can do this: sudo openfsdctl %s'
    T_nodecmd_no_setting='there is no setting "%s". To see all of them: openfsdctl settings'
    T_nodecmd_no_setting_nearest='there is no setting "%s". Did you mean %s? To see all of them: openfsdctl settings'
    T_nodecmd_needs_restart='nothing was changed, because the server cannot restart now: %s'
    T_nodecmd_needs_restart_force='nothing was changed, because the server cannot restart now: %s. To do it all the same, add --force'
    T_nodecmd_which_shell='this needs the name of the shell, and there is only one: openfsdctl completion bash'
    T_nodecmd_set_expected_lines='each line has to be NAME=VALUE'
    T_nodecmd_set_expected_pair='"%s" is not NAME=VALUE'
    T_nodecmd_set_nothing='this needs at least one NAME=VALUE'
    T_nodecmd_set_not_a_setting='"%s" is not a setting of the server'
    T_nodecmd_set_expected='%s: expected %s'
    T_nodecmd_set_managed='warning: openfsdctl itself sets %s when several servers become a network (Network, or openfsdctl fleet). With a wrong value this server cannot reach the others'
    T_nodecmd_set_no_change='nothing was changed: the settings have these values already'
    T_nodecmd_set_done='set %s'
    T_nodecmd_set_unset_which='this needs the name of a setting'
    T_nodecmd_set_unset_no_change='nothing was changed: the default applies already'
    T_nodecmd_set_unset_done='%s is back to its default'
    T_nodecmd_set_get_one='this needs the name of one setting'
    T_nodecmd_service_runs_already='openfsd runs already'
    T_nodecmd_service_runs='openfsd runs'
    T_nodecmd_service_runs_again='openfsd runs again'
    T_nodecmd_service_not_stopped='openfsd could not be stopped. What systemd says: sudo systemctl status openfsd'
    T_nodecmd_service_stopped_enabled='openfsd is stopped. It starts again when this machine starts, or with: sudo openfsdctl start'
    T_nodecmd_service_stopped='openfsd is stopped. To start it again: sudo openfsdctl start'
    T_nodecmd_service_not_restarting='the server was not restarted: %s. To restart it all the same: sudo openfsdctl restart --force'
    T_nodecmd_service_logs_number='-n needs a number of lines, such as -n 50'
    T_nodecmd_service_logs_from='from %s. What systemd says about the service: sudo journalctl -u openfsd'
    T_nodecmd_service_logs_no_file='the server has not written its log file %s yet. What systemd says:'
    T_nodecmd_backup_one_file='this takes one FILE at most'
    T_nodecmd_backup_postgres='this server'\''s database is PostgreSQL: back it up with PostgreSQL'\''s own tools (pg_dump)'
    T_nodecmd_backup_no_folder='there is no folder "%s"'
    T_nodecmd_backup_not_a_file='"%s" is not a file'
    T_nodecmd_backup_failed='no backup was made'
    T_nodecmd_backup_failed_kept='no backup was made; %s is still the one from before'
    T_nodecmd_backup_is_database='%s is the server'\''s database itself, so a backup cannot go there. Nothing was changed. Choose another name'
    T_nodecmd_backup_is_kept_aside='openfsdctl itself uses names such as %s, for old copies of the database. Nothing was changed. Choose another name'
    T_nodecmd_backup_is_no_backup='there is a file %s already, and it is not a backup. Nothing was changed. Choose another name'
    T_nodecmd_backup_kind_aside='left by a restore or an update'
    T_nodecmd_backup_kind_scheduled='automatic'
    T_nodecmd_backup_kind_by_hand='by hand'
    T_nodecmd_backup_kind_by_hand_group='by hand (the core servers'\'' data)'
    T_nodecmd_backup_kind_before_restore='before a restore'
    T_nodecmd_backup_kind_to_fetch='made for another computer'
    T_nodecmd_backup_kind_before_update='before the update from %s'
    T_nodecmd_backup_size_kb='%s KB'
    T_nodecmd_backup_size_mb='%s MB'
    T_nodecmd_backup_size_gb='%s GB'
    T_nodecmd_backup_none='There is no backup yet. To make one: sudo openfsdctl backup'
    T_nodecmd_restore_group='one of several core servers cannot restore a backup alone. How to do it for all of them: docs/runbook.md'
    T_nodecmd_restore_postgres='this server'\''s database is PostgreSQL: restore it with PostgreSQL'\''s own tools (pg_restore)'
    T_nodecmd_restore_no_backup='there is no backup "%s". To see all of them: sudo openfsdctl backups'
    T_nodecmd_restore_damaged='%s is damaged, or it is not a database. Nothing was changed'
    T_nodecmd_restore_not_ours='%s is not a database of openfsd. Nothing was changed'
    T_nodecmd_restore_question='Replace the database with %s? Everybody is disconnected, and what changed since that backup is lost: new accounts, passwords, ratings, flight plans, the server'\''s name and welcome message. The data you have now is kept, so you can go back.'
    T_nodecmd_restore_not_placed='nothing was restored: the backup could not be put in place (is the disk full?). The server has the data it had before'
    T_nodecmd_restore_undoing='the server is not healthy with this backup (%s): putting back the data from before'
    T_nodecmd_restore_undone='nothing was restored: the server does not run with this backup (%s). It runs again with the data it had before'
    T_nodecmd_restore_undone_broken='nothing was restored: the server did not run with this backup (%s), and it does not run with the data it had before either: %s'
    T_nodecmd_restore_done='restored: the server runs with the data of %s. The data from before is kept as %s'
    T_nodecmd_uninstall_nothing_here='there is no openfsd on this machine'
    T_nodecmd_uninstall_move_open='nothing was removed, because a move from an older server is not finished (see above)'
    T_nodecmd_uninstall_old_stays='the older server this one replaced stays stopped, with its files where they are. To have it back, install openfsd again and run: sudo openfsdctl legacy-rollback'
    T_nodecmd_uninstall_website_gone='the website was removed from Caddy'
    T_nodecmd_uninstall_done='openfsd is removed. Kept: the accounts and backups in %s, the settings in %s, and the log %s. If you install openfsd again, it uses them'
    T_nodecmd_uninstall_done_purged='openfsd is removed, with its accounts, backups and settings'
    T_nodecmd_uninstall_left='not removed:'
    T_nodecmd_uninstall_left_service='the service openfsd.service, which belongs to an older server'
    T_nodecmd_uninstall_left_caddy='the web server Caddy, which was installed for HTTPS (your package manager removes it)'
    T_nodecmd_uninstall_left_program='%s: an older server'\''s program'
    T_nodecmd_uninstall_left_data='%s: an older server'\''s data is or was in it (this server'\''s own files there: openfsd-v2.key, backups, *.new-server.*)'
    T_nodecmd_uninstall_left_user='the user %s, which might have been here before openfsd'
    T_nodecmd_uninstall_left_from_before='%s: it was here before openfsd was installed'
    T_nodecmd_uninstall_left_programs='%s: programs and tools'
    T_nodecmd_uninstall_left_old_database='%s: an older server'\''s database'
    T_nodecmd_uninstall_left_settings='%s: the settings, and what is kept of an older server'
    T_nodecmd_uninstall_intro='This removes openfsd from this machine:'
    T_nodecmd_uninstall_stops='the server stops'
    T_nodecmd_uninstall_stops_online='the server stops (people online now: %s)'
    T_nodecmd_uninstall_deletes='its program, its service and openfsdctl are deleted'
    T_nodecmd_uninstall_closes_ports='the ports it opened in the firewall are closed again: %s'
    T_nodecmd_uninstall_website='its website is removed from the web server Caddy (HTTPS)'
    T_nodecmd_uninstall_data='all its data is deleted for good: the accounts, every backup in %s, the settings, and the server'\''s key, so that its join link never works again'
    T_nodecmd_uninstall_data_count_one='all its data is deleted for good: %s account, every backup in %s, the settings, and the server'\''s key, so that its join link never works again'
    T_nodecmd_uninstall_data_count_other='all its data is deleted for good: %s accounts, every backup in %s, the settings, and the server'\''s key, so that its join link never works again'
    T_nodecmd_uninstall_keeps='The accounts and the backups in %s are kept, and so are the settings in %s. If you install openfsd again, the server is as it was.'
    T_nodecmd_uninstall_keeps_count_one='%s account and the backups in %s are kept, and so are the settings in %s. If you install openfsd again, the server is as it was.'
    T_nodecmd_uninstall_keeps_count_other='%s accounts and the backups in %s are kept, and so are the settings in %s. If you install openfsd again, the server is as it was.'
    T_nodecmd_uninstall_in_network='It belongs to the network %s. Remove it there first (in the console: Network), or the other servers go on looking for it.'
    T_nodecmd_uninstall_question='Remove openfsd?'
    T_nodecmd_uninstall_question_purge='This cannot be undone. To keep a copy, answer n and make a backup in another folder:
  sudo openfsdctl backup FILE
Delete everything?'
    T_nodecmd_settings_one_word='this takes one word at most'
    T_nodecmd_settings_not_set='not set'
    T_nodecmd_settings_hidden='(hidden)'
    T_nodecmd_settings_none='there is no setting with "%s" in its name. To see all of them: openfsdctl settings'
    T_nodecmd_settings_all_default='Every setting is at its default.'
    T_nodecmd_settings_hint='Explained: openfsdctl settings WORD    Change: openfsdctl set NAME=VALUE'
    T_nodecmd_settings_group_managed='Set by openfsdctl itself (roles, core servers)'
    T_nodecmd_status_not_installed='openfsd is not installed on this machine. To install it: sudo openfsdctl install'
    T_nodecmd_status_head='%sopenfsd%s on %s: %s'
    T_nodecmd_status_head_since='%sopenfsd%s on %s: %s since %s'
    T_nodecmd_status_row_problem='Problem'
    T_nodecmd_status_row_online='Online'
    T_nodecmd_status_online_one='%s person'
    T_nodecmd_status_online_other='%s people'
    T_nodecmd_status_row_start='Start it'
    T_nodecmd_status_row_find_out='See why'
    T_nodecmd_status_row_role='Role'
    T_nodecmd_status_role_edge='%s (edge %s)'
    T_nodecmd_status_row_cluster='Core'
    T_nodecmd_status_cluster_ok='%s, core server %s, working'
    T_nodecmd_status_cluster_bad='%s, core server %s: too few core servers answer, so nothing can be saved'
    T_nodecmd_status_row_port='Port %s'
    T_nodecmd_status_port_open='open for plaintext FSD: unencrypted, officially unsupported'
    T_nodecmd_status_row_version='Version'
    T_nodecmd_status_version_out='%s, %s%s is out%s: sudo openfsdctl update'
    T_nodecmd_status_version_newest='%s, the newest release'
    T_nodecmd_status_version_newest_when='%s, the newest release when it last looked, %s'
    T_nodecmd_status_not_root='Settings, updates and backups are left out: only root can read them (sudo openfsdctl status)'
    T_nodecmd_status_row_updates='Updates'
    T_nodecmd_status_updates_on='automatic (%s)'
    T_nodecmd_status_updates_off='by hand. To make them automatic: sudo openfsdctl auto-update on'
    T_nodecmd_status_row_undone='Undone'
    T_nodecmd_status_row_backup='Backup'
    T_nodecmd_status_backup_newest='newest from %s'
    T_nodecmd_status_backup_none='%snone yet%s: sudo openfsdctl backup'
    T_nodecmd_status_row_disk='Disk'
    T_nodecmd_status_disk_low='%sonly %s MB are free%s'
    T_nodecmd_status_row_clock='Clock'
    T_nodecmd_status_clock_wrong='%snot synchronised, so it might be wrong%s: sudo timedatectl set-ntp true'
    T_nodecmd_status_join_link='The join link for your users:'
    T_setup_title='Setup'
    T_setup_step_of='step %s of %s'
    T_setup_looking='Looking at this machine'
    T_setup_check_no_name='Enter a name.'
    T_setup_check_no_colon='The name cannot have a colon (:) in it.'
    T_setup_check_name_long='The name can have at most 63 characters.'
    T_setup_check_host='Enter a name or an IP address without a port, such as fsd.example.org or 203.0.113.10.'
    T_setup_check_password='The password must have 8 to 72 characters.'
    T_setup_check_domain_is_ip='This is an IP address. Enter a name, such as fsd.example.org.'
    T_setup_check_domain='Enter a full domain name, such as fsd.example.org.'
    T_setup_check_port='Enter a number from 1 to 65535.'
    T_setup_welcome_intro='%sWelcome.%s openfsd connects people who fly in simulators and people who control air traffic, so that they meet in one airspace. This machine becomes a server for them.'
    T_setup_welcome_questions='The setup asks a few questions, which takes about two minutes. The server is installed but does not run yet: it starts after the last question, when you say so. You can change every answer later with %s.'
    T_setup_welcome_version='openfsd %s on %s'
    T_setup_welcome_keys='%s start  esc quit'
    T_setup_old_pick='An older openfsd server is on this machine'
    T_setup_old_pick_hint='If you move over from it, its users keep their accounts.'
    T_setup_old_keep_own='Keep the accounts this server has'
    T_setup_old_keep_own_hint='The older server is not changed.'
    T_setup_old_pick_empty='%s: nothing to bring over'
    T_setup_old_pick_empty_hint='It kept its accounts in memory only.'
    T_setup_old_pick_move='Move over from %s'
    T_setup_old_pick_data='Its data is in %s.'
    T_setup_old_pick_data_postgres='Its data is in its PostgreSQL database.'
    T_setup_old_pick_data_mysql='Its data is in its MySQL database.'
    T_setup_old_pick_data_container='Its data is in its container.'
    T_setup_old_go_on='Go on with the accounts the new server had'
    T_setup_old_go_on_hint='They are as they were when you went back to the older server. Stop that server yourself first, because both use the same ports.'
    T_setup_old_fresh='Start with new accounts'
    T_setup_old_fresh_hint='The older server is not changed. Stop it yourself before you start this one, because both use the same ports.'
    T_setup_old_empty='Nothing to bring over'
    T_setup_old_empty_text='That server kept its accounts in memory only, so they are gone when it stops. Choose "Start with new accounts", and stop the old server yourself first, because both use the same ports.'
    T_setup_old_reading='Reading the old server'\''s accounts'
    T_setup_old_unreadable='The old server'\''s data could not be read'
    T_setup_old_unreadable_text='Nothing was changed. %s'
    T_setup_old_no_database='There is no database file there'
    T_setup_old_no_database_text='%s is not a file. After --migrate, type the path of the old server'\''s openfsd.db. An older server on this machine is found without --migrate.'
    T_setup_old_move='Move your server to the new openfsd'
    T_setup_old_found_one='Found: %s, with %s account.'
    T_setup_old_found_other='Found: %s, with %s accounts.'
    T_setup_old_all_come_mysql='The accounts are brought over. The FSD password then works on the website too.'
    T_setup_old_all_come='The accounts are brought over with their passwords.'
    T_setup_old_answers='Name: %s. Address: %s, website %s'
    T_setup_old_answers_own_address='Name: %s. Address: %s (this machine'\''s), website %s'
    T_setup_old_port_stays='Port %s stays open, so nobody is cut off. Connecting there is officially unsupported.'
    T_setup_old_port_closed='Encrypted only: the clients that people have now cannot connect any more.'
    T_setup_old_new='New: %s.'
    T_setup_old_new_encryption='encryption (UDP %s)'
    T_setup_old_new_backups='a backup %s'
    T_setup_old_new_updates='automatic updates'
    T_setup_old_new_firewall='its ports opened in %s'
    T_setup_old_new_https='HTTPS for %s with a free certificate'
    T_setup_old_move_now='Move over now'
    T_setup_old_move_now_safe='The old server is stopped, not deleted, and started again if anything fails.'
    T_setup_old_move_now_hint='You can go back later.'
    T_setup_old_change='Change something first'
    T_setup_old_change_hint='Name, address, HTTPS, ports, backups and updates.'
    T_setup_old_other='Use other accounts'
    T_setup_old_other_hint='Start with new accounts, or bring over those of another server.'
    T_setup_old_quit='Quit'
    T_setup_old_quit_hint='Nothing is changed. The old server stays as it is.'
    T_setup_name_title='Name your server'
    T_setup_name_hint='People see this name in their client and on the website, for example DUBLIN or VIRTUAL-OPS. You can change it later.'
    T_setup_addr_title='How will people reach this server?'
    T_setup_addr_hint='The address is in the join link that you send people. If you change it later, everybody needs the new link.'
    T_setup_addr_keep='Keep the address it has: %s'
    T_setup_addr_keep_hint='Nobody has to change anything.'
    T_setup_addr_keep_website='The website stays at %s.'
    T_setup_addr_domain='A domain name, such as fsd.example.org'
    T_setup_addr_domain_hint='Best if you have one: it stays the same when the server moves to another machine, and the website can have HTTPS with a free certificate.'
    T_setup_addr_private='This machine'\''s address: %s'
    T_setup_addr_private_hint='Only people in the same home or club network can connect. For people on the internet, choose a domain name, or choose "Another address" and type your router'\''s public address.'
    T_setup_addr_internet='The internet address: %s'
    T_setup_addr_internet_router_hint='This machine is behind a router or cloud firewall, as %s. Forward or open its ports there. The setup lists them at the end.'
    T_setup_addr_internet_hint='People can connect at once. The website has no HTTPS then: others on the way can read passwords that are typed there.'
    T_setup_addr_local='Only the local network: %s'
    T_setup_addr_local_hint='For people in the same home or club network. Nobody else can connect.'
    T_setup_addr_other='Another address'
    T_setup_addr_other_hint='You type a name or an IP address.'
    T_setup_addr_other_title='The address people use'
    T_setup_addr_other_text='A name or an IP address that leads to this machine, without a port.'
    T_setup_domain_title='Your domain name'
    T_setup_domain_hint='People connect to this name, for example fsd.example.org. It has to lead to this machine: where you manage the domain, add a DNS record of type %s with this name and the value %s. You can also do that after the setup.'
    T_setup_domain_hint_unknown='People connect to this name, for example fsd.example.org. It has to lead to this machine: where you manage the domain, add a DNS record of type A (IPv4) or AAAA (IPv6) with this name and the machine'\''s public address as the value. You can also do that after the setup.'
    T_setup_domain_looking_up='Looking up %s'
    T_setup_domain_nowhere='That name has no address yet'
    T_setup_domain_nowhere_text='DNS has no address for %s. Add the record now (type %s, value %s), and go on with the setup meanwhile. It takes minutes, sometimes hours, until everybody sees it. From then on people can connect, and HTTPS works.'
    T_setup_domain_nowhere_text_unknown='DNS has no address for %s. Add the record now (type A or AAAA, with this machine'\''s public address as the value), and go on with the setup meanwhile. It takes minutes, sometimes hours, until everybody sees it. From then on people can connect, and HTTPS works.'
    T_setup_domain_go_on='Go on'
    T_setup_domain_again='Type another name'
    T_setup_domain_elsewhere='That name leads to another machine'
    T_setup_domain_elsewhere_text='%s leads to %s, but this server is at %s. Nobody can connect with that name until its DNS record says %s. If a proxy such as Cloudflare'\''s is in between, turn it off for this name: the openfsd client uses UDP, which it does not pass on.'
    T_setup_domain_use_anyway='Use this name'
    T_setup_https_title='HTTPS for the website?'
    T_setup_https_hint='People type their passwords on the website. HTTPS keeps them private.'
    T_setup_https_yes='With HTTPS (recommended)'
    T_setup_https_yes_hint='Ports 80 and 443 must be open to the internet. The website is at https://%s with a free certificate, through a small web server, Caddy, which is installed for it.'
    T_setup_https_no='Without HTTPS'
    T_setup_https_no_hint='The website is at http://%s:%s, and others on the way can read passwords typed there. You can add HTTPS later.'
    T_setup_https_used='Another program uses port %s. HTTPS needs ports 80 and 443 for the web server Caddy.'
    T_setup_https_used_process='The program %s (process %s) uses port %s. HTTPS needs ports 80 and 443 for the web server Caddy.'
    T_setup_https_again='Check again'
    T_setup_https_again_hint='Choose this when you have stopped that program or given it another port.'
    T_setup_https_without='Go on without HTTPS'
    T_setup_https_without_hint='The website is at http://%s:%s. If that program is a web server, it can pass the website on with its own HTTPS: see "Behind your own web server" in docs/install.md.'
    T_setup_https_why_nowhere='%s has no address yet. It needs a DNS record of type %s with the value %s'
    T_setup_https_why_nowhere_unknown='%s has no address yet. It needs a DNS record of type A or AAAA with this machine'\''s public address as the value'
    T_setup_https_why_ports='the certificate has not come yet. Ports 80 and 443 of this machine must be open to the internet'
    T_setup_https_why_ports_router='the certificate has not come yet. Ports 80 and 443 of this machine must be open to the internet, in the router or cloud firewall too'
    T_setup_https_why_which='the certificate has not come yet. %s leads to %s: that must be this server, with ports 80 and 443 open to the internet'
    T_setup_https_why_elsewhere='%s leads to %s, but this server is at %s. Its DNS record must say %s'
    T_setup_https_none_yet='no HTTPS yet: %s'
    T_setup_https_waiting='waiting for the certificate'
    T_setup_port_used='Port %s is in use'
    T_setup_port_used_website='Another program uses port %s, and the website needs a port of its own.'
    T_setup_port_used_website_process='The program %s (process %s) uses port %s, and the website needs a port of its own.'
    T_setup_port_used_client='Another program uses port %s, and the openfsd client needs a port of its own.'
    T_setup_port_used_client_process='The program %s (process %s) uses port %s, and the openfsd client needs a port of its own.'
    T_setup_port_use='Use port %s instead'
    T_setup_port_use_website_hint='The website'\''s address then ends in :%s.'
    T_setup_port_use_client_hint='The port is part of the join link, so nobody has to type it.'
    T_setup_port_type='Type another port'
    T_setup_port_again='Check again'
    T_setup_port_again_hint='Choose this when you have stopped that program.'
    T_setup_port_type_website='The port for the website'
    T_setup_port_type_client='The port for the openfsd client'
    T_setup_port_type_hint='A number from 1 to 65535, of a port that no other program on this machine uses.'
    T_setup_port_website='The website'\''s port'
    T_setup_port_website_hint='People open the website at http://%s:PORT. If you have no reason to change it, leave it at %s.'
    T_setup_port_client_hint='The openfsd client connects to this UDP port. It is part of the join link: after a change, send everybody the new link. The usual port is 6810.'
    T_setup_clients_title='How should clients connect?'
    T_setup_clients_hint='The users of your old server connect without encryption.'
    T_setup_clients_keep='Keep the old port open for now'
    T_setup_clients_keep_hint='Port %s stays open: nobody is cut off today. It is officially unsupported and unencrypted, and may go away in any release. Move people to the openfsd client, then close it.'
    T_setup_clients_encrypted='Encrypted only'
    T_setup_clients_encrypted_hint='Your users cannot connect any more until each of them has changed to the openfsd client.'
    T_setup_clients_port_title='The old port %s (officially unsupported)'
    T_setup_clients_port_hint='Clients can connect there without encryption and without the openfsd client.'
    T_setup_clients_close='Close it: encrypted only'
    T_setup_clients_close_hint='Pilots and controllers can then connect only with the openfsd client.'
    T_setup_clients_leave='Leave it open (officially unsupported)'
    T_setup_clients_leave_hint='It is unencrypted: others on the way can read passwords. There is no help with it, and it may go away in any release.'
    T_setup_admin_title='Administrator password'
    T_setup_admin_hint_keep='With this password you sign in on the website. Your CID (your account number) is 1. Type 8 to 72 characters, or leave it empty to keep the first password. The setup shows that one at the end.'
    T_setup_admin_hint_random='With this password you sign in on the website. Your CID (your account number) is 1. Type 8 to 72 characters, or leave it empty to get a random password. The setup shows that one at the end.'
    T_setup_admin_again='Administrator password, again'
    T_setup_admin_again_hint='Type it once more, in case there was a typing mistake.'
    T_setup_admin_different='The two passwords were not the same. Type both again.'
    T_setup_extras_title='Extras'
    T_setup_extras_hint='The space bar turns an item on or off. You can change all of them later.'
    T_setup_extras_backups='Automatic backups'
    T_setup_extras_backups_hint='The database is copied %s. The newest %s copies are kept, in %s.'
    T_setup_extras_every_hour='every hour'
    T_setup_extras_every_hours_one='every %s hour'
    T_setup_extras_every_hours_other='every %s hours'
    T_setup_extras_every_minutes_one='every %s minute'
    T_setup_extras_every_minutes_other='every %s minutes'
    T_setup_extras_every_other='every %s'
    T_setup_extras_updates='Automatic updates'
    T_setup_extras_updates_hint='A new version is installed about a day after its release. If the server is not healthy with it, the version before comes back by itself.'
    T_setup_extras_firewall='Open its ports in the firewall (%s)'
    T_setup_extras_firewall_hint='Nobody can connect while this machine'\''s own firewall is closed. If a router or a cloud provider'\''s firewall is in front of this machine, open the ports there yourself.'
    T_setup_extras_demo='Demo traffic'
    T_setup_extras_demo_hint_one='%s simulated aircraft flies around Dublin Airport, so that you can see the server working. Everybody online sees it.'
    T_setup_extras_demo_hint_other='%s simulated aircraft fly around Dublin Airport, so that you can see the server working. Everybody online sees them.'
    T_setup_ready_title='Ready'
    T_setup_ready_hint='Choose an answer to change it.'
    T_setup_ready_now='This is how the server is set up now.'
    T_setup_ready_install='Install and start'
    T_setup_ready_install_hint='The server starts with these answers. If something fails, everything is put back as it was.'
    T_setup_ready_apply='Apply'
    T_setup_ready_apply_hint='Only what you changed is applied. If the server has to restart, the people on it are connected again within seconds. HTTPS, the firewall and the service are checked again.'
    T_setup_ready_move='Move over now'
    T_setup_ready_move_hint='The new server takes the old one'\''s place.'
    T_setup_ready_move_hint_active='The old server is stopped for less than a minute, not deleted, and started again if anything fails.'
    T_setup_ready_row_name='Name'
    T_setup_ready_row_address='Address'
    T_setup_ready_address_router='Forward its ports to this machine (%s) in your router, or open them at your cloud provider.'
    T_setup_ready_row_website='Website'
    T_setup_ready_website_no_certificate='%s (no certificate yet)'
    T_setup_ready_website_local='Only this machine reaches it. A web server of your own passes it on.'
    T_setup_ready_website_http='Without HTTPS. With a domain name it can have HTTPS.'
    T_setup_ready_row_client_port='Client port'
    T_setup_ready_client_port_hint='Part of the join link.'
    T_setup_ready_row_old_port='Old port'
    T_setup_ready_old_port_open='%s stays open (officially unsupported)'
    T_setup_ready_old_port_closed='closed: encrypted only'
    T_setup_ready_row_accounts='Accounts'
    T_setup_ready_accounts_all_one='the %s account of the old server'
    T_setup_ready_accounts_all_other='all %s accounts of the old server'
    T_setup_ready_accounts_from='From %s.'
    T_setup_ready_row_administrator='Administrator'
    T_setup_ready_admin_chosen='CID 1, the password you chose'
    T_setup_ready_admin_first='CID 1, with its first password'
    T_setup_ready_admin_random='CID 1, password shown at the end'
    T_setup_ready_row_backups='Backups'
    T_setup_ready_backups_off='off'
    T_setup_ready_row_updates='Updates'
    T_setup_ready_updates_on='automatic'
    T_setup_ready_updates_off='by hand'
    T_setup_ready_row_firewall='Firewall'
    T_setup_ready_firewall_on='opens its ports in %s'
    T_setup_ready_firewall_off='does not open ports in %s'
    T_setup_ready_row_demo='Demo traffic'
    T_setup_ready_demo_on_one='%s aircraft'
    T_setup_ready_demo_on_other='%s aircraft'
    T_setup_ready_demo_off='off'
    T_setup_ready_row_airports='Airports'
    T_setup_ready_airports_accepted='X-Plane'\''s, licence accepted'
    T_setup_ready_airports_ask='X-Plane'\''s licence is not accepted here'
    T_setup_ready_airports_off='without X-Plane'\''s'
    T_setup_ready_bring='Bring over the accounts of an older server'
    T_setup_ready_bring_hint='From %s. They replace the accounts this server has now, which are kept in a file.'
    T_setup_ready_quit='Quit'
    T_setup_ready_quit_hint_set='Nothing is changed.'
    T_setup_ready_quit_hint_new='The server stays installed, but does not run.'
    T_setup_sign_in_title='Sign in to change the name or address'
    T_setup_sign_in_hint='The server keeps them in its database, and only an administrator can change them there.'
    T_setup_sign_in_to_change='To change: %s.'
    T_setup_sign_in_change_name='name %s'
    T_setup_sign_in_change_address='address %s'
    T_setup_sign_in_change_location='location %s'
    T_setup_sign_in_yes='Sign in'
    T_setup_sign_in_no='Go on without signing in'
    T_setup_sign_in_no_hint='Everything else is applied. You can change these later on the website, under Settings.'
    T_setup_sign_in_cid='The administrator'\''s CID'
    T_setup_sign_in_cid_hint='Your CID is your account number.'
    T_setup_sign_in_password='Password of CID %s'
    T_setup_sign_in_password_hint='The one you use on the website.'
    T_setup_step_title='Setting up'
    T_setup_step_hint='openfsd %s on %s'
    T_setup_step_try_move='Try the move with a copy of the old server'\''s data'
    T_setup_step_ports_free='Check that the ports are free'
    T_setup_step_stop_old='Stop the old server (it is not deleted)'
    T_setup_step_bring_over='Bring over its accounts and settings'
    T_setup_step_new_in_place='Put the new server in its place'
    T_setup_step_https='Set up HTTPS for %s'
    T_setup_step_settings='Save the settings'
    T_setup_step_firewall='Open the firewall'
    T_setup_step_start='Start openfsd'
    T_setup_step_answers='Check that it answers'
    T_setup_step_retire_old='Keep the old server from starting again'
    T_setup_step_name_address='Save the name and address'
    T_setup_step_name_admin='Save the name and the administrator'\''s password'
    T_setup_step_finish='Finish'
    T_setup_said_old_unreadable='the old server'\''s data cannot be brought over; nothing was changed'
    T_setup_said_old_no_answer='the new server does not answer on %s'
    T_setup_said_port_6809_used='port 6809 (officially unsupported) is used by %s, so openfsd leaves it closed'
    T_setup_said_no_restart='no setting changed that needs a restart'
    T_setup_said_nothing_there='nothing had to be changed there'
    T_setup_said_not_changed='not changed, because that takes an administrator'\''s sign-in: %s'
    T_setup_said_not_changed_name='the name (%s)'
    T_setup_said_not_changed_address='the address in the server list (%s)'
    T_setup_said_not_changed_url='the website'\''s address'
    T_setup_said_not_changed_location='the location (%s)'
    T_setup_said_not_changed_password='the administrator'\''s password'
    T_setup_said_name_refused='the server refused the name or the address: %s'
    T_setup_said_password_refused='the server refused the password: %s'
    T_setup_failed_starting='Starting'
    T_setup_failed_busy_updating='openfsd is being updated right now. Try again in a few minutes.'
    T_setup_failed_no_room='could not write to %s (is the disk full?)'
    T_setup_failed_stopped='Stopped.'
    T_setup_failed_stopped_nothing='Stopped. Nothing was changed.'
    T_setup_failed_stopped_updated='Stopped after the update from openfsd %s to %s. How the server is: sudo openfsdctl status'
    T_setup_failed_was_stopped='The setup was stopped.'
    T_setup_failed_step='%s failed.'
    T_setup_failed_step_reason='%s failed: %s.'
    T_setup_failed_putting_back='Putting everything back as it was'
    T_setup_failed_not_restarted='openfsd was not restarted: %s'
    T_setup_failed_settings_back='The settings are as they were.'
    T_setup_failed_settings_back_late='The server takes them at its next restart. Restart it when all core servers run: sudo openfsdctl restart.'
    T_setup_failed_runs_as_before='The server runs as before, with the settings it had.'
    T_setup_failed_settings_back_broken='The settings are as they were, but the server does not run: %s.'
    T_setup_failed_not_running='Everything is as it was before the setup; the server does not run yet.'
    T_setup_failed_title='The setup was not finished'
    T_setup_failed_change='Change an answer'
    T_setup_failed_change_hint='Your other answers are kept.'
    T_setup_failed_again='Try again'
    T_setup_failed_again_hint='With the same answers, when you have fixed the cause.'
    T_setup_failed_log='Show the log'
    T_setup_failed_log_hint='What each step said.'
    T_setup_failed_quit='Quit'
    T_setup_failed_quit_hint='To try again later: sudo openfsdctl setup'
    T_setup_failed_line='%s The setup was not finished. %s'
    T_setup_failed_details='Details: %s'
    T_setup_failed_again_command='To try again: %s'
    T_setup_failed_again_options='To try again, run the same command. To use another port, add --web-port N for the website or --client-port N for the openfsd client.'
    T_setup_failed_nothing_changed='Nothing was changed.'
    T_setup_failed_not_set_up='openfsd is installed, but not set up yet: sudo openfsdctl setup'
    T_setup_failed_is_edge='This machine is an edge server of the network %s: people connect to it.'
    T_setup_failed_is_relay='This machine is a relay of the network %s: it passes data on between regions.'
    T_setup_failed_is_witness='This machine is a witness of the network %s: it only votes on which core server leads.'
    T_setup_failed_is_member_hint='The setup is for a server that keeps accounts. To change this machine, choose Network or Server settings in the console: sudo openfsdctl'
    T_setup_done_runs='%s %sYour server is running.%s'
    T_setup_done_no_https='%sNo HTTPS yet%s: %s.'
    T_setup_done_no_https_again='Until then the website is without HTTPS. To try again, run %s and choose Apply.'
    T_setup_done_no_https_later='Until then the website is without HTTPS. When that is done, HTTPS starts by itself. Then run %s and choose Apply, which closes the website without HTTPS.'
    T_setup_done_not_changed='%sNot changed%s, because only an administrator can change it: %s. Change it on the website, or with %s.'
    T_setup_done_website='Website: %s (sign in as before)'
    T_setup_done_new_link='The address has changed. Send your users this new join link:'
    T_setup_done_link='The join link for your users:'
    T_setup_done_next='Next:'
    T_setup_done_sign_in='Sign in on the website: %s'
    T_setup_done_moved_one='as before: the %s account was brought over with its password'
    T_setup_done_moved_other='as before: all %s accounts were brought over with their passwords'
    T_setup_done_moved_mysql_one='with the FSD password, the one people use in their client.
The %s account was brought over with it. The separate website
password of version 0.1 no longer works'
    T_setup_done_moved_mysql_other='with the FSD password, the one people use in their client.
All %s accounts were brought over with it. The separate website
password of version 0.1 no longer works'
    T_setup_done_password_chosen='CID 1, with the password you chose'
    T_setup_done_password='CID 1, password %s'
    T_setup_done_password_note='Write it down now, because it is not shown again. You can change it on the website, under Account.'
    T_setup_done_accounts='Create an account for each of your users: on the website, or with %s, under Users.'
    T_setup_done_send_link='Send your users the openfsd client, %s, and this join link. They open the link, or paste it into the client:'
    T_setup_done_no_link='(the server has not made its join link yet. To see it later: sudo openfsdctl link)'
    T_setup_done_no_dns='%s %s has no address yet. The link works as soon as the name has a DNS record of type %s with the value %s.'
    T_setup_done_no_dns_unknown='%s %s has no address yet. The link works as soon as the name has a DNS record of type A or AAAA with this machine'\''s public address as the value.'
    T_setup_done_private='%s %s is a private address: only people in the same network can use this link. For people on the internet, run %s and choose a domain name or your public address.'
    T_setup_done_router='%s This machine is behind the address %s, as %s. People on the internet can use the link only when these ports are forwarded to %s in your router, or opened in your cloud provider'\''s firewall:'
    T_setup_done_ports='Ports to open, if a router or a cloud provider'\''s firewall is in front of this machine: %s'
    T_setup_done_port_clients='%s %s (clients)'
    T_setup_done_port_certificate='%s %s (certificate)'
    T_setup_done_port_website='%s %s (website)'
    T_setup_done_port_old='%s %s (old port, officially unsupported)'
    T_setup_done_old_port_stays='Port %s stays open, so nobody is cut off today. Connecting there is %sofficially unsupported%s: it is unencrypted, there is no help with it, and it may go away in any release. When your users have changed to the openfsd client, close it:'
    T_setup_done_old_port_open='Port %s is open. Connecting there is %sofficially unsupported%s: it is unencrypted, there is no help with it, and it may go away in any release. When your users have changed to the openfsd client, close it:'
    T_setup_done_old_server='The old server is stopped, and its data is as it was. To go back to it:'
    T_setup_done_tell='%sTell your users%s that their separate website password no longer works. For example:'
    T_setup_done_tell_message='Our server was updated. On its website, sign in with your CID and the password you use in your pilot or controller client. The separate website password no longer works. Nothing else changes for you.'
    T_setup_done_manage='To manage the server, or to see the link again: %s'
    T_screen_cancel='Cancel'
    T_screen_back='Back'
    T_screen_done='Done.'
    T_screen_failed='It gave no reason.'
    T_screen_failed_title='%s: this did not work'
    T_screen_now='Now: %s'
    T_screen_show_log='Show what it did, line by line'
    T_screen_log_title='What it did'
    T_screen_log_all='Every line is in %s'
    T_screen_not_changed='Not changed'
    T_screen_not_saved='Not saved'
    T_screen_give_up='give up'
    T_screen_seconds='%s s'
    T_screen_mb='%s MB'
    T_screen_gb='%s.%s GB'
    T_screen_hidden='(hidden)'
    T_screen_need_server='This screen works only while the server runs.'
    T_screen_at_core_edge='This is an edge server (people connect to it). The core server keeps the accounts, the name and welcome message, and the backups of the network. Open the console there: sudo openfsdctl'
    T_screen_at_core_relay='This is a relay (passes data on between regions). The core server keeps the accounts, the name and welcome message, and the backups of the network. Open the console there: sudo openfsdctl'
    T_state_word_running='running'
    T_state_word_attention='needs attention'
    T_state_word_stopped='stopped'
    T_state_word_no_start='does not start'
    T_state_word_starting='starting'
    T_state_word_not_installed='not installed'
    T_state_running='Running.'
    T_state_running_since='Running since %s.'
    T_state_disk='Running, but the disk is nearly full: %s.'
    T_state_disk_since='Running since %s, but the disk is nearly full: %s.'
    T_state_overloaded='Running, but overloaded: %s. People might see delays.'
    T_state_overloaded_since='Running since %s, but overloaded: %s. People might see delays.'
    T_state_database='Running, but its database is slow or does not answer (%s).'
    T_state_database_since='Running since %s, but its database is slow or does not answer (%s).'
    T_state_problem='Running, with a problem: %s.'
    T_state_problem_since='Running since %s, with a problem: %s.'
    T_state_stopped='Stopped. Nobody can connect, and the website is off.'
    T_state_stopped_since='Stopped since %s. Nobody can connect, and the website is off.'
    T_state_no_start='The server does not start: %s. Nobody can connect.'
    T_state_starting='Starting'
    T_state_not_installed='Not installed.'
    T_power_start='Start the server'
    T_power_started='The server runs. People can connect.'
    T_power_restart_anyway='Restart the server now?'
    T_power_restart_not_now='It is better to wait: %s.'
    T_power_restart_button='Restart'
    T_power_leave_running='Cancel'
    T_power_restart_title='Restart the server?'
    T_power_restart_text='Everybody is disconnected for a few seconds.'
    T_power_restart='Restart the server'
    T_power_restarted='The server runs again.'
    T_power_online_none='Nobody is online.'
    T_power_online_one='1 person is online.'
    T_power_online_other='%s people are online.'
    T_power_back_alone='With the openfsd client they are connected again within seconds.'
    T_power_online_old_one='%s person uses plaintext FSD (officially unsupported) and has to connect again by hand.'
    T_power_online_old_other='%s people use plaintext FSD (officially unsupported) and have to connect again by hand.'
    T_power_stop_online_one='%s person is online and will be disconnected.'
    T_power_stop_online_other='%s people are online and will be disconnected.'
    T_power_stop_title='Stop the server?'
    T_power_stop_text='Nobody can connect until you start it again, and the website is off. The server also starts by itself when this machine restarts.'
    T_power_stop_button='Stop'
    T_power_stop='Stop the server'
    T_power_stopped='The server is stopped. To start it again, open Home or type: sudo openfsdctl start'
    T_signin_title='Sign in'
    T_signin_cid='Your CID'
    T_signin_about='Sign in with the CID (account number) of a supervisor or an administrator. The first administrator has CID 1. Its password was shown when openfsd was installed.'
    T_signin_password='Password for CID %s'
    T_signin_no_password='Enter the password, or press esc to go back.'
    T_signin_busy='Signing in'
    T_signin_low_rating='CID %s has the rating %s. This needs a supervisor or an administrator.'
    T_signin_bad_cid='A CID is a number. The first administrator has CID 1.'
    T_signin_admin_only='Only an administrator can change this. You are signed in as %s (CID %s, %s).'
    T_signin_other='Sign in as somebody else'
    T_signin_out='Sign out'
    T_signin_out_help='The console asks you to sign in again when it needs an account.'
    T_clients_title='Who is online'
    T_clients_busy='Asking who is online'
    T_clients_no_answer='The server does not answer.'
    T_clients_before='These people were online before.'
    T_clients_message_all='Send a message to everybody'
    T_clients_col_callsign='CALLSIGN'
    T_clients_col_name='NAME'
    T_clients_pilot='pilot'
    T_clients_controller='controller'
    T_clients_left='%s has left.'
    T_clients_none='Nobody is online.'
    T_clients_online='%s online: %s, %s. Choose a person to send them a message or to disconnect them.'
    T_clients_pilots_one='%s pilot'
    T_clients_pilots_other='%s pilots'
    T_clients_controllers_one='%s controller'
    T_clients_controllers_other='%s controllers'
    T_clients_message_all_text='Everybody who is online gets this as a message from the server.'
    T_clients_message_empty='Enter a message.'
    T_clients_message_long='A message can have at most 1000 characters.'
    T_clients_sent_all='Message sent to everybody.'
    T_clients_not_sent='Message not sent'
    T_clients_message='Send a message'
    T_clients_message_text='%s gets this as a message from the server.'
    T_clients_sent='Message sent to %s.'
    T_clients_kick='Disconnect'
    T_clients_kick_help='They can connect again at once. To keep somebody out, suspend the account.'
    T_clients_kick_text='%s (CID %s) will be disconnected and sees this reason. You can change it.'
    T_clients_kick_reason='Disconnected by a supervisor'
    T_clients_kicked='%s is disconnected.'
    T_clients_not_kicked='Not disconnected'
    T_clients_suspend='Suspend the account'
    T_clients_suspend_help='CID %s is disconnected and cannot sign in until you lift the suspension. The rating is remembered.'
    T_clients_account='Open the account'
    T_clients_account_help='Name, rating, password.'
    T_clients_who='%s, CID %s, %s, %s.'
    T_clients_who_client='%s, CID %s, %s, %s, with %s.'
    T_clients_who_demo='%s, CID %s, %s, %s. Simulated by the server'\''s demo traffic.'
    T_ratings_inactive='Inactive'
    T_ratings_suspended='Suspended'
    T_ratings_observer='Observer'
    T_ratings_student1='Student 1'
    T_ratings_student2='Student 2'
    T_ratings_student3='Student 3'
    T_ratings_controller1='Controller 1'
    T_ratings_controller2='Controller 2'
    T_ratings_controller3='Controller 3'
    T_ratings_instructor1='Instructor 1'
    T_ratings_instructor2='Instructor 2'
    T_ratings_instructor3='Instructor 3'
    T_ratings_supervisor='Supervisor'
    T_ratings_administrator='Administrator'
    T_ratings_about='What this person may do.'
    T_ratings_inactive_help='Cannot sign in. For an account that is not used any more.'
    T_ratings_suspended_help='Cannot sign in.'
    T_ratings_observer_help='The usual rating for pilots, and for controllers who only watch.'
    T_ratings_supervisor_help='May also send messages, disconnect people, and manage accounts with a lower rating.'
    T_ratings_administrator_help='May do everything. This includes the server'\''s name and the settings on the website.'
    T_users_title='Users'
    T_users_busy='Loading the accounts'
    T_users_find='Find somebody'
    T_users_find_help='By CID, or part of a name or email address.'
    T_users_find_text='A CID, or part of a name or email address.'
    T_users_show_all='Show all accounts'
    T_users_create='Create an account'
    T_users_previous='Previous 50'
    T_users_next='Next 50'
    T_users_col_name='NAME'
    T_users_col_rating='RATING'
    T_users_col_email='EMAIL'
    T_users_no_name='(no name)'
    T_users_no_match='No account matches "%s".'
    T_users_one='1 account.'
    T_users_one_query='1 account matches "%s".'
    T_users_count_one='%s account.'
    T_users_count_other='%s accounts.'
    T_users_count_query_one='%s account matches "%s".'
    T_users_count_query_other='%s accounts match "%s".'
    T_users_count_page_one='%s account. This page: %s to %s.'
    T_users_count_page_other='%s accounts. This page: %s to %s.'
    T_users_count_query_page_one='%s account matches "%s". This page: %s to %s.'
    T_users_count_query_page_other='%s accounts match "%s". This page: %s to %s.'
    T_users_login='The password is not shown again. Send this to %s:'
    T_users_login_cid='CID: %s'
    T_users_login_password='Password: %s'
    T_users_login_website='Website: %s'
    T_users_login_join='Join link: %s'
    T_users_first_name='First name'
    T_users_last_name='Last name'
    T_users_email='Email'
    T_users_rating='Rating'
    T_users_password='Password'
    T_users_pilot_rating='Pilot rating'
    T_users_nothing='none'
    T_users_email_help='Only supervisors and administrators see it.'
    T_users_password_chosen='chosen'
    T_users_password_random='a random one'
    T_users_create_button='Create the account'
    T_users_create_text='The server chooses the CID, the account number that they sign in with.'
    T_users_create_leave='Leave without creating the account?'
    T_users_create_leave_text='What you typed is not saved.'
    T_users_create_leave_yes='Leave'
    T_users_create_leave_no='Continue editing'
    T_users_email_text='You can leave it empty. It helps you to find somebody.'
    T_users_password_text='8 to 72 characters. Leave it empty for a random one.'
    T_users_first_name_missing='Enter a first name.'
    T_users_created='Account created'
    T_users_created_note='%s has CID %s.'
    T_users_too_long='That is too long. At most %s characters are possible, and a letter such as ü or Я counts as 2.'
    T_users_name_missing='Enter a name.'
    T_users_email_wrong='Enter an address such as name@example.org, or leave it empty.'
    T_users_pilot_wrong='A pilot rating is a whole number from 0 to 255.'
    T_users_own_title='This is your own account'
    T_users_own_admin='You are signed in as %s, so this account keeps its rating and cannot be suspended or deleted. That way there is always an administrator.'
    T_users_own_admin_help='To change it, sign in as another administrator. If there is none yet, give somebody you trust the rating %s first.'
    T_users_own='You are signed in as %s, so this account keeps its rating and cannot be suspended or deleted here. An administrator can do that.'
    T_users_rating_kept='The rating before was %s. It is remembered here.'
    T_users_rating_lost='Write down the rating from before: %s. It could not be saved.'
    T_users_not_suspended='Not suspended'
    T_users_locked_already='There is nothing to suspend: this account has the rating %s and cannot sign in.'
    T_users_suspend_title='Suspend %s (CID %s)?'
    T_users_suspend_text='They are disconnected and cannot sign in until you lift the suspension. Their rating (%s) is remembered, and offered when you lift it. Nothing else changes.'
    T_users_suspend='Suspend'
    T_users_suspended='%s is suspended.'
    T_users_suspended_help='To lift the suspension: Users, CID %s.'
    T_users_no_account='There is no account with the CID %s.'
    T_users_locked='(cannot sign in)'
    T_users_locked_was='(cannot sign in, was %s)'
    T_users_password_new='Set a new password'
    T_users_password_new_help='For somebody who forgot theirs. They are signed out everywhere and disconnected.'
    T_users_lift='Lift the suspension'
    T_users_lift_inactive='Let them sign in again'
    T_users_lift_help='They can sign in again, with the rating you choose.'
    T_users_suspend_help='They are disconnected and cannot sign in until you lift the suspension. The rating is remembered.'
    T_users_delete='Delete the account'
    T_users_yours='CID %s, the account you are signed in with.'
    T_users_dates='Created %s, last changed %s.'
    T_users_above='Only an administrator can change this account: its rating is not below yours.'
    T_users_first_name_now='The first name is now %s.'
    T_users_last_name_now='The last name is now %s.'
    T_users_last_name_gone='The last name is now empty.'
    T_users_email_now='The email address is now %s.'
    T_users_email_gone='The email address is now empty.'
    T_users_pilot_text='A number from 0 to 255 that other programs can show. It gives no rights here.'
    T_users_pilot_now='The pilot rating is now %s.'
    T_users_rating_until='Until %s: %s.'
    T_users_rating_unknown='This server does not know which rating they had before.'
    T_users_lower_title='Change the rating of %s to %s?'
    T_users_lower_text='They have a higher rating now: %s. They are signed out and disconnected.'
    T_users_lower_button='Change to %s'
    T_users_rating_now='%s is now %s.'
    T_users_password_title='New password'
    T_users_password_yours='Your password was changed.'
    T_users_password_for='New password for %s'
    T_users_delete_title='Delete %s (CID %s)?'
    T_users_delete_text='The account and its flight plans are deleted, and the person is disconnected. This cannot be undone: only an earlier backup still has the account. To keep somebody out for a while, suspend the account instead.'
    T_users_delete_button='Delete'
    T_users_delete_keep='Cancel'
    T_users_deleted='%s (CID %s) was deleted.'
    T_users_not_deleted='Not deleted'
    T_site_title='Name and welcome message'
    T_site_name='Name'
    T_site_welcome='Welcome message'
    T_site_location='Location'
    T_site_url='Website address'
    T_site_host='Host in the server list'
    T_site_name_missing='Enter a name for the server.'
    T_site_host_wrong='Enter only the host, such as fsd.example.org, without http:// and without spaces.'
    T_site_url_wrong='Enter an address such as https://fsd.example.org, or leave it empty.'
    T_site_colon='A ":" is not possible here, because the server uses it to separate fields.'
    T_site_too_long='That is too long. At most %s characters are possible, and a letter such as ü or Я counts as 2.'
    T_site_more='(%s more)'
    T_site_more_lines_one='(%s more line)'
    T_site_more_lines_other='(%s more lines)'
    T_site_empty='empty'
    T_site_name_about='People see it on the website and in their client.'
    T_site_welcome_about='Everybody who connects gets it, one message for each line.'
    T_site_location_about='Where the server is, for lists of servers: a town or a country.'
    T_site_url_help='The address of the website, such as https://fsd.example.org. Empty: the address that each visitor used.'
    T_site_host_about='For programs that read lists of servers. It is not the address in the join link; that one is in Server settings, Network.'
    T_site_history='What was changed, and undo'
    T_site_history_about='The changes made with openfsdctl.'
    T_site_about='A change works at once, without a restart. All servers of a network share it.'
    T_site_now='%s is now %s.'
    T_site_now_empty='%s is now empty.'
    T_site_name_help='The name of your server, as people see it on the website and in their client.'
    T_site_location_help='A town or a country, for lists of servers.'
    T_site_host_help='The host for lists of servers, such as fsd.example.org.'
    T_site_line_long='A line can have at most 500 characters, and a letter such as ü or Я counts as 2. Make 2 lines of it.'
    T_site_line_add='Add a line'
    T_site_save='Save'
    T_site_welcome_text='Everybody who connects gets these lines, from top to bottom.'
    T_site_welcome_none='There is no welcome message. Add a line to have one.'
    T_site_unsaved='The changes are not saved yet.'
    T_site_drop='Leave without saving'
    T_site_go_on='Continue editing'
    T_site_unsaved_text='The changes are not saved yet.'
    T_site_line_new='New line'
    T_site_line_edit='Change it'
    T_site_line_above='Add a line above it'
    T_site_line_remove='Remove it'
    T_site_line='Line %s'
    T_site_line_above_text='The new line goes above: %s'
    T_site_welcome_long='The welcome message is too long. At most 2000 characters are possible, now it has %s (a letter such as ü or Я counts as 2). Remove or shorten a line.'
    T_site_welcome_saved_one='The welcome message is saved (%s line).'
    T_site_welcome_saved_other='The welcome message is saved (%s lines).'
    T_site_changes='What was changed'
    T_site_change='%s: from %s to %s'
    T_site_changes_text='Choose a change to put back what was there before it.'
    T_site_restore_title='Put this back?'
    T_site_restore_button='Put it back'
    T_site_restored='%s is as it was before %s.'
    T_settings_title='Server settings'
    T_settings_group_network='Network'
    T_settings_group_network_help='Addresses and ports, peer to peer, weather, demo traffic.'
    T_settings_group_voice='Voice'
    T_settings_group_voice_help='Talking over the radios, and the hills that block them.'
    T_settings_group_limits='Limits'
    T_settings_group_limits_help='How many people can be online, and how many sign-ins and connections are accepted.'
    T_settings_group_backups='Backups'
    T_settings_group_backups_help='Where to, how often, and how many are kept.'
    T_settings_group_health='Health'
    T_settings_group_health_help='When the server counts as overloaded, and what it does then.'
    T_settings_group_performance='Performance'
    T_settings_group_performance_help='How positions are written to clients on plaintext FSD (officially unsupported).'
    T_settings_group_storage='Storage'
    T_settings_group_storage_help='The database, the server'\''s key, the log file.'
    T_settings_group_cluster='Core servers'
    T_settings_group_cluster_help='For a network with several core servers.'
    T_settings_group_other='Roles and groups'
    T_settings_group_other_help='The Network screens and the setup change these. Here you can only look at them.'
    T_settings_changed_one='%s changed'
    T_settings_changed_other='%s changed'
    T_settings_history='What was changed, and undo'
    T_settings_history_help='Every change of these settings. You can undo them there.'
    T_settings_about='A change restarts the server; people with the openfsd client are connected again within seconds. If the server does not start with it, the old value is put back by itself.'
    T_settings_not_here='The Network screens and the setup change this setting, because it has to fit the other servers of the network. To change it here alone: sudo openfsdctl set %s=VALUE'
    T_settings_on='on'
    T_settings_off='off'
    T_settings_not_set='not set'
    T_settings_default='%s (default)'
    T_settings_default_mark='default'
    T_settings_default_is='Default: %s. Leave it empty for the default.'
    T_settings_default_none='Default: not set. Leave it empty for the default.'
    T_settings_expected='This setting takes %s.'
    T_settings_enter='Enter saves it and restarts the server.'
    T_settings_enter_online_one='Enter saves it and restarts the server. %s person is online; with the openfsd client they are connected again within seconds.'
    T_settings_enter_online_other='Enter saves it and restarts the server. %s people are online; with the openfsd client they are connected again within seconds.'
    T_settings_now='%s is now %s.'
    T_settings_now_secret='%s: the new value is saved.'
    T_settings_now_port='If this machine has a firewall, open the port there with: sudo openfsdctl firewall. You might have to open it in your router or at your hosting provider too.'
    T_settings_now_address='The join link has changed with it: give people the new one.'
    T_settings_change='Change: %s'
    T_changes_title='What was changed'
    T_changes_hidden='%s: another value, %s'
    T_changes_change='%s: from %s to %s'
    T_changes_more_one='%s, and %s more'
    T_changes_more_other='%s, and %s more'
    T_changes_busy='Looking through the changes'
    T_changes_none='Nothing has been changed yet.'
    T_changes_about='Newest first. Choose a change to see all of it, or to undo it.'
    T_changes_managed='This, or a change after it, was made for the network (roles, core servers). Such changes are undone in Network, not here.'
    T_changes_undo='Undo this change'
    T_changes_undo_help='Only what is shown here; what was changed after it stays.'
    T_changes_undo_again='The setting was changed again after this. That change is undone too.'
    T_changes_restore='Put everything back as it was before %s'
    T_changes_restore_help_one='This change and the %s after it are undone.'
    T_changes_restore_help_other='This change and the %s after it are undone.'
    T_changes_undoing='Undo the change'
    T_changes_undone='Undone. The server runs with the setting it had before.'
    T_changes_restoring='Put the settings back'
    T_changes_restored='The settings are as they were before %s. What was there until now is in this list too.'
    T_backups_title='Backups'
    T_backups_none='There is no backup yet'
    T_backups_old='The newest backup is %s old'
    T_backups_postgres='This server'\''s database is PostgreSQL: back it up with its own tools (pg_dump).'
    T_backups_make='Back up now'
    T_backups_plan='How often, and how many are kept'
    T_backups_plan_help='A change restarts the server.'
    T_backups_plan_none='only by hand'
    T_backups_plan_now='every %s, %s kept'
    T_backups_col_made='MADE'
    T_backups_col_kind='KIND'
    T_backups_col_size='SIZE'
    T_backups_about='Copies of the accounts, passwords, flight plans, the server'\''s name and welcome message. %s are free on the disk. Keep a copy on another computer too.'
    T_backups_made='Saved as %s (%s). It is on this machine; choose it to copy it to your computer.'
    T_backups_restore='Restore this backup'
    T_backups_restore_help='It asks first.'
    T_backups_computer='Copy it to your computer'
    T_backups_computer_help='Shows the command for it.'
    T_backups_folder='Copy it to a folder on this machine'
    T_backups_folder_help='A USB disk, or a network drive.'
    T_backups_delete='Delete it'
    T_backups_from='From %s (%s ago), %s, %s.'
    T_backups_group='This server is one of several core servers. To restore a backup, all of them are set up again from it: docs/runbook.md'
    T_backups_restore_title='Restore the backup of %s?'
    T_backups_restore_text='Everything that changed since then is lost: accounts that were created, new passwords and ratings, flight plans, the server'\''s name and welcome message.'
    T_backups_restore_online_one='%s person is online and will be disconnected.'
    T_backups_restore_online_other='%s people are online and will be disconnected.'
    T_backups_restore_safe='The data as it is now is backed up first. If the server does not run with the restored data, the data from before is put back by itself.'
    T_backups_restoring='Restore the backup of %s'
    T_backups_restored='The server runs with the data of %s. The data from before is in Backups, as "before a restore".'
    T_backups_folder_text='The folder that the copy goes to. It must be there already.'
    T_backups_not_copied='Not copied'
    T_backups_replace_title='Replace the file?'
    T_backups_replace_text='There is already a file %s'
    T_backups_replace_button='Replace'
    T_backups_copying='Copy the backup'
    T_backups_copied='Copied to %s'
    T_backups_delete_title='Delete the backup of %s?'
    T_backups_delete_text='%s, %s. This cannot be undone.'
    T_backups_delete_button='Delete'
    T_backups_delete_keep='Cancel'
    T_backups_deleted='The backup of %s is deleted.'
    T_backups_not_deleted='Not deleted'
    T_backups_not_deleted_text='The file could not be removed: %s'
    T_backups_no_folder='There is no folder %s.'
    T_backups_folder_wrong='Enter the whole path of a folder, such as /mnt/usb.'
    T_backups_home_text='Only root can read the backups. This makes a copy in %s that only %s can read, and you fetch it from there.'
    T_backups_home_button='Make the copy'
    T_backups_home_failed='%s could not be written to.'
    T_backups_no_room='There is no room for a copy in %s.'
    T_backups_scp='Run this on your computer, in a terminal (Windows, macOS and Linux have scp):'
    T_backups_scp_safe='The file holds the email address and the password (scrambled) of everybody. Keep it where nobody else can read it.'
    T_backups_scp_delete='Then delete the copy here: %s'
    T_backups_scp_key='To move to a new machine you also need the server'\''s key, or the join link changes: %s'
    T_logs_title='Logs'
    T_logs_title_errors='warnings and errors'
    T_logs_everything='everything'
    T_logs_errors='errors only'
    T_logs_busy='Reading the logs'
    T_logs_no_errors='No warnings and no errors.'
    T_logs_nothing='There are no lines yet.'
    T_logs_last='What it said last:'
    T_logs_newest='The newest lines. All of them: %s'
    T_perf_title='Performance'
    T_perf_tells='Live: how long ticks take, what the server does with its time, traffic, voice, the machine.'
    T_perf_busy='Reading the first figures'
    T_perf_no_relay='A relay only passes traffic on. It has no figures of its own.'
    T_perf_no_witness='A witness only votes. It has no figures of its own.'
    T_perf_no_website='The figures come from the server'\''s website, which is turned off here: OPENFSD_HTTP_ADDR is empty.'
    T_perf_no_clients='%s takes no clients. It has no figures of its own.'
    T_perf_no_answer='%s did not answer, or its openfsd is older and has no live figures yet. Update it first: openfsdctl fleet update'
    T_perf_one_server='name one server only'
    T_perf_no_such_server='there is no server %s in the network. All of them: openfsdctl fleet'
    T_perf_needs_terminal='this page needs a terminal. For programs: %s'
    T_perf_stopped_why='The figures stopped: %s. Trying again'
    T_perf_stopped='The figures stopped, because the connection ended. Trying again'
    T_perf_keys_view='1-6 or tab view'
    T_perf_keys_pause='space pause'
    T_perf_keys_go_on='space go on'
    T_perf_keys_time='+/- time'
    T_perf_keys_help='? help'
    T_perf_paused='paused'
    T_perf_live='live'
    T_perf_view_overview='Overview'
    T_perf_view_ticks='Ticks'
    T_perf_view_work='Work'
    T_perf_view_traffic='Traffic'
    T_perf_view_voice='Voice'
    T_perf_view_machine='Machine'
    T_perf_old='This server has no live figures yet, because its openfsd is older. Update it: openfsdctl update'
    T_perf_refused='The server refuses to give its figures. Check that the metrics token here is the one it was started with.'
    T_perf_silent='The server does not answer.'
    T_perf_silent_before='The server does not answer. The graphs show what was before.'
    T_perf_behind_one='The server cannot keep up: %s tick was left out in the last 10 s. People see aircraft move late.'
    T_perf_behind_other='The server cannot keep up: %s ticks were left out in the last 10 s. People see aircraft move late.'
    T_perf_slow='Some ticks take longer than the %s there are for one. People see aircraft move late.'
    T_perf_nearly='The server keeps up, but some ticks take %s of the time there is. View 3 shows what takes it.'
    T_perf_overloaded='The server is overloaded. It refuses new sign-ins until that is over.'
    T_perf_limit_near='The server is close to its limit: its main thread is busy %s of the time. View 3 shows with what.'
    T_perf_voice_waits='Voice waited %s in the server. People might hear gaps.'
    T_perf_first='The server answers. The first figures come in a second.'
    T_perf_well_ticks='The server keeps up: a tick takes %s of the %s there are, and the main thread rests %s of the time.'
    T_perf_well='The server keeps up: its main thread rests %s of the time.'
    T_perf_well_busy='The server keeps up, and is busy %s of the time.'
    T_perf_tick='Tick'
    T_perf_main_thread='Main thread busy'
    T_perf_people='People online'
    T_perf_processor='Processor'
    T_perf_packets_out='Packets out /s'
    T_perf_packets_in='Packets in /s'
    T_perf_voice_wait='Voice waits'
    T_perf_memory='Memory'
    T_perf_data_in='Data in'
    T_perf_data_out='Data out'
    T_perf_positions_in='Positions in /s'
    T_perf_positions_out='Positions out /s'
    T_perf_messages_in='Messages in /s'
    T_perf_messages_out='Messages out /s'
    T_perf_longest_wait='Longest wait'
    T_perf_talking='Talking'
    T_perf_voice_out='Voice out /s'
    T_perf_voice_in='Voice in /s'
    T_perf_voice_thread='Main thread'
    T_perf_own='openfsd'
    T_perf_all_programs='All programs'
    T_perf_own_memory='openfsd'\''s memory'
    T_perf_memory_used='Memory in use'
    T_perf_under='99 of 100 under %s'
    T_perf_limit='limit %s'
    T_perf_highest='highest %s'
    T_perf_all_it_can='100 % is all it can do'
    T_perf_pilots_one='%s pilot'
    T_perf_pilots_other='%s pilots'
    T_perf_controllers_one='%s controller'
    T_perf_controllers_other='%s controllers'
    T_perf_one_core='of one core, of %s'
    T_perf_machine='machine %s'
    T_perf_talking_now='%s talking now'
    T_perf_longest_here='longest in the server'
    T_perf_of_size='of %s'
    T_perf_each_client='%s for each client'
    T_perf_since_start='%s since the start'
    T_perf_from_aircraft='from aircraft'
    T_perf_in_view='%s in view'
    T_perf_messages_are='texts, plans, weather'
    T_perf_voice_here='of voice in this server'
    T_perf_hear_them_one='%s hears them'
    T_perf_hear_them_other='%s hear them'
    T_perf_have_radio_one='%s has a radio'
    T_perf_have_radio_other='%s have a radio'
    T_perf_room_for='room for %s'
    T_perf_transmissions='transmissions: %s'
    T_perf_share_voice='its share for voice'
    T_perf_threads_one='%s thread'
    T_perf_threads_other='%s threads'
    T_perf_of_machine='of the machine'
    T_perf_load='load %s'
    T_perf_free='%s free'
    T_perf_ago='%s ago'
    T_perf_now='now'
    T_perf_no_ticks='This server has no clients of its own, so there are no ticks. The edge servers have them.'
    T_perf_no_ticks_yet='There are no ticks yet.'
    T_perf_no_traffic='This server has no clients of its own. The edge servers have the traffic.'
    T_perf_no_voice='This server has no clients of its own. The edge servers have the voice.'
    T_perf_voice_off='Voice is turned off on this server. The setting is OPENFSD_VOICE.'
    T_perf_ticks_about='Each column is the time from one tick to the next, and what the main thread did in it.'
    T_perf_typical='Typical %s'
    T_perf_typical_tick='A tick alone: typical %s'
    T_perf_longest='longest %s'
    T_perf_left_out='%s left out'
    T_perf_none_left_out='none left out'
    T_perf_head_took='THEY TOOK'
    T_perf_head_last='LAST %s'
    T_perf_head_share='SHARE, LAST MINUTE'
    T_perf_took_over='over %s ms'
    T_perf_took_from='%s to %s ms'
    T_perf_took_under='under %s ms'
    T_perf_work_about='The main thread does one thing after the other. When it is always busy, the server is at its limit.'
    T_perf_head_work='WORK'
    T_perf_head_part='SHARE'
    T_perf_head_second='IN A SECOND'
    T_perf_part_receive='Receiving'
    T_perf_part_interest='Who sees whom'
    T_perf_part_snapshot='Snapshots'
    T_perf_part_send='Sending'
    T_perf_part_voice='Voice'
    T_perf_part_fsd='FSD bridge'
    T_perf_part_web='Website'
    T_perf_part_sweatbox='Sweatbox'
    T_perf_part_other='Everything else'
    T_perf_part_receive_is='packets read, decrypted and handled'
    T_perf_part_interest_is='which aircraft each client is told of'
    T_perf_part_snapshot_is='where aircraft are, for each client'
    T_perf_part_send_is='messages, receipts and what was lost'
    T_perf_part_voice_is='passing on what people say'
    T_perf_part_fsd_is='plaintext FSD, officially unsupported'
    T_perf_part_web_is='pages, and programs that ask'
    T_perf_part_sweatbox_is='flying the training aircraft'
    T_perf_part_other_is='upkeep, and demo traffic'
    T_perf_lost_kernel_one='%s packet was lost in the last minute, before the server could read it.'
    T_perf_lost_kernel_other='%s packets were lost in the last minute, before the server could read them.'
    T_perf_lost_positions_one='%s position was refused in the last minute, because it was not possible.'
    T_perf_lost_positions_other='%s positions were refused in the last minute, because they were not possible.'
    T_perf_lost_messages_one='%s message was refused in the last minute, because somebody sent too many.'
    T_perf_lost_messages_other='%s messages were refused in the last minute, because somebody sent too many.'
    T_perf_lost_logins_one='%s sign-in was refused in the last minute.'
    T_perf_lost_logins_other='%s sign-ins were refused in the last minute.'
    T_perf_lost_abuse_one='%s client was disconnected in the last minute, because it sent too much or nonsense.'
    T_perf_lost_abuse_other='%s clients were disconnected in the last minute, because they sent too much or nonsense.'
    T_perf_lost_plaintext_one='%s plaintext FSD client (officially unsupported) was disconnected in the last minute, because it read too slowly.'
    T_perf_lost_plaintext_other='%s plaintext FSD clients (officially unsupported) were disconnected in the last minute, because they read too slowly.'
    T_perf_lost_connections_one='%s new connection was turned away in the last minute, because of a limit.'
    T_perf_lost_connections_other='%s new connections were turned away in the last minute, because of a limit.'
    T_perf_lost_nothing='Nothing was lost in the last minute.'
    T_perf_drop_overload_one='%s voice packet was left out in the last minute: the server had too much to do.'
    T_perf_drop_overload_other='%s voice packets were left out in the last minute: the server had too much to do.'
    T_perf_drop_budget_one='%s voice packet was left out in the last minute: there was no room for more listeners.'
    T_perf_drop_budget_other='%s voice packets were left out in the last minute: there was no room for more listeners.'
    T_perf_drop_late_one='%s voice packet was left out in the last minute: it came too late to be heard.'
    T_perf_drop_late_other='%s voice packets were left out in the last minute: they came too late to be heard.'
    T_perf_drop_old_one='%s voice packet was left out in the last minute: a later one had overtaken it.'
    T_perf_drop_old_other='%s voice packets were left out in the last minute: later ones had overtaken them.'
    T_perf_drop_path_one='%s voice packet was left out in the last minute: the connection to a listener was full.'
    T_perf_drop_path_other='%s voice packets were left out in the last minute: the connection to a listener was full.'
    T_perf_drop_socket_one='%s voice packet was left out in the last minute: the machine could not send it.'
    T_perf_drop_socket_other='%s voice packets were left out in the last minute: the machine could not send them.'
    T_perf_drop_cut_one='%s voice packet was left out in the last minute: there were too many listeners.'
    T_perf_drop_cut_other='%s voice packets were left out in the last minute: there were too many listeners.'
    T_perf_drop_rate_one='%s voice packet was left out in the last minute: somebody sent too many.'
    T_perf_drop_rate_other='%s voice packets were left out in the last minute: somebody sent too many.'
    T_perf_drop_stale_one='%s voice packet was left out in the last minute: it came after the end of its transmission.'
    T_perf_drop_stale_other='%s voice packets were left out in the last minute: they came after the end of their transmission.'
    T_perf_drop_refused_one='%s voice packet was left out in the last minute: the radio may not transmit.'
    T_perf_drop_refused_other='%s voice packets were left out in the last minute: the radio may not transmit.'
    T_perf_drop_muted_one='%s voice packet was left out in the last minute: the person is muted.'
    T_perf_drop_muted_other='%s voice packets were left out in the last minute: the person is muted.'
    T_perf_drop_malformed_one='%s voice packet was left out in the last minute: it was not voice.'
    T_perf_drop_malformed_other='%s voice packets were left out in the last minute: they were not voice.'
    T_perf_drop_closed_one='%s voice packet was left out in the last minute: the listener had gone.'
    T_perf_drop_closed_other='%s voice packets were left out in the last minute: the listener had gone.'
    T_perf_drop_none='No voice packet was left out in the last minute.'
    T_perf_no_terrain='Radio waves go over a smooth earth: there is no terrain file.'
    T_perf_cores='Cores'
    T_perf_taken='%s is taken by other virtual machines'
    T_perf_only_linux='The figures of the machine itself are only known on Linux.'
    T_perf_row_database='Database answers in'
    T_perf_row_jobs='Jobs waiting for a worker'
    T_perf_row_workers='Workers'
    T_perf_of_most='%s of at most %s'
    T_perf_row_website='Website connections'
    T_perf_row_late='Ticks started late by'
    T_perf_row_loops='Main thread wakes up'
    T_perf_loops='%s times a second'
    T_perf_row_builders='Snapshot threads'
    T_perf_row_plaintext='FSD clients'
    T_perf_plaintext='%s (plaintext FSD, officially unsupported)'
    T_perf_row_core='Core servers'
    T_perf_core_saves='can save'
    T_perf_core_cannot='cannot save now'
    T_perf_help_title='What it shows'
    T_perf_help_tick='Tick'
    T_perf_help_tick_is='The server tells every client 30 times a second where the aircraft around it are. One such round is a tick, and there are 33.3 ms for it. A server with room needs a few of them. When ticks take longer than that, some are left out, and people see aircraft move late.'
    T_perf_help_thread='Main thread'
    T_perf_help_thread_is='One thread of the server does everything that has an order. It reads what clients send, decides who sees whom, passes on messages and voice, and answers the website. It cannot be spread over more cores, so its share of the time shows best how much room is left. Under 50 % is good. Above 80 % the server is close to its limit.'
    T_perf_help_work='Work'
    T_perf_help_work_is='This is what the main thread does with its time, part by part. The part that grows with the number of people shows what to look at. Voice grows with the number of people who hear somebody. "Snapshots" and "Who sees whom" grow with the number of aircraft that are close to each other.'
    T_perf_help_graphs='Graphs'
    T_perf_help_graphs_is='The newest is on the right. The solid part is the average, and the pale part above it is the longest or highest in that time. The keys + and - change how much time a graph shows. The number on the right is the top of the graph. It changes with what there is to show.'
    T_perf_help_took='How long ticks took'
    T_perf_help_took_is='In the view Ticks, each row of the table is a range of milliseconds, and each column is a moment. The darker a square is, the more ticks took that long. The bar on the right is the share of the last minute.'
    T_perf_help_voice='Voice'
    T_perf_help_voice_is='"Longest wait" is how long a voice packet was in this server, from its arrival until it was sent on. People do not notice 20 ms. Above 60 ms they might hear gaps.'
    T_perf_help_source='Where the figures come from'
    T_perf_help_source_is='openfsdctl asks the server twice a second, at %s. That takes less than a thousandth of the server'\''s time. Prometheus gets the same figures at /metrics, for graphs over days and for alerts.'
    T_join_old_port='Port %s is open for plaintext FSD (unencrypted, officially unsupported). It might be removed in any release. To close it: %s'
    T_join_old_port_used='Port %s is open for plaintext FSD (unencrypted, officially unsupported), and %s connected over it now. It might be removed in any release. To close it: %s'
    T_join_title='Join link'
    T_join_busy='Looking up the link'
    T_join_none='There is no join link, because the client port is off (Server settings, Network).'
    T_join_about='Pilots and controllers paste it into the openfsd client. Everybody also needs an account (Users).'
    T_join_about_web='Pilots and controllers paste it into the openfsd client. Or they open the website and click "Join this network". Everybody also needs an account (Users).'
    T_join_website='Website'
    T_join_website_local='Only this machine can open it (Server settings, Network, Website address and port).'
    T_join_ports='%sPorts that have to be open%s, in this machine'\''s firewall and in your router or at your hosting provider:'
    T_join_port_client='the openfsd client'
    T_join_port_old='plaintext FSD (unencrypted, officially unsupported)'
    T_join_port_website='the website'
    T_join_old_port_move='Port %s, for plaintext FSD, is officially unsupported and might be removed in any release. Move people to the openfsd client, then close the port. Home shows how many people still use it.'
    T_servers_title='Network'
    T_servers_col_server='SERVER'
    T_servers_col_role='ROLE'
    T_servers_col_clients='CLIENTS'
    T_servers_col_status='STATUS'
    T_servers_off_fix='Enter shows what to do.'
    T_servers_off='Enter: ask it again, change its address, or remove it.'
    T_servers_where='%s. %s'
    T_servers_where_region='%s, region %s. %s'
    T_servers_behind='openfsd %s, others run %s.'
    T_servers_servers_one='%s server'
    T_servers_servers_other='%s servers'
    T_servers_clients_one='%s client online'
    T_servers_clients_other='%s clients online'
    T_servers_facts='%s.'
    T_servers_facts_clients='%s, %s.'
    T_servers_facts_version='%s, openfsd %s.'
    T_servers_facts_both='%s, %s, openfsd %s.'
    T_servers_not_well='Not healthy: %s.'
    T_servers_alone='This is the only server. With more servers, more people can be online, and the network can go on when a machine fails.'
    T_servers_same_edge='Two servers have the same edge number, and the core servers let only one of them in.'
    T_servers_old_list='The servers do not all have the newest list.'
    T_servers_ghost='One of the core servers is not in the list of servers.'
    T_servers_wrong_sync='Choose "%s".'
    T_servers_cut='"%s" was cut short. Choose it to finish, or to go back to one core server.'
    T_servers_cut_on='On %s, "%s" was cut short. Choose it there to finish, or to go back to one core server.'
    T_servers_add_help='An edge server (people connect to it) or a relay (passes data on between regions). openfsd is installed on it over SSH.'
    T_servers_add_help_core='An edge server (people connect to it), a relay (passes data on between regions) or another core server. openfsd is installed on it over SSH.'
    T_servers_group='Use three core servers'
    T_servers_group_help='Three servers keep the accounts instead of one, and any one of them can fail. This needs two more machines.'
    T_servers_update='Update every server'
    T_servers_one_by_one='One server at a time. Each must be healthy before the next.'
    T_servers_restart='Restart every server'
    T_servers_setall='Change a setting everywhere'
    T_servers_setall_help='One value for every server: limits, peer to peer, weather and more.'
    T_servers_sync='Sync the servers'
    T_servers_sync_help='Every server gets the newest list, and what it missed while it was off.'
    T_servers_needed='needed'
    T_servers_no_logins='Nobody can sign in during the seconds that %s restarts.'
    T_servers_no_logins_two='There are only two core servers, so nobody can sign in during the seconds that %s restarts.'
    T_servers_no_logins_each='There are only two core servers, so nobody can sign in during the seconds that each of them restarts.'
    T_servers_online_one='%s client is online. The people on a server that restarts are connected again within seconds, there or on another server.'
    T_servers_online_other='%s clients are online. The people on a server that restarts are connected again within seconds, there or on another server.'
    T_servers_restart_title='Restart every server?'
    T_servers_restart_text='One server at a time: %s. Each must be healthy before the next.'
    T_servers_restart_button='Restart'
    T_servers_clash_busy='Comparing the two lists'
    T_servers_clash='%s and %s have different lists of the servers: each list was changed without the other.'
    T_servers_clash_here='This machine and %s have different lists of the servers: each list was changed without the other.'
    T_servers_clash_use='Use the list of %s'
    T_servers_clash_use_here='Use the list of this machine'
    T_servers_clash_later='Decide later'
    T_servers_clash_which='Which list is right? It is copied to every server.'
    T_roles_edge='edge server'
    T_roles_relay='relay'
    T_roles_core='core server'
    T_roles_core_leads='core, leads'
    T_roles_spare='spare'
    T_roles_spare_leads='spare, leads'
    T_roles_witness='witness'
    T_roles_voter='core server'
    T_roles_edge_about='People connect to it: it gives more room, or is closer to them. The accounts stay on the core servers.'
    T_roles_relay_about='Passes data on between regions that are far apart. Nobody connects to it.'
    T_roles_voter_about='Another full core server: it has all the accounts, people connect to it, and it takes over when another one fails.'
    T_roles_witness_about='Only votes on which core server leads. Nobody connects to it, and a very small machine is enough.'
    T_roles_spare_about='Has all the accounts, and takes over for a core server that stays off.'
    T_roles_core_about='Keeps the accounts, and checks every sign-in. People connect to the edge servers.'
    T_roles_all_about='Keeps the accounts, and checks every sign-in. People connect to it too.'
    T_roles_pick='Role'
    T_roles_pick_edge='Edge server'
    T_roles_pick_relay='Relay'
    T_roles_pick_voter='Full core server'
    T_roles_pick_witness='Witness'
    T_roles_pick_spare='Spare'
    T_roles_votes_one='There is %s core server that votes.'
    T_roles_votes_other='There are %s core servers that vote.'
    T_roles_votes_help='One more does not let more of them fail, two more do. An edge server gives more room, a spare is ready to take over.'
    T_roles_group='To keep the accounts on more than one server, go back and choose "%s".'
    T_server_last_answer='It last answered %s.'
    T_server_last_answer_version='It last answered %s, with openfsd %s.'
    T_server_fix='What to do about it'
    T_server_fix_help='The commands for it, to copy.'
    T_server_again='Ask it again'
    T_server_edit='Address, name, region'
    T_server_edit_help='If it has another address now.'
    T_server_remove='Remove it from the network'
    T_server_remove_help='It cannot be stopped from here while it does not answer.'
    T_server_healthy='Healthy'
    T_server_asking='Asking it%s Last known'
    T_server_clients_one='%s client'
    T_server_clients_other='%s clients'
    T_server_facts='%s.'
    T_server_facts_clients='%s, %s.'
    T_server_facts_version='%s, openfsd %s.'
    T_server_facts_both='%s, %s, openfsd %s.'
    T_server_details='Details'
    T_server_logs='Logs'
    T_server_logs_help='What the server wrote.'
    T_server_restart='Restart'
    T_server_stop='Stop'
    T_server_stop_help='The people on it move to another server. It stays part of the network.'
    T_server_start='Start'
    T_server_update='Update to %s'
    T_server_update_help='The version of the network. For a newer release: %s.'
    T_server_rollback='Go back to %s'
    T_server_rollback_help='The version it ran before.'
    T_server_backup='Back up now'
    T_server_backup_help='A copy of the accounts and settings, on that server.'
    T_server_clients_resume_one='Its %s client is connected again within seconds, there or on another server.'
    T_server_clients_resume_other='Its %s clients are connected again within seconds, there or on another server.'
    T_server_clients_move_one='Its %s client moves to another server.'
    T_server_clients_move_other='Its %s clients move to another server.'
    T_server_restart_title='Restart %s?'
    T_server_restart_text='It is off for a few seconds.'
    T_server_no_clients='Nobody is connected to it.'
    T_server_restart_button='Restart'
    T_server_restarting='Restart %s'
    T_server_restarted='%s runs again and is healthy.'
    T_server_stop_title='Stop %s?'
    T_server_stop_text='It stays part of the network. It starts again with the machine, or when you choose "%s" here.'
    T_server_stop_button='Stop'
    T_server_stopping='Stop %s'
    T_server_stopped='%s is stopped.'
    T_server_starting='Start %s'
    T_server_started='%s runs.'
    T_server_update_title='Update %s to %s?'
    T_server_update_text='The database is backed up, then the server restarts. If %s does not work there, the version from before is put back by itself.'
    T_server_update_button='Update'
    T_server_updating='Update %s'
    T_server_updated='%s runs openfsd %s now.'
    T_server_rollback_title='Go back to %s on %s?'
    T_server_rollback_text='It ran %s before. The server restarts, and the version it runs now is kept.'
    T_server_rollback_button='Go back'
    T_server_rolling_back='Go back to %s on %s'
    T_server_rolled_back='%s runs openfsd %s again.'
    T_server_backing_up='Back up %s'
    T_server_backed_up='The backup is on %s, in %s'
    T_server_remove_title='Remove %s from the network?'
    T_server_removing='Remove %s from the network'
    T_server_remove_button='Remove'
    T_server_remove_keep='Cancel'
    T_server_logs_busy='Reading the logs of %s'
    T_facts_server='Server'
    T_facts_addresses='Addresses'
    T_facts_machine='Machine'
    T_facts_state='State'
    T_facts_version='Version'
    T_facts_role='Role'
    T_facts_region='Region'
    T_facts_group='Core servers'
    T_facts_online='Online'
    T_facts_ssh='SSH'
    T_facts_load='Load'
    T_facts_clock='Clock'
    T_facts_system='System'
    T_facts_edge_number='Edge number'
    T_facts_join_link='Join link'
    T_facts_for_clients='For clients'
    T_facts_in_group='Core address'
    T_facts_disk_free='Disk free'
    T_facts_memory_free='Memory free'
    T_facts_state_since='%s, since %s'
    T_facts_version_kept='%s (%s is kept as well)'
    T_facts_member='%s: this is core server %s'
    T_facts_member_leads='%s: this is core server %s (core server %s leads)'
    T_facts_member_few='too few core servers answer: nobody can sign in'
    T_facts_halted='stopped: %s'
    T_facts_ssh_here='%s, from this computer %s'
    T_facts_clock_ok='set automatically (NTP)'
    T_facts_clock_wrong='not set automatically (NTP)'
    T_facts_said='These facts are from %s.'
    T_target_ssh_wrong='USER@HOST or USER@HOST:PORT, such as root@203.0.113.5'
    T_target_caddr_wrong='a numeric address and port, such as 10.0.0.5:%s or [fd00::5]:%s'
    T_target_look_failed='The login works, but the machine could not be checked: %s.'
    T_target_look_silent='The login works, but the machine gave no answer when it was checked.'
    T_target_busy='Logging in to %s to see what is there'
    T_target_no_reach='%s could not be reached.'
    T_target_again='Try again'
    T_target_key_copy='Copy this machine'\''s SSH key there'
    T_target_key_copy_help='It asks for the password of %s on %s, once.'
    T_target_key_make='Make an SSH key for this machine'
    T_target_key_make_help='It has none yet. The new key is then copied there.'
    T_target_show='Show the commands, to copy'
    T_target_other='Another address'
    T_target_key_going='Copying the key %s to %s.'
    T_target_key_failed='The key was not copied. If the machine takes no passwords, add this line to .ssh/authorized_keys there:'
    T_target_enter='Press Enter to continue.'
    T_target_name_taken='There is already a server called %s in this network.'
    T_target_machine='%s, %s, no openfsd yet'
    T_target_machine_openfsd='%s, %s, openfsd %s is there'
    T_add_title='Add a server'
    T_add_says_client='openfsd %s is installed there. Each core server restarts to let it in; the people on it are connected again within seconds.'
    T_add_says_witness='openfsd %s is installed there. Nothing restarts.'
    T_add_says_core='openfsd %s is installed there, and all accounts are copied to it.'
    T_add_says_nothing='Nothing restarts.'
    T_add_which='The machine to add: USER@ADDRESS, as you type it for ssh. A new Linux server is fine. This machine has to log in there with an SSH key, as root or as a user with sudo. If it cannot yet, the next screen helps.'
    T_add_which_other='The machine: USER@ADDRESS, as you type it for ssh.'
    T_add_add='Add it'
    T_add_machine='Machine'
    T_add_name='Name'
    T_add_name_help='What it is called in this network.'
    T_add_host='Address for clients'
    T_add_host_text='The host name or IP address where clients and the other servers reach it.'
    T_add_host_found='Found there: %s.'
    T_add_host_found_two='Found there: %s and %s.'
    T_add_region='Region'
    T_add_region_relay='The region whose edge servers it serves. A short word such as eu or us-east.'
    T_add_region_edge='Only needed if there are relays: the relay of its region serves it. A short word such as eu or us-east.'
    T_add_region_text='A short word such as eu, us-east or ap. A relay serves the edge servers of its region. Without relays it changes nothing.'
    T_add_caddr='Core address'
    T_add_caddr_help='Where the other core servers reach it: a numeric address and a UDP port. A private network between them is best.'
    T_add_caddr_text='A numeric address and a UDP port where the other core servers reach it.'
    T_add_found='This is what was found there. Change what is not right, then add it.'
    T_add_take_title='Use this machine?'
    T_add_take_button='Use it'
    T_add_now_title='Add it now?'
    T_add_now_button='Add it'
    T_add_adding='Add %s'
    T_language_title='Language'
    T_language_tells='The language of openfsdctl on this computer'
    T_language_automatic='Same as the terminal (%s)'
    T_language_automatic_tells='From the environment: LC_ALL, LC_MESSAGES or LANG'
    T_language_about='This changes openfsdctl only. Each user of the network chooses a language on the website or in the openfsd client.'
    T_language_done='Language changed.'
    T_help_usage='Usage: %s'
    T_help_example='Example:'
    T_help_examples='Examples:'
    T_help_status='Show whether the server runs, who is online, the join link, the version and updates.'
    T_help_status_exit='The exit status is 0 if the server is healthy, else 3. With --json, the same for scripts.'
    T_help_status_no_root='Without root, it leaves out what only root can read.'
    T_help_logs='Show what the server wrote: the last 200 lines, oldest first. With the setting log_file they come from that file.'
    T_help_logs_follow='Keep printing new lines. Ctrl-C ends this, not the server.'
    T_help_logs_lines='How many lines to print.'
    T_help_performance='Show live how the server does: how long its ticks take, what its main thread does with its time, traffic, voice and the machine. SERVER is another server of the network. Without it, the page is about this one. The key ? explains the page.'
    T_help_link='Print the join link. People open it, or paste it into the openfsd client.'
    T_help_health='For monitoring: print "healthy" with exit status 0, or what is wrong with exit status 1.'
    T_help_health_no_root='It needs no root, unless the website has another address than port 8000.'
    T_help_version='Print the version of the server. '\''openfsdctl --version'\'' also prints openfsdctl'\''s own.'
    T_help_start='Start the server and wait until it is healthy. It also starts by itself with the machine.'
    T_help_stop='Stop the server. Everybody online is disconnected. It stays stopped until '\''openfsdctl start'\'', or until the machine restarts.'
    T_help_restart='Restart the server and wait until it is healthy. With the openfsd client, people are connected again within seconds.'
    T_help_restart_force='Also restart if the other core servers cannot do without this one now.'
    T_help_settings='Show every setting with its value. With a WORD: only the settings about it, explained.'
    T_help_settings_changed='Only the settings that are not at their default.'
    T_help_get='Print the value of one setting, for scripts. An empty line means that it is not set, and the default applies.'
    T_help_set='Change settings. All values are checked first. Then the server restarts. If it is not healthy with them, the old settings are put back.'
    T_help_set_no_restart='Only save the settings. They apply from the next restart.'
    T_help_set_stdin='Read lines of NAME=VALUE from standard input. That way a password or token does not show in the list of programs.'
    T_help_set_force='Also restart if the other core servers cannot do without this one now.'
    T_help_unset='Put settings back to their defaults. Restarts the server, like set.'
    T_help_setup='Go through the questions of the installation again: name, address, website, HTTPS, backups, updates. It starts from how the server is set up now, and changes only what you change. HTTPS, the firewall and the service are repaired too.'
    T_help_backup='Back up the database while the server runs. Without FILE, the copy goes to /var/lib/openfsd/backups. FILE can also be a folder, such as one on a USB drive.'
    T_help_backup_keep='The backup holds the accounts and their password hashes. Keep copies on another machine, in a safe place.'
    T_help_backups='List the backups on this machine, newest first.'
    T_help_restore='Replace the database with a backup: a name from '\''openfsdctl backups'\'', or a path. Accounts and changes since that backup are lost; the present database is kept beside it. The server restarts. It asks first, except with --yes.'
    T_help_update='Install the newest release. The database is backed up first. If the new version is not healthy here, the old one is put back by itself.'
    T_help_update_check='Only say whether there is a newer release.'
    T_help_update_version='Install this release, such as v2.1.0.'
    T_help_update_bundle='Install from a file, without a download.'
    T_help_update_force='Also update if the server is not healthy now.'
    T_help_rollback='Go back to the version from before the last update. It asks first, except with --yes. With --force, also while another core server is off (nobody can sign in then).'
    T_help_auto_update='Show how automatic updates are set, or change it.'
    T_help_auto_update_channel='stable: finished releases. beta: also release candidates.
dev: also every development build. Default: stable.'
    T_help_auto_update_window='Start updates only between these hours, in this machine'\''s time.'
    T_help_auto_update_window_any='Start updates at any time. This is the default.'
    T_help_auto_update_soak='Hours to wait after a release is published. Default: 24.'
    T_help_auto_update_stagger='Minutes between the servers of a network. Default: 30.'
    T_help_auto_update_now='The server looks for releases every hour. To make it look, and update, now:'
    T_help_firewall='Open the ports that this server needs in ufw or firewalld, and list them for a firewall elsewhere, such as your hosting provider'\''s.'
    T_help_terrain='Download the terrain file now, if this server does not have it: the heights of the earth, so that hills block radio. The setup and updates do this by themselves.'
    T_help_fleet='Manage several servers as one network, over SSH (with a key, no password).'
    T_help_fleet_list='List the servers.'
    T_help_fleet_status='Show how they are. Exit status 1 if one is not healthy.'
    T_help_fleet_add='R: edge (people connect to it; the default), relay (passes data on between regions), voter (full core server), witness (only votes), spare (takes over).'
    T_help_fleet_remove='Remove and stop it. --force: if it does not answer.'
    T_help_fleet_restart='Restart one server at a time.'
    T_help_fleet_update='Update to the newest release or VERSION, one at a time.'
    T_help_fleet_set='Change settings on all servers, or on these.'
    T_help_fleet_make_group='Use three core servers: this one and two new ones.'
    T_help_fleet_make_group_cancel='back to one, if that was cut short.'
    T_help_fleet_sync='Give every server the newest list. --from: whose list is right if two are different.'
    T_help_fleet_push='Send this server'\''s list to all of them.'
    T_help_fleet_connect='Manage a network from a machine that is not a server.'
    T_help_fleet_yes='Do not ask first. Also needed: --replace (openfsd runs there already), add --force (a core server is off).'
    T_help_fleet_away='A server that does not answer is left out and named at the end (status 1).'
    T_help_cluster='Run '\''openfsd cluster'\'' with this server'\''s settings: status, add, remove, ... (docs/runbook.md).'
    T_help_key='Print this server'\''s public key. Clients use it to recognise the server.'
    T_help_bundle='Pack what is installed here into a file, to install the same on a machine without internet access.'
    T_help_install='Install openfsd on this machine. On a terminal it asks what it needs to know. If openfsd runs here already, it is updated; a version that does not run well is replaced by the one before.'
    T_help_install_yes='Ask nothing: use the defaults and the options below.'
    T_help_install_host='The name or address that people connect to.'
    T_help_install_server_name='The name and the place that people see.'
    T_help_install_domain='Set up the website with HTTPS on this domain.'
    T_help_install_ports='Use other ports than 8000 (TCP) and 6810 (UDP).'
    T_help_install_demo='Fly N simulated aircraft.'
    T_help_install_name='What this server is called in its network.'
    T_help_install_what='What to install.'
    T_help_install_migrate='Bring over the accounts of an older server.'
    T_help_install_fresh='Leave an older server alone.'
    T_help_install_without='Leave this out.'
    T_help_install_legacy_fsd='Plaintext FSD on port 6809 (officially unsupported).'
    T_help_migrate_legacy='Bring over the accounts of an older openfsd: from its openfsd.db, an export or a postgres:// address. Without DATABASE: from the older server on this machine.'
    T_help_legacy_rollback='Stop this server, and start the older one that it replaced again.'
    T_help_uninstall='Remove openfsd from this machine. The database, backups and settings stay. With --purge they are deleted too: the accounts, the backups and the server'\''s key are gone for good. The ports it opened in the firewall are closed, and its website is removed from Caddy. It says what will go and asks first, except with --yes.'
    T_help_completion='Complete commands and settings with the Tab key. Installed with openfsd;
elsewhere:  source <(openfsdctl completion bash)'
    T_help_console='Open the menus: the same as openfsdctl without a command.'
    T_help_all_console='without a command: the console (menus)'
    T_help_all_status='Show if it runs, who is online, and the join link.'
    T_help_all_logs='Show what the server wrote. -f keeps following.'
    T_help_all_performance='Show live how the server does.'
    T_help_all_link='Print the join link that people connect with.'
    T_help_all_settings='Show all settings, or explain those about WORD.'
    T_help_all_set='Change settings.'
    T_help_all_setup='Go through the questions of the installation again.'
    T_help_all_backup='Back up the database.'
    T_help_all_backups='(backups: list them)'
    T_help_all_restore='Restore a backup.'
    T_help_all_update='Install the newest release (--check: only look).'
    T_help_all_rollback='Go back to the version before.'
    T_help_all_auto_update='Show or change automatic updates.'
    T_help_all_fleet='Manage several servers as one network.'
    T_help_all_more='openfsdctl help COMMAND explains one.  Guide: github.com/renorris/openfsd'
    T_network_title='Network'
    T_network_cancel='Cancel'
    T_network_back='Back'
    T_network_not_now='Not now'
    T_network_go_back='Go back'
    T_network_name='Name'
    T_network_name_tells='What it is called in this network.'
    T_network_name_taken='There is already a server called %s.'
    T_network_ssh='SSH address'
    T_network_ssh_tells='USER@ADDRESS: how the other servers and your own computer log in there.'
    T_network_ssh_ask='USER@ADDRESS, or USER@ADDRESS:PORT.'
    T_network_host='Address for clients'
    T_network_host_tells='The host name or IP address where clients reach it.'
    T_network_host_in_link='It is part of the join link: people need the new link when it changes.'
    T_network_host_ask='A host name or an IP address, without a port.'
    T_network_region='Region'
    T_network_region_tells='A relay serves the edge servers of its region.'
    T_network_region_ask='A short word such as eu, us-east or ap. Leave it empty for none.'
    T_network_core_address='Core address'
    T_network_core_address_tells='Where the other two core servers reach it: a numeric address and a UDP port.'
    T_network_group='Use three core servers'
    T_network_group_keep='Keep the three core servers'
    T_network_group_keep_tells='What is left to do is done now.'
    T_network_group_back='Go back to one core server'
    T_network_group_back_ask='Go back to one core server?'
    T_network_group_works='The last try was cut short, but the three core servers work: this one, %s and %s.'
    T_network_group_cut='The last try was cut short. %s After that you can try again.'
    T_network_group_second_ask='Three servers then keep the accounts: this one and two more. Any one of them can fail, and the network goes on. This needs two Linux machines that this one can log in to over SSH.

The second server, USER@ADDRESS:'
    T_network_group_third_ask='The third server, USER@ADDRESS. A very small machine is enough for it.'
    T_network_group_same_machine='%s is the same machine as %s. Three different machines are needed.'
    T_network_group_same_name='Both servers are called %s. Give one of them another name.'
    T_network_group_go='Use these three servers'
    T_network_group_go_tells='It takes about 10 seconds. This server is backed up and restarts once.'
    T_network_group_go_fails='If something does not work, this server runs alone again with all its data, unless the other two could go on without it.'
    T_network_group_id='Shared name'
    T_network_group_id_tells='The core servers share this name, and refuse a server with another one.'
    T_network_group_id_ask='Any short name.'
    T_network_group_this='This server'\''s address'
    T_network_group_this_ask='Where the other two reach this server: a numeric address and a UDP port.'
    T_network_group_private='A private network between them is best.'
    T_network_group_second='Second server: %s'
    T_network_group_third='Third server: %s'
    T_network_group_kind='Kind'
    T_network_group_kind_voter='full core server'
    T_network_group_kind_witness='witness (only votes)'
    T_network_group_third_kind='The third server'
    T_network_group_voter='Full core server'
    T_network_group_witness='Witness'
    T_network_group_found='This is what was found. Change what is not right.'
    T_network_group_take='Use these machines?'
    T_network_group_take_yes='Use them'
    T_network_edit='Address, name, region'
    T_network_edit_save='Save'
    T_network_edit_no_restart='Nothing restarts.'
    T_network_edit_restart='%s restarts; the people on it are connected again within seconds.'
    T_network_edit_title='Change %s'
    T_network_all='Change a setting everywhere'
    T_network_all_reading='Reading the settings of every server'
    T_network_all_no_answer='No server answers.'
    T_network_all_intro='Settings of one server alone (addresses, ports, files) are not here. Change them on that server, in Server settings.'
    T_network_all_differs='differs'
    T_network_all_everywhere='Everywhere'
    T_network_all_values='Now: %s.'
    T_network_all_value_on='%s on %s'
    T_network_all_value_now='It is %s now.'
    T_network_all_ask='Change %s on every server: %s?'
    T_network_all_restart_one='%d server restarts: %s.'
    T_network_all_restart_other='%d servers restart, one at a time: %s.'
    T_network_all_yes='Change'
    T_network_all_title='Change %s'
    T_network_update='Update every server'
    T_network_update_asking_releases='Asking GitHub for releases'
    T_network_asking_github='Asking GitHub'
    T_network_update_runs='%s runs %s'
    T_network_update_behind='The newest version in this network is openfsd %s; %s.'
    T_network_update_level='Every server runs openfsd %s.'
    T_network_update_level_answering='Every server that answers runs openfsd %s.'
    T_network_update_to='Update to %s'
    T_network_published='Published %s.'
    T_network_what_is_new='What is new'
    T_network_new_in='What is new in %s'
    T_network_no_notes='There are no notes for it here. Its page: %s'
    T_network_update_same='Bring every server to %s'
    T_network_update_same_tells='No download from GitHub: this version runs in the network already.'
    T_network_update_other='Another version'
    T_network_update_which='Enter a release, such as v2.1.0. It cannot be older than what runs now, because it might not be able to read the data.'
    T_network_update_version_wrong='Enter a version such as v2.1.0.'
    T_network_update_older='That version is older than what runs on %s.'
    T_network_update_ask='Update the network to %s?'
    T_network_update_tells='One server at a time: %s. Each is backed up first, and watched for 20 seconds before the next. If %s does not work on one of them, that server goes back to what it runs now and the others stay as they are.'
    T_network_update_without='Left out, because there is no answer: %s.'
    T_network_update_yes='Update'
    T_network_needs_terminal='the console needs a terminal (try: openfsdctl help fleet)'
    T_network_updates_title='Updates'
    T_network_updates_runs='This server runs openfsd %s.'
    T_network_updates_out_now='openfsd %s is out.'
    T_network_updates_out='openfsd %s is out'
    T_network_updates_running='openfsd %s is being installed now.'
    T_network_updates_cut='The update from openfsd %s to %s was cut short. It is finished by itself within the hour.'
    T_network_updates_updated='It was updated from %s to %s on %s.'
    T_network_updates_went='It went back from %s to %s on %s.'
    T_network_updates_last_check='The last check said: %s.'
    T_network_updates_look_again='Look again now'
    T_network_updates_look_again_tells='The update is finished if openfsd %s runs well now.'
    T_network_updates_finish='Finish the update now'
    T_network_updates_finish_tells='openfsd %s stays if it runs well here. If it never did, openfsd %s comes back.'
    T_network_updates_finishing='Finish the update'
    T_network_updates_finished='The update is finished.'
    T_network_updates_install='Install openfsd %s'
    T_network_updates_install_tells='Shows what is new, and asks first.'
    T_network_updates_check='Look for a new release now'
    T_network_updates_checked='checked %s'
    T_network_updates_never_checked='never checked'
    T_network_updates_none='No update'
    T_network_updates_not_checked='Nothing was checked'
    T_network_updates_try_later='Try again later.'
    T_network_updates_auto='Automatic updates'
    T_network_updates_on='on'
    T_network_updates_off='off'
    T_network_updates_auto_on='New releases are installed by themselves. If one does not work here, the version before is put back. Enter turns this off.'
    T_network_updates_auto_off='Off: administrators are told about new releases when they log in, and you install them here. Enter turns this on.'
    T_network_updates_auto_now_on='Automatic updates are on.'
    T_network_updates_auto_now_off='Automatic updates are off.'
    T_network_updates_channel='Which releases'
    T_network_updates_channel_tells='stable: finished releases. beta: also release candidates. dev: also every development build.'
    T_network_updates_stable='Finished releases. For servers people rely on.'
    T_network_updates_beta='Also release candidates: nearly finished, and tried by few.'
    T_network_updates_dev='Also a build of every change. Some might not work.'
    T_network_updates_channel_now='Releases are taken from %s.'
    T_network_updates_window='At what time of day'
    T_network_updates_window_tells='When updates may start, in this machine'\''s time.'
    T_network_updates_window_any='any time'
    T_network_updates_hours='%s h'
    T_network_updates_minutes='%s min'
    T_network_updates_window_ask='Two hours of the day such as 02-05: updates start between 02:00 and 05:00. Or type any, for any time. On this machine it is %s now.'
    T_network_updates_window_now='Updates are installed during these hours: %s.'
    T_network_updates_window_now_any='Updates are installed at any time.'
    T_network_updates_soak='How long to wait after a release'
    T_network_updates_soak_tells='So that problems show up elsewhere first.'
    T_network_updates_soak_ask='In hours. 24 is a good value; 0: at once.'
    T_network_updates_soak_now='Releases are installed when they are %s h old.'
    T_network_updates_stagger='Time between two servers of the network'
    T_network_updates_stagger_tells='They take turns, so that they are never off together.'
    T_network_updates_stagger_title='Time between two servers'
    T_network_updates_stagger_ask='In minutes.'
    T_network_updates_stagger_now='The servers are updated %s min apart.'
    T_network_updates_back='Go back to openfsd %s'
    T_network_updates_back_tells='The version from before the last update.'
    T_network_updates_again='Go to openfsd %s again'
    T_network_updates_again_tells='This server went back from it.'
    T_network_updates_back_ask='Go back to openfsd %s?'
    T_network_updates_again_ask='Go to openfsd %s again?'
    T_network_updates_restarts='The server restarts.'
    T_network_updates_back_after='openfsd %s is not installed by itself again after this; you can still install it here.'
    T_network_updates_again_yes='Go to %s'
    T_network_updates_going='Go to openfsd %s'
    T_network_updates_runs_now='openfsd %s runs now.'
    T_network_updates_retry_ask='This server went back from it before, so it is not installed by itself. You can try it again. If it does not work, %s comes back as it did then.'
    T_network_updates_retry='Try it again'
    T_network_updates_leave='Cancel'
    T_network_updates_offer_all='Update the whole network'
    T_network_updates_offer_all_tells='One server at a time. Each must be healthy before the next.'
    T_network_updates_offer_go='Install it'
    T_network_updates_offer_only_this='Install it on this server only'
    T_network_updates_offer_runs='This server runs %s.'
    T_network_updates_offer_tells='The database is backed up first, then the server restarts.'
    T_network_updates_offer_undo='If %s does not work here, %s comes back by itself.'
    T_network_updates_old_runs='openfsd %s runs again'
    T_network_updates_old_back='openfsd %s is back, but does not run either'
    T_network_updates_other_running='another update is running'
    T_network_server_title='This server'
    T_network_server_start='Start'
    T_network_server_stop_trying='Stop trying'
    T_network_server_stop_trying_tells='The server is started again every few seconds until you stop it.'
    T_network_server_restart='Restart'
    T_network_server_stop='Stop'
    T_network_server_stopping='Stop the server'
    T_network_server_stopped='The server is stopped.'
    T_network_server_details='Details'
    T_network_server_details_tells='Version, addresses, disk, memory, clock, and where the files are.'
    T_network_server_looking='Looking at this machine'
    T_network_server_setup='The setup questions again'
    T_network_server_setup_tells='Name, address, HTTPS, ports, firewall, backups and updates, as they are now. Nothing changes until you choose Apply.'
    T_network_server_everyone='Sign everyone out'
    T_network_server_everyone_tells='For when somebody else might have a password or a sign-in.'
    T_network_server_everyone_ask='Sign everyone out?'
    T_network_server_everyone_ask_tells='Everybody, including you, has to sign in again on the website and in other programs. People who are online now stay online.'
    T_network_server_everyone_done='Everybody was signed out.'
    T_network_server_everyone_not_done='Nobody was signed out'
    T_network_server_part_server='Server'
    T_network_server_part_machine='Machine'
    T_network_server_part_files='Where things are'
    T_network_server_state='State'
    T_network_server_version='Version'
    T_network_server_version_kept='%s (%s is kept as well)'
    T_network_server_role='Role'
    T_network_server_role_all='everything on one server'
    T_network_server_role_part='%s server of a network'
    T_network_server_group='Core servers'
    T_network_server_group_works='%s: this is core server %s (core server %s leads)'
    T_network_server_group_cut='%s: this is core server %s (leader: %s), %stoo few core servers answer: nothing can be saved%s'
    T_network_server_group_level='compatibility level %s (this release goes up to %s)'
    T_network_server_group_halted='stopped: %s'
    T_network_server_online='Online'
    T_network_server_join_link='Join link'
    T_network_server_website='Website'
    T_network_server_website_none='only this machine can open it'
    T_network_server_disk='Disk free'
    T_network_server_memory='Memory free'
    T_network_server_load='Load'
    T_network_server_load_of_one='%s (with %s processor)'
    T_network_server_load_of_other='%s (with %s processors)'
    T_network_server_clock='Clock'
    T_network_server_clock_set='%s, set automatically (NTP)'
    T_network_server_clock_not_set='%s, %snot set automatically (NTP)%s'
    T_network_server_system='System'
    T_network_server_settings='Settings'
    T_network_server_database='Database'
    T_network_server_key='Server'\''s key'
    T_network_server_backups='Backups'
    T_network_server_log='openfsdctl log'
    T_network_home_title='Home'
    T_network_home_looking='Looking at this server'
    T_network_home_needs_terminal='the console needs a terminal (try: openfsdctl help)'
    T_network_home_online_one='%d online.'
    T_network_home_online_other='%d online.'
    T_network_home_online_demo_one='%d online (%s simulated).'
    T_network_home_online_demo_other='%d online (%s simulated).'
    T_network_home_last_backup='Last backup %s ago.'
    T_network_home_start='Start the server'
    T_network_home_start_again='Try to start it again'
    T_network_home_port_taken='First stop %s, or give openfsd another port in Server settings, Network.'
    T_network_home_undo='Undo the last change of the settings'
    T_network_home_errors='See what the server wrote'
    T_network_home_errors_tells='The errors in the logs.'
    T_network_home_warnings_tells='The warnings and errors in the logs.'
    T_network_home_disk='The disk is nearly full: %s MB are free'
    T_network_home_disk_tells='Without free space the server cannot save anything. Delete backups that you do not need, or make the disk larger.'
    T_network_home_undone='An update was undone'
    T_network_home_new_auto='It is installed by itself. Enter installs it now, or shows what is new.'
    T_network_home_new_by_hand='Enter shows what is new, and installs it.'
    T_network_home_port='Port %s (officially unsupported) is open'
    T_network_home_port_tells='It is for plaintext FSD (unencrypted, officially unsupported), and it might be removed in any release.'
    T_network_home_port_nobody='Nobody uses it now.'
    T_network_home_port_users_one='%d client uses it now.'
    T_network_home_port_users_other='%d clients use it now.'
    T_network_home_port_close='Enter closes it.'
    T_network_home_port_connected_one='%d connected'
    T_network_home_port_connected_other='%d connected'
    T_network_home_port_ask='Close port %s (officially unsupported)?'
    T_network_home_port_ask_tells='People who still use plaintext FSD (officially unsupported) need the openfsd client and the join link then.

The server restarts. To open the port again: Server settings, Network.'
    T_network_home_port_yes='Close the port'
    T_network_home_port_no='Cancel'
    T_network_home_port_closing='Close port %s (officially unsupported)'
    T_network_home_port_closed='The port is closed. Nobody can connect over it from other machines now.'
    T_network_home_backup_tells='Enter goes to Backups.'
    T_network_home_clock='The clock is not set automatically'
    T_network_home_clock_tells='Sign-ins and links with other servers need the right time. Enter turns this on.'
    T_network_home_clock_setting='Set the clock automatically'
    T_network_home_clock_done='The clock is set automatically now.'
    T_network_home_clock_waits='this is turned on, but no time has arrived yet. If it stays like this, a firewall might block it (UDP port 123)'
    T_network_home_undo_ask='Undo the last change of the settings?'
    T_network_home_undo_ask_tells='The server starts again with the settings from before that change.'
    T_network_home_undo_yes='Undo it'
    T_network_home_undoing='Undo the last change'
    T_network_home_undo_done='Undone, and the server runs again.'
    T_network_home_clients='Who is online'
    T_network_home_clients_tells='Send messages, disconnect or suspend somebody.'
    T_network_home_users='Users'
    T_network_home_users_tells='Create accounts, find people, change ratings, set new passwords.'
    T_network_home_share='Join link'
    T_network_home_share_tells='What people need to connect, and the ports that have to be open.'
    T_network_home_site='Name and welcome message'
    T_network_home_site_tells='Also the location and the website'\''s address.'
    T_network_home_config='Server settings'
    T_network_home_config_tells='Ports, limits, backups, demo traffic, and undoing a change.'
    T_network_home_backups='Backups'
    T_network_home_backups_tells='Make one, restore one, or copy one to your computer.'
    T_network_home_backups_age='%s ago'
    T_network_home_updates_tells='New releases, automatic updates, and going back.'
    T_network_home_updates_out='%s is out'
    T_network_home_logs='Logs'
    T_network_home_logs_tells='What the server wrote.'
    T_network_home_logs_errors_one='%d error today'
    T_network_home_logs_errors_other='%d errors today'
    T_network_home_network_tells='Several servers: add, remove and update them, or use three core servers.'
    T_network_home_network_servers_one='%d server'
    T_network_home_network_servers_other='%d servers'
    T_network_home_network_only_tells='The servers you manage from this machine.'
    T_network_home_server_tells='Start, stop, restart, details, and the setup questions.'
    T_install_title='Installing openfsd'
    T_install_machine='On %s (%s).'
    T_install_building='Building from source.'
    T_install_step_tools='Install the tools it needs (curl, jq)'
    T_install_step_build='Build openfsd from source (%s)'
    T_install_step_bundle='Check the bundle %s'
    T_install_step_download_again='Download openfsd again: the program here is damaged'
    T_install_step_look='Look for a newer openfsd than %s'
    T_install_step_download='Download openfsd %s for %s and check it'
    T_install_step_download_latest='Download openfsd (latest release) for %s and check it'
    T_install_step_update='Back up and put the new version in place'
    T_install_step_install='Install the server and its service'
    T_install_step_name='Name this machine'
    T_install_no_bundle='%s is not an openfsd bundle'
    T_install_no_release='there is no openfsd release for this kind of machine (%s) yet'
    T_install_dev_build='there is no openfsd release yet: installing the development build %s (it moves to the first release on its channel)'
    T_install_over_damaged='the program of openfsd here is damaged: installing %s over it'
    T_install_from_source_stays='openfsd %s was built from source, so it stays. To install a release instead, add: --version %s'
    T_install_no_sudo='run this as root (sudo is not installed)'
    T_install_needs_root='this needs root: use | sudo bash, or run it as root'
    T_install_no_tmp='cannot write to /tmp'
    T_install_nothing_changed='nothing was changed'
    T_install_failed='%s Nothing was changed. (Details: %s)'
    T_install_failed_download='%s Nothing was changed. Without a connection to GitHub, bring %s of a release here and add: --bundle FILE (Details: %s)'
    T_install_failed_half='the installation did not finish. %s When the cause is fixed, run it again. (Details: %s)'
    T_install_hand_over='going on with the installer of openfsd %s'
    T_install_hand_over_unknown='going on with the installer of the release that was downloaded'
    T_install_no_option='openfsd %s does not have %s yet; it comes with a later release'
    T_install_no_option_unknown='the release that was downloaded does not have %s yet; it comes with a later release'
    T_install_no_safe_move='an older openfsd server is on this machine (%s), and openfsd %s, the newest release, cannot move it over safely yet. The next release can: run this command again when it is out'
    T_install_no_safe_move_unknown='an older openfsd server is on this machine (%s), and the newest release of openfsd cannot move it over safely yet. The next release can: run this command again when it is out'
    T_install_bad_value='%s %s: %s'
    T_install_bad_version='%s %s: this takes a version such as v2.0.0'
    T_install_bad_channel='--channel takes stable, beta or dev'
    T_install_bad_password='OPENFSD_ADMIN_PASSWORD: %s; nothing was changed'
    T_install_no_file='there is no file %s; nothing was changed'
    T_install_no_source='%s does not have the source of openfsd; nothing was changed'
    T_install_no_folder='there is no folder %s; nothing was changed'
    T_install_fresh_and_migrate='--fresh and --migrate cannot be used together'
    T_install_not_linux='This installer sets up Linux servers. On %s:
  - Docker:      docker compose up -d   (in a checkout of %s)
  - From source: make && ./openfsd       (see docs/install.md)
  - The openfsd client: %s'
    T_install_no_systemd='warning: no systemd: openfsd is installed but not run as a service'
    T_install_stopped='Stopped. Nothing was changed.'
    T_install_stopped_half='Stopped in the middle of the installation. To finish it, run it again.'
    T_install_stopped_settings='Stopped. The settings were not changed.'
    T_install_stopped_setup='Stopped. openfsd is installed, but not set up yet. To go on: sudo openfsdctl setup'
    T_install_again='openfsd is already installed'
    T_install_again_runs='This machine runs openfsd %s.'
    T_install_again_damaged='Its program is damaged: it does not start.'
    T_install_again_repair='Install openfsd again'
    T_install_again_repair_tells='The accounts and the settings stay.'
    T_install_again_console='Open the console'
    T_install_again_console_tells='Manage this server.'
    T_install_again_update='Update openfsd'
    T_install_again_update_tells='Look for a newer release and install it. If the server does not run well with it, the version before is put back.'
    T_install_again_setup='Run the setup again'
    T_install_again_setup_tells='Name, address, HTTPS and more, starting from how it is set up now.'
    T_install_quit='Quit'
    T_install_build_ask='No release to download'
    T_install_build_ask_tells='There is no openfsd release for this kind of machine (%s) yet. It can be built from source here: that needs a C compiler (installed if it is missing) and takes a few minutes.'
    T_install_build_yes='Build from source'
    T_install_unchanged='Nothing was changed.'
    T_install_done_not_started='installed (not started)'
    T_install_older_untouched='The older server was not touched.'
    T_install_settings_unchanged='Nothing was changed in the settings.'
    T_install_not_started='openfsd is installed, but not started. To go on: sudo openfsdctl setup'
    T_install_older_database='an older server'\''s database is at %s; to use it: --migrate %s'
    T_install_older_many='there is more than one older openfsd server on this machine. Say which one to replace with --migrate DATABASE, or none with --fresh; nothing was changed'
    T_install_older_unreadable='the data of %s could not be read (see %s); nothing was changed'
    T_install_moving_one='bringing over from %s: %s account'
    T_install_moving_other='bringing over from %s: %s accounts'
    T_cli_unknown_option='this command has no option %s'
    T_cli_unknown_argument='this command does not take %s'
    T_cli_takes='%s takes %s'
    T_cli_no_command='there is no command %s.'
    T_cli_did_you_mean='Did you mean: %s'
    T_cli_all_commands='All of them: openfsdctl help'
    T_cli_not_installed='(not installed)'
    T_cli_install_first='openfsd is not installed on this machine. To install it: sudo openfsdctl install'
    T_cli_no_terminal='the menus need a terminal. For the commands: openfsdctl help'
    T_cli_no_terminal_fleet='the menus need a terminal. For the commands: openfsdctl help fleet'
    T_cli_console_needs_terminal='the console needs a terminal'
    T_cli_no_join_link='no join link: the server is not running. sudo openfsdctl status says more'
    T_cli_key_needs_root='only root can read the server'\''s key file: sudo openfsdctl key'
    T_cli_link_needs_root='only root can read the join link: sudo openfsdctl link'
    T_cli_which_backup='say which backup to restore: '\''openfsdctl backups'\'' lists them'
    T_cli_move_one='migrate-legacy takes one DATABASE'
    T_cli_move_install_first='install the new server first: openfsdctl install (it finds the older one by itself)'
    T_cli_move_see_above='see above; nothing new was started'
    T_cli_move_many='there is more than one older server here: give the path of the database to bring over'
    T_cli_move_none='no older openfsd server was found: give the path of its database'
    T_cli_move_unreadable='the older server'\''s database could not be read (see %s); nothing was changed'
    T_cli_move_title='Moving over the older server'
    T_cli_move_from='From %s'
    T_cli_move_step_try='Try it with a copy'
    T_cli_move_step_ports='Check that the ports are free'
    T_cli_move_step_stop='Stop this server and the old one'
    T_cli_move_step_import_one='Bring over %s account and the settings'
    T_cli_move_step_import_other='Bring over %s accounts and the settings'
    T_cli_move_step_start='Start openfsd'
    T_cli_move_step_answers='Check that it answers'
    T_cli_move_step_retire='Keep the old server from starting again'
    T_cli_back_none='no older server was replaced on this machine (or it is back already)'
    T_cli_back_ask='Stop the new openfsd and start the old one again (%s)?
Everybody online is disconnected. Accounts and passwords that changed since the move stay with the new server. [y/N]'
    T_cli_unchanged='Nothing was changed.'
    T_cli_back_done='the new server is stopped; its accounts and settings stay in %s. To move again: sudo openfsdctl install'
    T_cli_auto_on='Automatic updates are on.'
    T_cli_auto_off='Automatic updates are off.'
    T_cli_auto_off_tells='This server only looks for releases, every hour.
To turn them on: sudo openfsdctl auto-update on'
    T_cli_auto_channel='Channel'
    T_cli_auto_stable='releases only'
    T_cli_auto_beta='release candidates too'
    T_cli_auto_dev='every development build too'
    T_cli_auto_window='When'
    T_cli_auto_window_any='at any time'
    T_cli_auto_window_hours='between these hours: %s, in this machine'\''s time'
    T_cli_auto_soak='Waits'
    T_cli_auto_soak_hours='%s h after a release is published'
    T_cli_auto_soak_network='%s h after a release is published, and %s min between the servers of the network'
    T_cli_auto_last='Last look'
    T_cli_auto_result='Result'
    T_cli_auto_undone='Undone'
    T_cli_auto_note='Note'
    T_cli_auto_change='To change it: openfsdctl help auto-update'
    T_cli_fleet_which='say which server: openfsdctl fleet list shows them'
    T_cli_fleet_which_ssh='say which server: USER@HOST, as you type it for ssh'
    T_cli_fleet_unknown='there is no server %s in the network. Its servers are: %s'
    T_cli_fleet_none='no servers were added to this one yet. To add one: openfsdctl help fleet'
    T_cli_fleet_no_network='this machine knows no network yet. Get its list of servers from any of them: openfsdctl fleet connect root@SERVER'
    T_cli_fleet_alone='This is the only server. To add another one: openfsdctl help fleet'
    T_cli_fleet_name_taken='there is already a server called %s in the network'
    T_cli_fleet_bad_ssh='%s is not an address to log in to with SSH. It takes %s'
    T_cli_col_name='NAME'
    T_cli_col_ssh='SSH'
    T_cli_col_role='ROLE'
    T_cli_col_address='ADDRESS'
    T_cli_col_number='NUMBER'
    T_cli_col_member='CORE SERVER'
    T_cli_col_version='VERSION'
    T_cli_col_clients='CLIENTS'
    T_cli_col_status='STATUS'
    T_cli_problem_ghost_runs='Core server %s at %s is not in the list of servers, because adding it was cut short. To finish, add it again: openfsdctl fleet add USER@%s --role voter'
    T_cli_problem_ghost_off='Core server %s at %s is not in the list of servers, because adding it was cut short. It does not run. To remove it: openfsdctl fleet sync'
    T_cli_problem_same_number='%s and %s have the same edge number, %s, and the core servers let only one of them in. To repair it: openfsdctl fleet sync'
    T_cli_problem_group_cut='On %s, the change to three core servers was cut short. To finish it there: openfsdctl fleet make-group. To go back to one core server: openfsdctl fleet make-group --cancel'
    T_cli_problem_lists='The servers have different lists of the network. To repair it: openfsdctl fleet sync'
    T_cli_looking_at='looking at %s'
    T_cli_cannot_look_at='could not look at %s: %s'
    T_cli_add_no_cluster_addr='%s is for core servers (voter, witness, spare), not for the role %s'
    T_cli_add_no_region='%s is for edge servers and relays, not for the role %s'
    T_cli_add_no_group='there is only one core server. Use three first: openfsdctl fleet make-group'
    T_cli_add_bad_role='--role takes edge, relay, voter, witness or spare'
    T_cli_add_replace='nothing was changed. To use that machine, add: --replace'
    T_cli_add_replace_ask='Use that machine?'
    T_cli_add_force='nothing was changed. To add it now, add: --force'
    T_cli_add_force_ask='Add it now?'
    T_cli_add_at='%s: %s at %s'
    T_cli_add_in_region='%s: %s at %s, region %s'
    T_cli_add_member='%s: %s at %s, for the other core servers %s'
    T_cli_region_expected='a short word such as eu or us-east'
    T_cli_region_too_long='at most 31 characters'
    T_cli_group_nothing_to_cancel='there is nothing to cancel: no change to three core servers was cut short on this server'
    T_cli_group_cancel_ask='Go back to one core server?'
    T_cli_group_works='the last try was cut short, but the three core servers work: this one, %s (%s) and %s (%s). To keep them: openfsdctl fleet make-group, without any servers. To go back to one: openfsdctl fleet make-group --cancel'
    T_cli_group_keep_ask='The last try was cut short, but the three core servers work: this one, %s and %s. Keep them, and do what is left?'
    T_cli_group_servers='make-group takes USER@HOST of two more servers. To choose names and addresses yourself: SSH NAME IP:PORT HOST for the second server, and the same for the third'
    T_cli_group_bad_address='make-group: "%s" is not an address and port such as %s'
    T_cli_group_bad_kind='the third server is a voter or a witness, not "%s"'
    T_cli_group_replace='To use it, add: --replace'
    T_cli_group_same_machine='%s and %s are the same machine: three different machines are needed'
    T_cli_group_same_name='both servers are called %s: give them different names'
    T_cli_group_plan='Three core servers, together called %s: %s (%s), %s (%s) and %s (%s, %s).'
    T_cli_group_ask='Use these three core servers? This server restarts once; the people on it are connected again within seconds.'
    T_cli_set_nothing='say what to change: NAME=VALUE'
    T_cli_set_no_value='%s is neither NAME=VALUE nor a server of this network'
    T_cli_set_no_value_line='every line has to be NAME=VALUE'
    T_cli_set_expected='%s takes %s'
    T_cli_set_one_server='%s is different on every server. Name the server: openfsdctl fleet set %s SERVER'
    T_cli_set_demo_where='%s has the role %s. Demo traffic flies only on a core server that people connect to: %s'
    T_cli_set_sweatbox_where='%s has the role %s. The sweatbox runs only on a core server that people connect to: %s'
    T_cli_set_ask='Change this on %s? One server restarts at a time; the people on it are connected again within seconds.'
    T_cli_set_ask_all='Change this on every server of the network? One server restarts at a time; the people on it are connected again within seconds.'
    T_cli_edit_region_value='--region takes a value ('\'''\'' for none)'
    T_cli_edit_what='say what to change: --ssh, --host, --region or --name'
    T_cli_connect_is_server='this machine is a server itself, with its own list of servers. To add servers to it: openfsdctl fleet add'
    T_cli_connect_not_installed='openfsd is not installed on %s, or not with openfsdctl'
    T_cli_connect_no_list='%s has no list of servers'
    T_cli_connect_forget_ask='This machine manages the network %s. Forget its list here and take this one?'
    T_cli_connect_other_address='%s is %s in the list of servers, which does not answer from here: this computer uses %s for it'
    T_cli_connect_done='This machine manages the network %s now, without openfsd running on it. Its servers:'
    T_cli_connect_hint='If a server has another address for this computer: openfsdctl fleet connect USER@HOST with that address'
    T_cli_update_one='update takes one VERSION, and names of servers'
    T_cli_update_unknown='%s is neither a version such as v2.1.0 nor a server of this network'
    T_cli_update_no_version='no server of the network says which version it runs'
    T_cli_update_older='%s is older than what runs on %s, and might not be able to read the data there. To go back on one server: openfsdctl rollback, on that server'
    T_cli_update_ask='Update %s to openfsd %s, one at a time? The people on a server that restarts are connected again within seconds, there or on another server.'
    T_cli_update_ask_all='Update every server of the network to openfsd %s, one at a time? The people on a server that restarts are connected again within seconds, there or on another server.'
    T_cli_restart_ask='Restart %s, one at a time? The people on a server that restarts are connected again within seconds.'
    T_cli_restart_ask_all='Restart every server of the network, one at a time? The people on a server that restarts are connected again within seconds.'
    T_cli_sync_clash='%s and %s have different lists of the servers: each list was changed without the other.'
    T_cli_sync_clash_here='This machine and %s have different lists of the servers: each list was changed without the other.'
    T_cli_sync_which='Say which list is right: openfsdctl fleet sync --from %s, or --from %s'
    T_cli_remove_one='fleet remove takes one server at a time'
    T_cli_remove_away='%s does not answer%s. %s To remove it from the list: openfsdctl fleet remove %s --force'
    T_cli_remove_ask='Remove %s from the network?'
    T_update_lock_waits='another openfsdctl is looking for an update or installing one: waiting until it is done'
    T_update_undone='openfsd %s was installed on %s and removed again: %s'
    T_update_not='openfsd was not updated: %s'
    T_update_not_yet='openfsd was not updated: %s. First run: sudo openfsdctl update --version %s'
    T_update_not_cluster='openfsd was not updated: %s. Solve this first, or update now with --force: people might not be able to sign in while it restarts'
    T_update_not_backup='openfsd was not updated: its database could not be backed up first. To update without this backup, add --force'
    T_update_not_unwell='openfsd was not updated, because this server has a problem that an update might make worse (%s). Solve it first, or update now with --force'
    T_update_why_running='another update is running'
    T_update_why_file='the file %s cannot be used'
    T_update_why_too_old='openfsd %s can only replace %s or a newer version, and %s is installed here'
    T_update_why_backup='the database could not be backed up first'
    T_update_why_room='nothing could be written to the disk (is it full?)'
    T_update_why_files='its files could not be put in place (is the disk full?)'
    T_update_why_shutdown='this machine is shutting down'
    T_update_why_cut='the update was interrupted'
    T_update_why_damaged='the program file of openfsd is damaged'
    T_update_why_not_run='the update was interrupted before the new version ran'
    T_update_why_somebody='somebody went back to the earlier version'
    T_update_why_download='it could not be downloaded'
    T_update_running='another update is running'
    T_update_runs_already='openfsd %s is installed already'
    T_update_starts='updating openfsd from %s to %s'
    T_update_cluster_behind='not every core server has the newest data (%s): the update goes on'
    T_update_not_installed='openfsd %s was not installed: %s. This server still has %s'
    T_update_not_installed_lost='openfsd %s was not installed: %s. The program of %s could not be put back either, so openfsd cannot start. Free some disk space, then run the installer again'
    T_update_status_unfinished='the update from %s to %s that began on %s is not finished. If it was interrupted, openfsdctl finishes it within an hour. To finish it now: sudo openfsdctl update'
    T_update_status_updated='updated from %s to %s'
    T_update_status_went='changed from %s to %s'
    T_update_status_cut='the update from %s to %s was interrupted. This server still has %s'
    T_update_goes_back='openfsd %s does not work here (%s): going back to %s'
    T_update_waits_core='waiting until all core servers have the same data: %s'
    T_update_updated='updated to %s'
    T_update_later='this machine is shutting down: openfsdctl finishes the update after the next start'
    T_update_runs_again='openfsd %s runs again'
    T_update_back_unwell='openfsd %s is installed again, but it does not work either: %s. To see what is wrong: sudo openfsdctl status'
    T_update_back_failed='openfsd %s could not be put back (the reason is above). To see what is wrong: sudo openfsdctl status'
    T_update_settles='the update from openfsd %s to %s was interrupted: finishing it now'
    T_update_has_problem='openfsd %s has a problem: %s'
    T_update_waits_stopped='openfsd was not running on %s, so the update from %s to %s could not be finished. Start openfsd, and openfsdctl finishes the update within an hour: sudo openfsdctl start'
    T_update_waits_others='it is not known yet whether openfsd %s works here: this server does not reach a core server, or too few core servers answer'
    T_update_waits_others_back='it is not known yet whether openfsd %s works here: this server does not reach a core server, or too few core servers answer. If the other servers work and this message stays, %s might be the reason. To go back to %s: sudo openfsdctl rollback'
    T_update_waits_damaged='the program file of openfsd on this server is damaged. To repair it, run the installer again'
    T_update_waits_problem='openfsd %s had a problem on %s: %s. There is no earlier version on this machine to go back to'
    T_update_waits_problem_back='openfsd %s had a problem on %s: %s. It has already run here since the update, so openfsdctl does not go back by itself. To go back to %s: sudo openfsdctl rollback'
    T_update_waits_back_failed='openfsd %s does not work here (%s), and %s could not be put back. The reason is in the log file %s'
    T_update_waits_neither='openfsd %s did not run on %s (%s), and %s did not run either. openfsdctl does not go back by itself any more. To try %s again: sudo openfsdctl rollback'
    T_update_incomplete_never_ran='the files of openfsd %s were only partly installed, and it never ran: going back to %s'
    T_update_incomplete='the files of openfsd %s were only partly installed, and the log does not show whether it ran: going back to %s'
    T_update_held='openfsd %s was not installed. This server still has %s'
    T_update_goes_forth='openfsd %s does not work here either (%s): putting %s back'
    T_update_db_restores='openfsd %s cannot read the database that the newer version changed: restoring the backup from before the update'
    T_update_db_restored='the backup %s is restored. The database with all changes since the update is kept in %s'
    T_update_db_live='the newest database is in use again, with every change'
    T_update_db_kept='the database that was in use until now is kept in %s'
    T_update_db_lost='the newest database could not be put back: it is in %s'
    T_update_back_tells='If openfsd %s cannot read the database any more, the backup from before the update (%s) is restored. Accounts, passwords and settings that changed since then are not in it; the database with these changes is kept in a file.'
    T_update_no_earlier='there is no earlier version on this machine to go back to'
    T_update_back_level='not going back: the core servers work at compatibility level %s now, and openfsd %s supports at most level %s. Update to a newer version that solves the problem instead'
    T_update_back_level_unknown='not going back: the core servers work at compatibility level %s now, and the earlier version of openfsd supports at most level %s. Update to a newer version that solves the problem instead'
    T_update_back_room='not going back: the disk has no room to keep openfsd %s, which works now. Free some disk space first'
    T_update_back_no_copy='the disk has no room to keep openfsd %s: going back without keeping it'
    T_update_back_not_placed='the program of openfsd %s could not be put in place (is the disk full?)'
    T_update_back_not_placed_unknown='the program of the earlier version of openfsd could not be put in place (is the disk full?)'
    T_update_back_neither='openfsd %s does not work here either: %s. To see what is wrong: sudo openfsdctl status'
    T_update_back_undone='openfsd %s does not work here (%s). openfsd %s runs again'
    T_update_back_lost='openfsd %s does not work here (%s), and openfsd %s does not work any more (%s). To see what is wrong: sudo openfsdctl status'
    T_update_back_same='neither openfsd %s nor %s works here, so the version is not the reason: %s. openfsd %s is installed again, with all its data. To see what is wrong: sudo openfsdctl status'
    T_update_back_both='neither openfsd %s (%s) nor %s (%s) works here. openfsd %s is installed again, with all its data. To see what is wrong: sudo openfsdctl status'
    T_update_back_settled='an interrupted update was finished first, so openfsd %s is installed now. If you still want to go back, do this again'
    T_update_back_changed='nothing was done, because the installed version changed while the question was open. It is %s now. If you still want to go back, do this again'
    T_update_bad_argument='"%s" is not an option of this command'
    T_update_bad_argument_version='a version is given with --version: sudo openfsdctl update --version %s'
    T_update_none_here='openfsd is not installed on this machine'
    T_update_no_file='there is no file "%s"'
    T_update_no_version='there is no openfsd %s for this kind of machine (%s). All versions are at %s'
    T_update_too_old='openfsd %s cannot replace %s. Update to %s or a newer version first: sudo openfsdctl update'
    T_update_older='openfsd %s is older than %s, which is installed here, and might not be able to read its database. To go back to the version from before the last update: sudo openfsdctl rollback. To install %s all the same: sudo openfsdctl update --version %s --force'
    T_update_ask='Update openfsd from %s to %s?'
    T_update_ask_bundle='Install openfsd from %s in place of %s?'
    T_update_ask_back='Go back from openfsd %s to %s?'
    T_update_ask_forth='This server went back from openfsd %s. Install it again?'
    T_update_ask_restarts='The server restarts. The people online are connected again within seconds.'
    T_update_runs_now='openfsd %s runs now'
    T_update_not_again='openfsdctl does not offer or install openfsd %s by itself any more. To install it again: sudo openfsdctl update --version %s'
    T_update_is_out='openfsd %s is out'
    T_update_check_new='openfsd %s is out. This server has %s. To update: sudo openfsdctl update'
    T_update_takes_channel='stable, beta or dev'
    T_update_takes_window='two hours of the day, such as 02-05, or any'
    T_update_takes_soak='a number of hours from 0 to 720'
    T_update_takes_stagger='a number of minutes from 0 to 720'
    T_update_note_channel='The channel of automatic updates has to be stable, beta or dev. It is set to "%s", so %s is used'
    T_update_note_window='The update window of automatic updates has to be two hours of the day, such as 02-05, or any. It is set to "%s", so %s is used'
    T_update_note_soak='The waiting time of automatic updates has to be 0 to 720 hours. It is set to "%s", so %s is used'
    T_update_note_stagger='The time between servers of automatic updates has to be 0 to 720 minutes. It is set to "%s", so %s is used'
    T_update_auto='auto-update: %s'
    T_update_auto_off='auto-update: %s; automatic updates are turned off'
    T_update_auto_installs='auto-update: installing %s'
    T_update_auto_updated='auto-update: updated to %s'
    T_update_held_source='openfsd %s was built from source, so it is not updated by itself. The newest release is %s'
    T_update_held_window='openfsd %s is out. It will be installed in the update window, %s h'
    T_update_held_turn='openfsd %s is out. The servers of the network are updated one after the other: the turn of this one is after %s'
    T_update_held_problem='openfsd %s is out. It is not installed while this server has a problem: %s'
    T_update_held_cluster='openfsd %s is out. It is not installed until all core servers have the same data (%s)'
    T_update_held_failed='openfsd %s is out, but could not be installed: %s. openfsdctl tries again in an hour'
    T_api_wrong_password='The CID or the password is wrong.'
    T_api_signed_out='You are not signed in any more, so nothing was changed.'
    T_api_forbidden='This account may not do that.'
    T_api_forbidden_cid='This account may not do that: you are signed in as CID %s.'
    T_api_forbidden_rating='This account may not do that: you are signed in as CID %s (%s).'
    T_api_suspended='This account is suspended or inactive, so it cannot sign in.'
    T_api_rating_too_high='Nobody can give a higher rating than their own.'
    T_api_same_rating='This person'\''s rating is not lower than yours, so only an administrator can do that.'
    T_api_delete_self='You are signed in with this account, so you cannot delete it.'
    T_api_too_long='The text is too long.'
    T_api_bad_value='The server does not accept one of these values. It might be too long.'
    T_api_bad_character='This value has a character that is not allowed here, such as '\'':'\''.'
    T_api_not_online='This person is not online any more.'
    T_api_gone='It does not exist any more.'
    T_api_too_many='Too many tries. Wait 1 minute, then try again.'
    T_api_busy='The server is busy, or its database does not answer. Try again in a moment.'
    T_api_other='The server says: %s.'
    T_api_other_code='The server answered with error %s. The reason might be in its log.'
    T_api_no_answer='The server did not answer. If you changed something, check whether it was saved.'
    T_api_expired='Sign in again: the sign-in expired, the password was changed, or everyone was signed out.'
    T_fleet_list_empty='the new list of servers was empty, so the old one was kept'
    T_fleet_list_unwritten='the list of servers could not be written, so the old one was kept (is the disk full?)'
    T_fleet_list_newer_there='the list of servers on %s is newer than the one on this machine, so it was not replaced. To get the newest list: openfsdctl fleet sync'
    T_fleet_list_not_sent_one='no answer from %s, which still has the old list of servers. When it is back, run: openfsdctl fleet sync'
    T_fleet_list_not_sent_other='no answer from %s, which still have the old list of servers. When they are back, run: openfsdctl fleet sync'
    T_fleet_list_taken='this machine now has the newer list of servers from %s'
    T_fleet_list_clash='%s and %s have different lists of servers, because the list was changed in two places at the same time. To see the differences and choose one: openfsdctl fleet sync'
    T_fleet_list_clash_here='this machine and %s have different lists of servers, because the list was changed in two places at the same time. To see the differences and choose one: openfsdctl fleet sync'
    T_fleet_list_unread='the list of servers on %s could not be read'
    T_fleet_differs_only='%s is only in the list of %s'
    T_fleet_differs_ssh='%s: SSH address %s in the list of %s, %s in that of %s'
    T_fleet_differs_role='%s: role %s in the list of %s, %s in that of %s'
    T_fleet_differs_host='%s: public address %s in the list of %s, %s in that of %s'
    T_fleet_differs_number='%s: edge number %s in the list of %s, %s in that of %s'
    T_fleet_differs_region='%s: region %s in the list of %s, %s in that of %s'
    T_fleet_differs_member='%s: core server number %s in the list of %s, %s in that of %s'
    T_fleet_differs_kind='%s: kind of core server %s in the list of %s, %s in that of %s'
    T_fleet_differs_cluster='%s: address for the core servers %s in the list of %s, %s in that of %s'
    T_fleet_differs_here_only='%s is only in the list of this machine'
    T_fleet_differs_here_ssh='%s: SSH address %s in the list of this machine, %s in that of %s'
    T_fleet_differs_here_role='%s: role %s in the list of this machine, %s in that of %s'
    T_fleet_differs_here_host='%s: public address %s in the list of this machine, %s in that of %s'
    T_fleet_differs_here_number='%s: edge number %s in the list of this machine, %s in that of %s'
    T_fleet_differs_here_region='%s: region %s in the list of this machine, %s in that of %s'
    T_fleet_differs_here_member='%s: core server number %s in the list of this machine, %s in that of %s'
    T_fleet_differs_here_kind='%s: kind of core server %s in the list of this machine, %s in that of %s'
    T_fleet_differs_here_cluster='%s: address for the core servers %s in the list of this machine, %s in that of %s'
    T_fleet_ssh_changed='another machine at its address?'
    T_fleet_ssh_changed_why='The machine at %s has a different SSH host key than before. Either it was installed again, or another machine answers at this address.'
    T_fleet_ssh_changed_fix='If you installed it again, remove the old key with this command, then try again:'
    T_fleet_ssh_key='SSH key not accepted'
    T_fleet_ssh_key_why='%s does not accept the SSH key of this machine for the user %s.'
    T_fleet_ssh_sudo='sudo asks for a password'
    T_fleet_ssh_sudo_why='The SSH login on %s works, but sudo asks %s for a password there, and openfsdctl cannot type one.'
    T_fleet_ssh_sudo_fix='Use the SSH address %s instead, or allow sudo without a password with this command there:'
    T_fleet_ssh_no_sudo='sudo is missing there'
    T_fleet_ssh_no_sudo_why='%s is not root on %s, and sudo is not installed there. Use the SSH address %s instead.'
    T_fleet_ssh_no_bash='bash is missing there'
    T_fleet_ssh_no_bash_why='%s has no bash, which openfsdctl needs there.'
    T_fleet_ssh_name='address not found'
    T_fleet_ssh_name_why='The name %s could not be found. Check the spelling.'
    T_fleet_ssh_refused='SSH is refused'
    T_fleet_ssh_refused_why='%s refuses the SSH connection. Check that sshd runs there. If it uses another port than 22, write the address as USER@HOST:PORT.'
    T_fleet_ssh_away='no answer'
    T_fleet_ssh_no_route_why='This machine finds no route to %s. Check that it is switched on and that the address is right.'
    T_fleet_ssh_away_why='%s does not answer over SSH. Check that it is switched on and that no firewall blocks SSH.'
    T_fleet_ssh_no_ctl='openfsdctl is missing there'
    T_fleet_ssh_no_ctl_why='openfsdctl is not installed on %s any more.'
    T_fleet_ssh_noise='its shell prints text'
    T_fleet_ssh_noise_why='The SSH login on %s works, but the shell there prints text of its own first: "%s". That text would get into every answer and every file, so nothing was changed there.'
    T_fleet_ssh_noise_fix='In ~/.bashrc there (or /etc/bash.bashrc), add this line above the lines that print the text:'
    T_fleet_ssh_key_make='This machine has no SSH key yet. Create one with this command, then try again:'
    T_fleet_ssh_key_copy='Copy the key there. This asks once for the password of that machine:'
    T_fleet_ssh_key_add='Or add this line to %s there:'
    T_fleet_address_unwritten='the SSH address of %s could not be saved (is the disk full?)'
    T_fleet_no_address='the list of servers has no SSH address for %s'
    T_fleet_copy_damaged='the copy of %s on %s is damaged: try again'
    T_fleet_ctl_newer='openfsdctl on %s is newer than the one on this machine (interface %s, here %s): update openfsdctl on this machine first'
    T_fleet_bundle_bad_option='"%s" is not an option of this command'
    T_fleet_bundle_one_file='this command takes only one FILE'
    T_fleet_bundle_no_folder='there is no directory "%s"'
    T_fleet_bundle_is_folder='"%s" is a directory: give the name of a file'
    T_fleet_bundle_unwritten='%s could not be written (is the disk full?)'
    T_fleet_bundle_made='to install it on another machine, copy the file there and run: %s'
    T_fleet_bundle_none='openfsd %s for %s was not found: it cannot be downloaded, and no server of that kind in the network has it'
    T_fleet_asking='Asking the servers how they are%s'
    T_fleet_asking_hint='waiting for %s'
    T_fleet_no_script='openfsdctl cannot find its own file'
    T_fleet_no_tmp='no file could be created in /tmp (is the disk full?)'
    T_fleet_name_takes='a short name of letters, digits, dots and dashes'
    T_fleet_name_takes_length='at most 40 characters'
    T_fleet_vet_name='"%s" cannot be the name of a server. A name has letters, digits, dots and dashes, and it begins with a letter or a digit.'
    T_fleet_vet_name_length='The name "%s" is too long. A name has at most 40 characters.'
    T_fleet_vet_system='That machine (%s) has no systemd, which openfsd needs to start. Use a Linux with systemd, such as Debian, Ubuntu or Fedora.'
    T_fleet_vet_system_unknown='That machine has no systemd, which openfsd needs to start. Use a Linux with systemd, such as Debian, Ubuntu or Fedora.'
    T_fleet_vet_self='That address is this server itself. Give the address of another machine.'
    T_fleet_vet_member='That machine is in the network already, as %s. To change its address, name or region: openfsdctl fleet edit %s. To give it another role, remove it first: openfsdctl fleet remove %s'
    T_fleet_vet_name_taken='There is a server called %s in the network already (%s). Give this one another name.'
    T_fleet_vet_newer='openfsd %s is installed there, which is newer than %s in this network. Update the network first (openfsdctl fleet update), or remove openfsd from that machine (there: sudo openfsdctl uninstall).'
    T_fleet_vet_unfinished='openfsd runs there already as a core server of this network, but adding it did not finish the last time. It is removed first, then added again.'
    T_fleet_vet_runs_group='openfsd runs there already, as a core server of the group "%s".'
    T_fleet_vet_runs_group_clients_one='openfsd runs there already, as a core server of the group "%s" with %s person online.'
    T_fleet_vet_runs_group_clients_other='openfsd runs there already, as a core server of the group "%s" with %s people online.'
    T_fleet_vet_runs_edge='openfsd runs there already, as an edge server of a network.'
    T_fleet_vet_runs_edge_clients_one='openfsd runs there already, as an edge server of a network with %s person online.'
    T_fleet_vet_runs_edge_clients_other='openfsd runs there already, as an edge server of a network with %s people online.'
    T_fleet_vet_runs_relay='openfsd runs there already, as a relay of a network.'
    T_fleet_vet_runs_relay_clients_one='openfsd runs there already, as a relay of a network with %s person online.'
    T_fleet_vet_runs_relay_clients_other='openfsd runs there already, as a relay of a network with %s people online.'
    T_fleet_vet_runs_own='openfsd runs there already, as a server of its own.'
    T_fleet_vet_runs_own_clients_one='openfsd runs there already, as a server of its own with %s person online.'
    T_fleet_vet_runs_own_clients_other='openfsd runs there already, as a server of its own with %s people online.'
    T_fleet_vet_stopped='openfsd is installed there already, but it is stopped. It has accounts of its own.'
    T_fleet_vet_takes='As part of this network, that machine uses the accounts of this network. Its own accounts and settings are not used any more, but their files stay there.'
    T_fleet_vet_takes_clients='As part of this network, that machine uses the accounts of this network, and the people online there are disconnected. Its own accounts and settings are not used any more, but their files stay there.'
    T_fleet_settings_unread='the settings of %s could not be read'
    T_fleet_core_unread='the settings of the core servers could not be read'
    T_fleet_mend_keys='%s: accepts every edge server and relay in the list now, and none that was removed'
    T_fleet_mend_core='%s: knows the addresses of all core servers now'
    T_fleet_mend_members='%s: knows all core servers now'
    T_fleet_sync_title='Sync the servers'
    T_fleet_sync_intro='Every server gets the same list of servers, and the changes it missed while it was off. A server that needs new keys or addresses restarts; the people on it are connected again within seconds.'
    T_fleet_sync_stopped='Not every server has the newest list and settings yet. Solve the problem above, then run again: openfsdctl fleet sync'
    T_fleet_sync_unwell='%s is not healthy: %s'
    T_fleet_sync_but='All servers that answer have the same list now, but: %s'
    T_fleet_sync_done='All servers have the same list and know each other.'
    T_fleet_sync_left_one='Done, but %s did not answer. When it is back, sync again: openfsdctl fleet sync'
    T_fleet_sync_left_other='Done, but %s did not answer. When they are back, sync again: openfsdctl fleet sync'
    T_fleet_self_listed='this server is in the list of servers now, as %s with the SSH address %s. The other servers and your own computer log in there. To change it: openfsdctl fleet edit %s --ssh USER@HOST'
    T_fleet_step_copy_list='Copy the list of servers to every server'
    T_fleet_step_number='Give %s another edge number (%s has %s too)'
    T_fleet_step_ghost='Remove core server %s (%s), not in the list'
    T_fleet_step_mend='Bring the settings of %s up to date'
    T_fleet_step_connect='Connect to %s'
    T_fleet_step_connect_two='Connect to %s and %s'
    T_fleet_step_ghost_look='Check whether it is a core server already'
    T_fleet_step_install='Install openfsd on %s'
    T_fleet_step_install_version='Install openfsd %s on %s'
    T_fleet_step_keys='Read its key'
    T_fleet_step_cluster_key='Read its key for the other core servers'
    T_fleet_step_member_keys='Read the keys of the three core servers'
    T_fleet_step_accept='Let the core servers accept %s (they restart)'
    T_fleet_step_start_edge='Start %s as edge server %s'
    T_fleet_step_start_relay='Start %s as relay %s'
    T_fleet_step_start_voter='Start %s as core server %s'
    T_fleet_step_start_witness='Start %s as core server %s (witness)'
    T_fleet_step_start_spare='Start %s as core server %s (spare)'
    T_fleet_step_firewall='Open the ports in its firewall'
    T_fleet_step_list='Add %s to the list of servers'
    T_fleet_step_member_ports='Open the ports between the core servers'
    T_fleet_step_claim='Reserve the number %s for it'
    T_fleet_step_join='Let the others accept core server %s'
    T_fleet_step_tell_new='Tell the edge servers about the new core server'
    T_fleet_step_tell_new_restart='Tell the edge servers about it (each restarts once)'
    T_fleet_step_tell_every='Tell the edge servers about every core server'
    T_fleet_step_tell_every_restart='Tell the edge servers about them (each restarts once)'
    T_fleet_step_tell_left='Tell the edge servers which core servers are left'
    T_fleet_step_tell_left_restart='Tell the edge servers about this (each restarts once)'
    T_fleet_step_tell_address='Tell the edge servers its new address (they restart)'
    T_fleet_step_giveup='Undo the last try, which was interrupted'
    T_fleet_step_backup='Back up this server'\''s database'
    T_fleet_step_seed='Prepare the core servers with this server'\''s data'
    T_fleet_step_first='Restart this server as core server 1'
    T_fleet_step_second='Start %s as core server 2'
    T_fleet_step_group_wait='Wait until all three servers work together'
    T_fleet_step_client_ports='Open the ports that people connect to'
    T_fleet_step_list_group='Add the core servers to the list of servers'
    T_fleet_step_back='Let this server run alone again'
    T_fleet_step_release='Put %s back as it was before'
    T_fleet_step_forget='Delete the notes about the setup'
    T_fleet_step_group_on='Start openfsd on %s and %s, also at boot'
    T_fleet_step_member_out='Remove %s from the core servers'
    T_fleet_step_stop='Stop openfsd on %s'
    T_fleet_step_key='Remove its key from the core servers'
    T_fleet_step_key_restart='Remove its key from the core servers (they restart)'
    T_fleet_step_unlist='Remove %s from the list of servers'
    T_fleet_step_edit_login='Log in at %s'
    T_fleet_step_edit_ssh='Save its SSH address'
    T_fleet_step_edit_region='Change its region (it restarts)'
    T_fleet_step_edit_region_list='Save its region in the list'
    T_fleet_step_edit_host='Change its public address (it restarts)'
    T_fleet_step_edit_host_list='Save its public address in the list'
    T_fleet_step_edit_name='Save the name %s on the server'
    T_fleet_step_edit_name_list='Save the name %s in the list'
    T_fleet_version_unknown='no server of the network says which version it runs'
    T_fleet_aside_failed='openfsdctl could not save what is on %s now (is the disk full?), so nothing was changed there'
    T_fleet_release_stopped='openfsd is stopped on %s.'
    T_fleet_release_as_before='%s is as it was before: openfsd is stopped there and has its old settings.'
    T_fleet_release_not_stopped='%s has its old settings again, but openfsd could not be stopped there. To see its state, run there: sudo openfsdctl status'
    T_fleet_release_runs='The server that ran on %s before runs again with its old settings and data.'
    T_fleet_release_not_running='%s has its old settings and data again, but openfsd does not run there as before. To see why, run there: sudo openfsdctl status'
    T_fleet_release_failed='%s could not be put back as it was before. Its old settings are kept in %s there.'
    T_fleet_release_already='%s was put back as it was before already.'
    T_fleet_add_ask_one='The core server %s is not healthy now. The core servers have to restart to accept the new server. For those seconds nobody can sign in; the people online are connected again after that.'
    T_fleet_add_ask_other='The core servers %s are not healthy now. The core servers have to restart to accept the new server. For those seconds nobody can sign in; the people online are connected again after that.'
    T_fleet_left_key='When it is back, '\''openfsdctl fleet sync'\'' gives it the key of the new server'
    T_fleet_left_old_key='It still accepts the removed server; when it is back, '\''openfsdctl fleet sync'\'' changes this'
    T_fleet_left_links='When it is back, '\''openfsdctl fleet sync'\'' gives it the addresses of the core servers'
    T_fleet_left_member='When it is back, '\''openfsdctl fleet sync'\'' tells it about the new core server'
    T_fleet_left_peers='When it is back, '\''openfsdctl fleet sync'\'' tells it which core servers are left'
    T_fleet_left_running='openfsd was not stopped there'
    T_fleet_left_running_folder='openfsd was not stopped there. Its settings and data from before are in %s there'
    T_fleet_key_accepts='%s: adding the key of the new server'
    T_fleet_core_away='no core server answers'
    T_fleet_edge_links='%s: updating the addresses of the core servers'
    T_fleet_secret_not_copied='%s is not copied: it is a secret, and the older openfsdctl there would show it to everybody on that machine'
    T_fleet_secret_refused='%s is a secret, and the older openfsdctl on %s would show it to everybody on that machine. Update %s first: openfsdctl fleet update'
    T_fleet_no_start='openfsd does not start on %s: %s'
    T_fleet_not_healthy='%s is not healthy: %s'
    T_fleet_no_link='the join link of the core servers is not known, and the new server needs it to reach them'
    T_fleet_edge_waits='waiting until the core servers accept it'
    T_fleet_edge_outside='%s runs, but it has not joined the network after %s s (%s). It has to reach the core servers at %s over UDP.'
    T_fleet_edge_port='Open UDP port %s on %s, in the firewall of the machine and in that of its hosting provider. If %s cannot reach that address at all, give the core server another one: openfsdctl fleet edit %s --host ADDRESS'
    T_fleet_edges_restart='The edge servers and relays restart too, one at a time, to learn which core servers there are. The people on them are connected again within seconds.'
    T_fleet_add_title='Add %s'
    T_fleet_add_intro_edge='%s becomes an edge server: people connect to it, and the core servers keep the accounts. Each core server restarts once; the people on it are connected again within seconds.'
    T_fleet_add_intro_relay='%s becomes a relay: it passes data on between edge servers, and nobody connects to it. Each core server restarts once; the people on it are connected again within seconds.'
    T_fleet_add_intro_voter='%s becomes a core server: it has a copy of all accounts and can take the lead when another core server fails.'
    T_fleet_add_intro_witness='%s becomes a witness: a core server without accounts that only votes on which core server leads the others.'
    T_fleet_add_intro_spare='%s becomes a spare: it has a copy of all accounts and takes over for a core server that stays off.'
    T_fleet_add_done='%s is part of the network and healthy.'
    T_fleet_add_unsent_one='The setting %s was not copied to it: it is a secret, and the older openfsdctl there would show it to everybody on that machine. Set it there: sudo openfsdctl set --stdin'
    T_fleet_add_unsent_other='The settings %s were not copied to it: they are secrets, and the older openfsdctl there would show them to everybody on that machine. Set them there: sudo openfsdctl set --stdin'
    T_fleet_add_left_one='%s did not answer and does not know about this yet. When it is back, run: openfsdctl fleet sync'
    T_fleet_add_left_other='%s did not answer and do not know about this yet. When they are back, run: openfsdctl fleet sync'
    T_fleet_add_no_group='this network has only one core server. To add more, first go to three core servers: openfsdctl fleet make-group'
    T_fleet_add_bad_role='there is no role "%s"'
    T_fleet_add_undo_member='%s is part of the network, but not everything is done. To finish the rest: openfsdctl fleet sync'
    T_fleet_add_undo_stays='%s is core server %s now and could not be removed again. It keeps running, because the core servers count its vote. When the other core servers are healthy, add it again: openfsdctl first removes it, then adds it.'
    T_fleet_add_undo_nothing='%s was not added, and nothing was changed.'
    T_fleet_add_undone='%s was not added, and what was done for it is undone. Solve the problem above, then try again.'
    T_fleet_add_undone_key='%s was not added, and what was done for it is undone. The core servers still accept its key until they restart. Solve the problem above, then try again.'
    T_fleet_no_member='no healthy core server answers'
    T_fleet_member_taken='there is a core server %s already: somebody added one at the same time. The core servers were not changed: try again'
    T_fleet_member_unknown='%s does not say which core servers there are. Try again in 1 minute'
    T_fleet_member_unknown_unchanged='%s does not say which core servers there are. Nothing was changed: try again in 1 minute'
    T_fleet_member_waits='waiting until core server %s works with the others'
    T_fleet_member_slow='core server %s did not work with the others within 3 minutes'
    T_fleet_member_at='core server %s at %s'
    T_fleet_member_needed_one='%s cannot be removed now, because the core server %s does not answer. Without %s, too few core servers would be left, and nobody could sign in anywhere. Get %s running again first. If it is gone for good, remove it: openfsdctl fleet remove %s --force'
    T_fleet_member_needed_other='%s cannot be removed now, because the core servers %s do not answer. Without %s, too few core servers would be left, and nobody could sign in anywhere. Get %s running again first. If they are gone for good, remove one of them: openfsdctl fleet remove %s --force'
    T_fleet_member_needed_sync_one='%s cannot be removed now, because the core server %s does not answer. Without %s, too few core servers would be left, and nobody could sign in anywhere. Get %s running again first. If it is gone for good, remove it: openfsdctl fleet sync'
    T_fleet_member_needed_sync_other='%s cannot be removed now, because the core servers %s do not answer. Without %s, too few core servers would be left, and nobody could sign in anywhere. Get %s running again first. If they are gone for good, remove those that are not in the list of servers: openfsdctl fleet sync'
    T_fleet_member_blocked='%s runs, but the other core servers do not reach it at %s. They talk to each other over UDP port %s, in both directions. Open it on each of them, in the firewall of the machine and in that of its hosting provider.'
    T_fleet_member_last='no other core server with the accounts is healthy, so %s cannot be removed now. Nothing was changed'
    T_fleet_member_no_leader='no core server leads the others now: more than half of them have to work together before anything can be changed. Nothing was changed. If too many are gone for good, see docs/runbook.md, "Restore from a backup"'
    T_fleet_nothing_changed='nothing was changed.'
    T_fleet_member_leads='%s leads the core servers: %s takes over first'
    T_fleet_member_not_led='%s could not take over. Nothing was changed'
    T_fleet_member_not_led_yet='%s did not take over, so nothing was stopped. Try again in 1 minute'
    T_fleet_member_gone='%s is not one of the core servers any more'
    T_fleet_member_checks='checking that the core servers work without %s'
    T_fleet_member_still_needed='the core servers do not work without %s yet, so nothing was stopped, and %s keeps running. Check that the others run (openfsdctl fleet status), then try again'
    T_fleet_member_ghost='%s is core server %s already, from a try that did not finish: removing it first'
    T_fleet_group_title='Use three core servers'
    T_fleet_group_intro='This server becomes core server 1 of the group "%s" and restarts once; the people on it are connected again within seconds. If something goes wrong, it runs alone again with all its data, unless the other two already work without it.'
    T_fleet_group_finish_intro='The three core servers work already. The remaining steps are done now.'
    T_fleet_group_done='The network has three core servers now: %s, %s and %s. If one of them fails, the network goes on.'
    T_fleet_group_foreign='This server is number %s of the core servers in the group "%s", which was not set up with openfsdctl. The list of servers does not have this group, so openfsdctl cannot manage it.'
    T_fleet_group_already='This network has several core servers already. To add another one, use "Add a server" (openfsdctl fleet add).'
    T_fleet_group_on_core='Run openfsdctl on %s for this: the accounts are there, and the other core servers get them from it.'
    T_fleet_group_on_core_unnamed='Run openfsdctl on the core server for this: the accounts are there, and the other core servers get them from it.'
    T_fleet_group_not_edge='This server does not keep the accounts. Run openfsdctl on %s for this: the accounts are there.'
    T_fleet_group_not_edge_unnamed='This server does not keep the accounts. Run openfsdctl on the core server for this: the accounts are there.'
    T_fleet_group_slow='the core servers did not work together within 4 minutes: %s'
    T_fleet_group_listed='The three core servers work and are in the list of servers. To finish the rest: openfsdctl fleet sync'
    T_fleet_group_unlisted='The three core servers work, but they are not in the list of servers yet. To finish this: openfsdctl fleet make-group'
    T_fleet_group_not_undone='This server is not back as it was. Solve the problem above, then run: openfsdctl fleet make-group --cancel'
    T_fleet_group_undone='This server is the only core server, as before. Solve the problem above, then try again.'
    T_fleet_group_forgotten='this server has no notes any more about how the three core servers were set up. Go back to one core server, then set them up again'
    T_fleet_group_on_away='%s does not answer. If openfsd does not run there, start it there: sudo systemctl enable --now openfsd'
    T_fleet_cancel_title='Go back to one core server'
    T_fleet_cancel_intro='The accounts stay as they are now. This server restarts; the people on it are connected again within seconds.'
    T_fleet_cancel_accounts='This server runs alone again, with the accounts as they are now.'
    T_fleet_cancel_others='openfsd on %s and %s is stopped, or runs again as it did before. The people online there are disconnected.'
    T_fleet_cancel_left='%s did not answer. If openfsd still runs there, stop it there: sudo openfsdctl stop-disable'
    T_fleet_cancel_stopped='This is not finished. Solve the problem above, then run again: openfsdctl fleet make-group --cancel'
    T_fleet_back_unwell='This server does not run alone again yet: %s. To see what is wrong: sudo openfsdctl status'
    T_fleet_back_unwell_kept='It has the accounts as they were on the three core servers. Its database from before that is %s'
    T_fleet_back_done='This server runs alone again.'
    T_fleet_back_done_all='This server runs alone again, with all its data.'
    T_fleet_back_done_kept='This server runs alone again, with the accounts as they are now. Its database from before there were three core servers is kept as %s'
    T_fleet_back_done_backup='This server runs alone again, with the accounts from before there were three core servers. Later changes to accounts are only in this backup: %s'
    T_fleet_back_done_store='This server runs alone again, with the accounts from before there were three core servers. Later changes to accounts could not be copied: they are only in %s'
    T_fleet_back_postgresql='this server kept its accounts in PostgreSQL before there were three core servers, and later changes cannot be put back there. Nothing was changed. To keep the three core servers, finish the setup: openfsdctl fleet make-group'
    T_fleet_back_no_copy='the accounts could not be copied (is the disk full?), so nothing was changed'
    T_fleet_back_copy_older='the copy of the accounts was made shortly before openfsd was stopped: the last changes might be missing'
    T_fleet_back_not_placed='The accounts could not be put in place on this server, so the three core servers go on. The accounts are also in %s. Solve the problem above, then go on with: openfsdctl fleet make-group. Or go back to one core server: openfsdctl fleet make-group --cancel'
    T_fleet_back_settings='The settings from before there were three core servers could not be put back (is the disk full?)'
    T_fleet_stays='This server stays one of three core servers, because %s and %s might go on without it and have newer accounts: %s.'
    T_fleet_stays_unnamed='This server stays one of three core servers, because the other two might go on without it and have newer accounts: %s.'
    T_fleet_stays_no_logins='Until it reaches one of them, nobody can sign in here.'
    T_fleet_stays_next='Start %s and %s, and check that all three reach each other: over SSH from here, and over UDP port %s in both directions. Then finish the setup: openfsdctl fleet make-group. Or go back to one core server: openfsdctl fleet make-group --cancel. If %s and %s are gone for good, see docs/runbook.md'
    T_fleet_stays_next_unnamed='Start the other two servers, and check that all three reach each other: over SSH from here, and over UDP port %s in both directions. Then finish the setup: openfsdctl fleet make-group. Or go back to one core server: openfsdctl fleet make-group --cancel. If the other two are gone for good, see docs/runbook.md'
    T_fleet_stays_why_forgotten='this server has no notes any more about which servers those are'
    T_fleet_stays_why_silent_here='openfsd does not answer on this server, so nobody knows which accounts it has'
    T_fleet_stays_why_behind='the others have newer accounts than this server'
    T_fleet_stays_why_open='this server has changes that the others have not confirmed yet'
    T_fleet_stays_why_newer='%s has newer accounts than this server'
    T_fleet_stays_why_silent='openfsd does not answer on %s, so nobody knows which accounts it has'
    T_fleet_stays_why_runs='openfsd on %s could not be stopped'
    T_fleet_stays_why_left='%s is not one of these core servers any more, so nobody knows which accounts it had'
    T_fleet_stays_why_away='%s does not answer over SSH'
    T_fleet_remove_only='%s is the only server of this network, so it cannot be removed.'
    T_fleet_remove_core='%s is the only core server: it keeps the accounts, and without it nobody can sign in anywhere. First go to three core servers (openfsdctl fleet make-group), or remove the other servers.'
    T_fleet_remove_no_majority_one='The core server %s does not answer. More than half of the core servers have to work before one can be removed. Get it running again first. If it is gone for good, see docs/runbook.md, "Restore from a backup".'
    T_fleet_remove_no_majority_other='The core servers %s do not answer. More than half of the core servers have to work before one can be removed. Get one of them running again first. If they are gone for good, see docs/runbook.md, "Restore from a backup".'
    T_fleet_remove_no_answer='%s does not answer, so openfsd cannot be stopped there'
    T_fleet_remove_away='%s does not answer, so openfsd cannot be stopped there. It is only removed from the list of servers.'
    T_fleet_remove_away_core='%s does not answer, so openfsd cannot be stopped there. It is only removed from the list of servers, and the other core servers go on without it.'
    T_fleet_remove_away_seen='%s does not answer (the last answer was on %s), so openfsd cannot be stopped there. It is only removed from the list of servers.'
    T_fleet_remove_away_seen_core='%s does not answer (the last answer was on %s), so openfsd cannot be stopped there. It is only removed from the list of servers, and the other core servers go on without it.'
    T_fleet_remove_away_returns='If it comes back, openfsd still runs there. To stop it then, run "sudo openfsdctl stop-disable" on it.'
    T_fleet_remove_key_restart='The core servers restart, one at a time, so that they do not accept its key any more. The people on them are connected again within seconds.'
    T_fleet_remove_key_open='%s still accepts its key until it restarts the next time.'
    T_fleet_remove_stops='openfsd is stopped on %s for good. Its files stay there.'
    T_fleet_remove_last_for_clients='It is the only server that people connect to: the people online are disconnected, and nobody can connect after this.'
    T_fleet_remove_clients_one='%s person is online there and is told to move to another server.'
    T_fleet_remove_clients_other='%s people are online there and are told to move to another server.'
    T_fleet_remove_key_later='The core servers still accept its key until they restart the next time.'
    T_fleet_remove_relay='The edge servers that used it then talk to each other directly.'
    T_fleet_remove_two_left='Two core servers are left. While either of them is off or restarts, nobody can sign in, so add another one soon.'
    T_fleet_remove_one_left='One core server is left. While it is off, nobody can sign in.'
    T_fleet_remove_self='This is the server you are logged in to: after this, manage the network from another one.'
    T_fleet_last_answer='(the last answer was on %s)'
    T_fleet_remove_title='Remove %s'
    T_fleet_remove_done='%s was removed from the network.'
    T_fleet_remove_done_away='It did not answer, so openfsd was not stopped there. If it comes back, stop it there: sudo openfsdctl stop-disable'
    T_fleet_remove_done_key='The core servers still accept its key until they restart. To restart them now: openfsdctl fleet restart %s'
    T_fleet_remove_stopped_nothing='%s is still part of the network and runs as before.'
    T_fleet_remove_stopped_part='%s is only partly removed. Solve the problem above, then remove the rest: openfsdctl fleet remove %s'
    T_fleet_remove_stopped_out='%s is removed from the network, but not every server knows this yet. To tell them: openfsdctl fleet sync'
    T_fleet_state_asking='asking%s'
    T_fleet_state_last_seen='%s, last seen %s'
    T_fleet_state_not_installed='not installed'
    T_fleet_state_healthy='healthy'
    T_fleet_state_not_healthy='not healthy'
    T_fleet_edit_title='Change %s'
    T_fleet_edit_done='%s was changed.'
    T_fleet_edit_nothing='There is nothing to change.'
    T_fleet_edit_stopped='%s was changed only in part. Solve the problem above, then do the same again.'
    T_fleet_edit_not_installed='openfsd is not installed there'
    T_fleet_edit_other_server='The machine at %s is not %s: it has another server key. Nothing was changed.'
    T_roll_left_out='%s does not answer and is left out'
    T_roll_step_core='Check that the core servers can restart one by one'
    T_roll_step_get='Download openfsd %s and check every server'
    T_roll_step_watch='Check that %s stays healthy'
    T_roll_step_update='Update %s to %s'
    T_roll_step_restart='Restart %s'
    T_roll_core_short_one='the core server %s does not answer, so %s cannot restart now: too few core servers would be left, and nobody could sign in. Nothing was changed. Get %s running again first. If it is gone for good, remove it: openfsdctl fleet remove %s --force'
    T_roll_core_short_other='the core servers %s do not answer, so %s cannot restart now: too few core servers would be left, and nobody could sign in. Nothing was changed. Get %s running again first. If they are gone for good, remove one of them: openfsdctl fleet remove %s --force'
    T_roll_stopped_updated='Updated: %s.'
    T_roll_stopped_restarted='Restarted: %s.'
    T_roll_stopped_changed='Changed: %s.'
    T_roll_stopped_untouched='No server was changed.'
    T_roll_stopped_failed='Stopped at: %s. The reason is above.'
    T_roll_stopped_rest='Nothing was done on: %s.'
    T_roll_stopped_left='Left out, no answer: %s.'
    T_roll_stopped_broken='Do not go on with %s, because it does not work there. When a newer version is out: openfsdctl fleet update'
    T_roll_go_on='To go on: %s'
    T_roll_go_on_failed='Solve the problem above, then go on with: %s'
    T_roll_updated_single='openfsd %s runs on %s.'
    T_roll_updated_all_one='openfsd %s runs on all %s servers.'
    T_roll_updated_all_other='openfsd %s runs on all %s servers.'
    T_roll_updated_some_one='openfsd %s runs on %s of %s servers.'
    T_roll_updated_some_other='openfsd %s runs on %s of %s servers.'
    T_roll_restarted_single='Restarted %s.'
    T_roll_restarted_all_one='Restarted all %s servers.'
    T_roll_restarted_all_other='Restarted all %s servers.'
    T_roll_restarted_some_one='Restarted %s of %s servers.'
    T_roll_restarted_some_other='Restarted %s of %s servers.'
    T_roll_changed_single='Changed on %s.'
    T_roll_changed_all_one='Changed on all %s servers.'
    T_roll_changed_all_other='Changed on all %s servers.'
    T_roll_changed_some_one='Changed on %s of %s servers.'
    T_roll_changed_some_other='Changed on %s of %s servers.'
    T_roll_done_left_one='%s did not answer and was left out. When it is back, do this again.'
    T_roll_done_left_other='%s did not answer and were left out. When they are back, do this again.'
    T_roll_update_title='Update the network to %s'
    T_roll_update_intro='One server at a time: each has to be healthy before the next one. The people on it are connected again within seconds, there or on another server. If the new version does not work on a server, that server goes back to the old one, and the update stops.'
    T_roll_update_nothing='Every server runs %s already.'
    T_roll_min_unknown='openfsdctl could not check whether openfsd %s needs another version first (%s): the update goes on'
    T_roll_min_unknown_github='openfsdctl could not check whether openfsd %s needs another version first (GitHub does not answer): the update goes on'
    T_roll_too_old='openfsd %s can only replace %s or a newer version, and there is an older one on %s. Nothing was changed. First run: openfsdctl fleet update %s'
    T_roll_update_unwell='%s was not healthy before the update: updating it all the same'
    T_roll_undone='%s: %s. openfsd %s runs there again'
    T_roll_undone_unwell='%s: %s. openfsd %s is back, but it is not healthy either'
    T_roll_settles='%s is healthy. The next server follows if it still is after %s s'
    T_roll_settle_failed='%s is not healthy any more: %s'
    T_roll_restart_title='Restart the servers'
    T_roll_restart_intro='One server at a time: each has to be healthy before the next one. The people on it are connected again within seconds.'
    T_roll_set_title='Change a setting on the servers'
    T_roll_set_intro='One server at a time: each restarts with the new setting and has to be healthy before the next one. The people on it are connected again within seconds.'
    T_roll_secret_refused='%s is a secret, and the older openfsdctl on %s would show it to everybody on that machine. Nothing was changed. Update %s first: openfsdctl fleet update'
}
# END TEXTS

# OPENFSDCTL_SOURCE_ONLY=1 loads the functions without running anything
# (tests/ctl/check.sh).
if [ -z "${OPENFSDCTL_SOURCE_ONLY:-}" ]; then main "$@"; fi
