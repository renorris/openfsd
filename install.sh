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
    SVC_USER=openfsd
    CLUSTER_PORT=7100

    # said in more than one place
    UPDATE_TELL="The server restarts; everyone online is connected again within seconds. If the new version does not work, the old one comes back by itself."
    APPLIES_LATER="it applies from the next restart: sudo openfsdctl restart"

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
}

die() {
    [ "${UI_ACTIVE:-0}" = 1 ] && [ "$BASHPID" = "$$" ] && ui_stop # a step that fails leaves the screen alone
    printf '%serror:%s %s\n' "${C_ERR:-}" "${C_0:-}" "$*" >&2
    exit 1
}

# Run as root: directly when we are root, else through sudo (asking for the
# password outside the full-screen console when sudo needs it).
as_root() {
    if [ "$(id -u)" = 0 ]; then
        "$@"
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
    if [ "${UI_ACTIVE:-0}" != 1 ]; then sudo -v || die "administrator rights are needed"; fi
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
json_str() {
    if have jq; then
        jq -Rn --arg s "$1" '$s'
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
    s=$(LC_ALL=C tr -dc 'A-Za-z0-9' </dev/urandom 2>/dev/null | head -c 16)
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
    MARGIN=$(((COLS - W) / 2))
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
    local s=${1//$'\e'\[*([0-9;])m/} r c i
    N=${#s}
    r=${s//[[:ascii:]]/}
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
clean_() { # TEXT -> R: tabs as spaces, no control characters except colours
    R=${1//$'\t'/    }
    case $R in *[[:cntrl:]]*) ;; *) return ;; esac
    R=${R//$'\e['*([0-9;?])[A-Za-ln-z]/}
    R=${R//$'\e['*([0-9;])m/$'\x01'}
    R=${R//[$'\x02'-$'\x1f'$'\x7f']/}
    R=${R//$'\x01'/}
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
ui_draw() { # writes the rows that changed since the last frame, in one write
    ui_size
    local -a rows=()
    local left right lw rw i avail=$((ROWS - 7)) out=''
    if [ "$ROWS" -lt 12 ] || [ "$COLS" -lt 40 ]; then
        printf '\e[H\e[2J%s' "Make the window larger: 40x12 or more (now ${COLS}x$ROWS)." >&3
        UI_LAST=()
        return
    fi
    left="${C_ACC}${C_B}${G_DIAMOND} openfsd${C_0}${HDR_CONTEXT:+ ${C_D}${HDR_CONTEXT}${C_0}}" right=${HDR_STATUS:-}
    vlen_ "$right"; rw=$N
    vlen_ "$left"; lw=$N
    ((lw + rw + 1 > W)) && right='' rw=0
    fit_ "$left" $((W - rw)); rows+=("$R$right" "$C_D$UI_HR$C_0")
    fit_ "${UI_TITLE:-}" "$W"; rows+=("$C_B$R$C_0" "")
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
        case $left in *.*) IFS='' read -rsn1 -t "$left" -u 3 k ;; *) IFS='' read -rsn1 -t 0.25 -u 3 k ;; esac
        rc=$?
        [ $rc = 0 ] && break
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
        IFS='' read -rsn1 -t 0.1 -u 3 k && rest=$k
        if [ "$rest" = "[" ] || [ "$rest" = "O" ]; then
            while IFS='' read -rsn1 -t 0.1 -u 3 k; do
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
    "" | $'\n' | $'\r') KEY=enter ;;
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
#   M_TOP=1     the first screen: only "q" leaves it
#   M_CHECKMODE=1 with menu_tick: boxes, switched with space; M_CHECK has the answers
menu_reset() { M_KEYS=() M_LABELS=() M_DESCS=() M_RIGHT=() M_HEADER='' M_CHECKMODE=0 M_CHECK=() M_REFRESH='' M_TICK='' M_INTRO='' M_TOP=0; }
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
}
ui_menu() {
    local title=$1 intro=${2:-} def=${3:-} sel=0 top=0 i n=${#M_KEYS[@]} k find='' avail end line mark right lw was='' moved=1
    local -a il dl
    for ((i = 0; i < n; i++)); do [ "${M_KEYS[i]}" = "$def" ] && sel=$i; done
    while [ "$sel" -lt "$n" ] && [ "${M_KEYS[sel]:0:2}" = -- ]; do sel=$((sel + 1)); done
    ui_flush
    while :; do
        if ! ui_behind; then
            ui_size
            UI_TITLE=$title il=() dl=()
            [ -n "${M_INTRO:-$intro}" ] && { wrap_ "$W" "${M_INTRO:-$intro}"; il=("${WRAP[@]}" ""); }
            [ -n "${M_DESCS[sel]:-}" ] && { wrap_ $((W - 5)) "${M_DESCS[sel]}"; dl=("${WRAP[@]}"); }
            avail=$((ROWS - 8 - ${#il[@]} - ${#dl[@]} - (${#M_HEADER} > 0)))
            if [ $avail -lt 4 ] && [ $avail -lt $n ]; then # a small window: the choices matter more than the words above them
                k=$((${#il[@]} - (n < 4 ? n : 4) + avail))
                if [ $k -ge 2 ]; then il=("${il[@]:0:k-1}" ""); else il=(); fi
                avail=$((ROWS - 8 - ${#il[@]} - ${#dl[@]} - (${#M_HEADER} > 0)))
                [ $avail -lt 1 ] && dl=() avail=$((ROWS - 8 - (${#M_HEADER} > 0)))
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
            if [ $top -gt 0 ] || [ $end -lt $n ]; then UI_BODY+=("     $C_D$((sel + 1))/$n$C_0"); else UI_BODY+=(""); fi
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
    [ -n "$C_0" ] && c_rev=$'\e[7m'
    pos=${#val}
    while :; do
        if ! ui_behind; then
            ui_size
            wrap_ "$W" "$text"
            UI_TITLE=$title UI_BODY=("${WRAP[@]}" "")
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
            if [ -n "$err" ]; then wrap_ $((W - 4)) "$err"; UI_BODY+=("  $C_ERR$G_NO ${WRAP[0]}$C_0"); for line in "${WRAP[@]:1}"; do UI_BODY+=("    $C_ERR$line$C_0"); done; fi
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
    if [ ${#VIEW_LINES[@]} -gt $((ROWS - 7)) ]; then ui_view "$1"; return 0; fi
    ui_flush
    while :; do
        UI_TITLE=$1 UI_BODY=("${VIEW_LINES[@]}") UI_HINT="press any key"
        [ "${4:-}" = keep ] && UI_HINT="$K_EN when you have it  p print to copy"
        ui_draw
        ui_key
        case ${4:-}:$KEY in *:resize) ui_msg "$@"; return 0 ;; keep:enter) return 0 ;; keep:p) ui_print ;; keep:*) ;; *) return 0 ;; esac
    done
}

# ---- text viewer -------------------------------------------------------------
#
#   VIEW_LINES=(...); ui_view "Title" [REFRESH_FN] [SECONDS] [end]
#
# Scrolls; long lines are wrapped, "/" finds and "p" prints it all for copying.
# REFRESH_FN fills VIEW_LINES again ("r", and every SECONDS when given). "end"
# is for logs: it opens at the end and follows it until the user scrolls up.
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
        avail=$((ROWS - 7)) n=${#VR[@]}
        ((follow == 1 || top > n - avail)) && top=$((n - avail))
        ((top < 0)) && top=0
        if ! ui_behind; then
            UI_TITLE=$title UI_BODY=("${VR[@]:top:avail}")
            for i in "${!UI_BODY[@]}"; do
                vlen_ "${UI_BODY[i]}"
                [ "$N" -gt "$W" ] && { fit_ "${UI_BODY[i]}" "$W"; UI_BODY[i]=$R; }
                [ -n "$find" ] && [[ ${UI_BODY[i],,} == *"${find,,}"* ]] && UI_BODY[i]="$C_SEL${UI_BODY[i]//$'\e'\[*([0-9;])m/}$C_0"
            done
            UI_HINT="esc back  p print to copy"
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
        esc | q | left | enter) return 0 ;;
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
steps_reset() { S_LABELS=() S_CMDS=() S_STATE=(); }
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
    [ -n "$2" ] && { wrap_ "$W" "$2"; UI_BODY=("${WRAP[@]}" ""); }
    room=$((ROWS - 9 - ${#UI_BODY[@]}))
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
        (trap '' INT HUP; eval "${S_CMDS[i]}") >>"$RUN_LOG" 2>&1 </dev/null &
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
    eval "${old:-trap - INT HUP TERM}"
    S_NOTE='' S_RUNNING=''
    if [ "$S_STOP" = hup ]; then log "the terminal went away during: $last (it was finished; the steps after it were not started)"; exit 130; fi
    if [ $i -lt ${#S_LABELS[@]} ]; then
        if [ "${S_STATE[i]}" = fail ]; then k="${S_LABELS[i]} failed."; else k="Stopped before: ${S_LABELS[i]}."; fi
        log "$k"
        mapfile -t VIEW_LINES < <(tail -n 200 "$RUN_LOG")
        VIEW_LINES+=("" "Log: $RUN_LOG")
        ui_view "$C_ERR$G_NO $k$C_0" "" "" end
        return 1
    fi
    LOG_KEEP=$keep
    steps_draw "$title" "$intro" -1 0
    return 0
}
steps_run_plain() { # without a screen: one line for each step
    local i rc keep=${LOG_KEEP:-0}
    log_start
    LOG_KEEP=1
    for ((i = 0; i < ${#S_LABELS[@]}; i++)); do
        printf '%s %s%s%s\n' "${C_ACC}${G_ARROW}${C_0}" "$C_B" "${S_LABELS[i]}" "$C_0" >&2
        printf '\n== %s\n' "${S_LABELS[i]}" >>"$RUN_LOG"
        (eval "${S_CMDS[i]}") >>"$RUN_LOG" 2>&1 </dev/null
        rc=$?
        case $rc in 0) S_STATE[i]=ok; continue ;; 3) S_STATE[i]=skip; continue ;; esac
        S_STATE[i]=fail
        log "step failed: ${S_LABELS[i]} (exit $rc)"
        printf '%s %s failed; the end of the log (%s):\n' "${C_ERR}${G_NO}${C_0}" "${S_LABELS[i]}" "$RUN_LOG" >&2
        tail -n 25 "$RUN_LOG" | sed 's/^/    /' >&2
        return 1
    done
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

# Build a bundle from source: a local tree (--source DIR) or a ref of the
# repository. Prints the bundle path.
src_bundle() {
    local src=$1 out=$2 tmp jobs ver
    tmp=$(mktemp -d)
    if [ -d "$src" ]; then
        log "building from $src"
        (cd "$src" && tar -cf - --exclude=./build --exclude=./.git .) | (cd "$tmp" && tar -xf -) || return 1
        ver=$(cd "$src" && git describe --tags --always --dirty 2>/dev/null || echo source)
    else
        log "downloading the source of $REPO@$src"
        fetch "https://codeload.github.com/$REPO/tar.gz/$src" "$tmp/src.tgz" || return 1
        tar -xzf "$tmp/src.tgz" -C "$tmp" --strip-components=1 || return 1
        ver="source-$src"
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
    d=$(mktemp -d /tmp/openfsd-bundle.XXXXXX)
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
        "ExecStart=$CTL auto-update" "Nice=10" |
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
        if [ "$prev" != "$v" ]; then
            root_fn put_file "$BIN" "$SHARE/openfsd.prev" || return 1
            printf '%s\n' "$prev" | as_root tee "$SHARE/openfsd.prev.version" >/dev/null
        fi
    fi
    as_root install -m 0755 "$d/openfsd" "$BIN.new" && as_root mv -f "$BIN.new" "$BIN" || return 1
    ctl_install_file "$d/install.sh" || return 1
    [ -f "$d/legacy-export.sh" ] && as_root install -m 0755 "$d/legacy-export.sh" "$SHARE/legacy-export.sh"
    [ -f "$d/release.json" ] && as_root install -m 0644 "$d/release.json" "$SHARE/release.json"
    printf '%s\n' "$v" | as_root tee "$SHARE/VERSION" >/dev/null
    env_file_init
    if [ "$HAS_SYSTEMD" = 1 ]; then
        write_units "$d/openfsd.service" || return 1
    fi
    rm -rf "$(dirname "$d")"
    log "installed openfsd $v"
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
    [ -z "$f" ] || as_root tail -n "$1" "$f" 2>/dev/null
    [ "$HAS_SYSTEMD" != 1 ] || as_root journalctl -u openfsd --no-pager -o cat -n "$1" 2>/dev/null
}
# srv_why: why the server does not start, in one line: the last error of its last try, and who has the port it wants.
srv_why() {
    local e port proto who listen='cannot listen on [^ ]*:([0-9]+)'
    # an error from before a start that worked has nothing to do with it
    e=$(srv_log 120 | awk '/ starting$/{if(ok)p="";else if(e!="")p=e; e="";ok=0} /^Started /{ok=1} / ERROR /{sub(/^[^ ]* +ERROR +/,"");e=$0} END{if(e=="" && !ok)e=p; print e}')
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
        if ocluster status >/dev/null 2>&1; then return 0; fi
        HEALTH="the cluster does not answer"
        return 1
    fi
    local j
    if j=$(env_get OPENFSD_HTTP_ADDR) && [ -z "$j" ]; then
        HEALTH="its website is turned off (OPENFSD_HTTP_ADDR is empty), so openfsdctl cannot see whether it is well. To turn it on for this machine only: sudo openfsdctl set http_addr=127.0.0.1:8000"
        return 1
    fi
    j=$(readyz) || { HEALTH="no answer on $(http_base 2>/dev/null)/readyz"; return 1; }
    if [ "$(printf '%s' "$j" | jq -r '.ready' 2>/dev/null)" = true ]; then
        local r
        r=$(node_role)
        if [ "$r" = edge ] || [ "$r" = relay ]; then
            if [ "$(printf '%s' "$j" | jq -r '.roles.registered // true')" != true ]; then
                HEALTH="not registered with the core yet"
                return 1
            fi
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

wait_healthy() { # [SECONDS]
    local deadline=$(($(now) + ${1:-90})) i=0
    while [ "$(now)" -lt "$deadline" ]; do
        health && return 0
        i=$((i + 1))
        [ $i != 5 ] || log "waiting for openfsd, up to $(span "${1:-90}"): $HEALTH"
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
# healthy, and puts the copy back (and restarts again) when it is not.
cfg_begin() {
    as_root install -d -m 0750 "$ETC/history"
    CFG_SNAP="$ETC/history/openfsd.env.$(date +%Y%m%d-%H%M%S).$$"
    if ! as_root test -f "$ENVF"; then
        as_root touch "$CFG_SNAP"
    elif ! root_fn put_file "$ENVF" "$CFG_SNAP"; then
        CFG_SNAP='' # half a copy is nothing to go back to
    fi
    # keep the newest 30
    as_root sh -c "ls -1t '$ETC/history'/openfsd.env.* 2>/dev/null | tail -n +31 | xargs -r rm -f"
}
cfg_set() { KV_MODE=0640 as_root_kv set "$ENVF" "$1" "$2"; }
cfg_unset() { KV_MODE=0640 as_root_kv unset "$ENVF" "$1"; }
as_root_kv() { # set|unset FILE KEY [VALUE]: kv_* as root
    local q rc
    if [ "$(id -u)" = 0 ]; then
        if [ "$1" = set ]; then kv_set "$2" "$3" "$4"; else kv_unset "$2" "$3"; fi
        rc=$?
        [ "$2" = "$ENVF" ] && chgrp "$SVC_USER" "$ENVF" 2>/dev/null
        return $rc
    fi
    q=$(printf '%q ' "$@")
    as_root bash -c "$(declare -f kv_set kv_unset kv_quote kv_done); KV_MODE=${KV_MODE:-0640}; set -- $q; if [ \"\$1\" = set ]; then kv_set \"\$2\" \"\$3\" \"\$4\"; else kv_unset \"\$2\" \"\$3\"; fi"
}
cfg_commit() {
    svc restart 2>/dev/null || true # wait_healthy says what is wrong, in the server's words
    if wait_healthy "${CFG_WAIT:-120}"; then
        log "configuration applied"
        return 0
    fi
    log "the server is not healthy with the new settings ($HEALTH): putting the old ones back"
    CFG_WHY=$HEALTH
    if [ -n "${CFG_SNAP:-}" ] && as_root test -f "$CFG_SNAP"; then
        root_fn put_file "$CFG_SNAP" "$ENVF"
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
cmd_facts() {
    local j v active since
    printf 'ctl_proto=%s\nctl_version=%s\n' "$CTL_PROTO" "$CTL_VERSION"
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
    in_cluster && printf 'cluster_key=%s\n' "$(cluster_pubkey 2>/dev/null)"
    printf 'disk_free_mb=%s\n' "$(df -Pm "$DATA" 2>/dev/null | awk 'NR==2{print $4}')"
    printf 'mem_free_mb=%s\n' "$(awk '/MemAvailable/{print int($2/1024)}' /proc/meminfo 2>/dev/null)"
    printf 'load=%s\n' "$(cut -d' ' -f1-3 /proc/loadavg 2>/dev/null)"
    printf 'clock_synced=%s\n' "$(timedatectl show -p NTPSynchronized --value 2>/dev/null)"
    printf 'auto_update=%s\nchannel=%s\n' "$(conf_or AUTO_UPDATE on)" "$(conf_or CHANNEL stable)"
    printf 'last_check=%s\nlast_update=%s\nupdate_status=%s\n' "$(conf_or LAST_CHECK "")" \
        "$(conf_or LAST_UPDATE "")" "$(conf_or UPDATE_STATUS "")"
    printf 'update_available=%s\nupdate_kind=%s\nupdate_undone=%s\n' "$(cat "$(notice_file)" 2>/dev/null)" "$(conf_or UPDATE_KIND "")" "$(upd_undone)"
    printf 'fleet_serial=%s\n' "$(fleet_serial)"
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
fw_open() {
    local pp=$1 from=${2:-} port=${1%/*} proto=${1#*/}
    case $(fw_kind) in
    ufw)
        if [ -n "$from" ]; then
            as_root ufw allow proto "$proto" from "$from" to any port "$port" comment openfsd >/dev/null
        else
            as_root ufw allow "$pp" comment openfsd >/dev/null
        fi
        ;;
    firewalld)
        if [ -n "$from" ]; then
            as_root firewall-cmd -q --permanent --add-rich-rule="rule family=ipv4 source address=$from port port=$port protocol=$proto accept"
        else
            as_root firewall-cmd -q --permanent --add-port="$pp"
        fi
        as_root firewall-cmd -q --reload
        ;;
    *) return 0 ;;
    esac
    log "firewall: opened $pp${from:+ from $from}"
}
fw_close() {
    local pp=$1 port=${1%/*} proto=${1#*/}
    case $(fw_kind) in
    ufw) as_root ufw delete allow "$pp" >/dev/null 2>&1 || true ;;
    firewalld) as_root firewall-cmd -q --permanent --remove-port="$port/$proto" 2>/dev/null; as_root firewall-cmd -q --reload ;;
    esac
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
caddy_setup() { # DOMAIN
    local domain=$1 port cf=/etc/caddy/Caddyfile site=/etc/caddy/openfsd.caddy
    port=$(http_addr)
    port=${port##*:}
    caddy_install || return 1
    as_root install -d -m 0755 /etc/caddy
    printf '%s\n' "# openfsd web interface (written by openfsdctl)" "$domain {" \
        "    encode gzip" "    reverse_proxy 127.0.0.1:$port" "}" | as_root tee "$site" >/dev/null
    if [ ! -f "$cf" ] || { grep -q '^:80 {' "$cf" && grep -q 'root \* /usr/share/caddy' "$cf"; }; then
        # the package's example site: replace it
        [ -f "$cf" ] && as_root cp -p "$cf" "$cf.openfsdctl-orig"
        printf '%s\n' "import $site" | as_root tee "$cf" >/dev/null
    elif ! grep -qF "import $site" "$cf"; then
        as_root cp -p "$cf" "$cf.openfsdctl-orig"
        printf '\n%s\n' "import $site" | as_root tee -a "$cf" >/dev/null
    fi
    as_root caddy validate --config "$cf" --adapter caddyfile >/dev/null 2>&1 || { log "caddy rejects $cf"; return 1; }
    as_root systemctl enable caddy >/dev/null 2>&1
    as_root systemctl reload-or-restart caddy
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
    { [ -e "$BIN" ] && ! bin_is_ours "$BIN"; } && return 0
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
        if ! grep -q '^PGPASSWORD=' < <(dsn_pg_env "$1"); then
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
    local a
    echo "udp 6810"
    printf 'tcp %s\n' "${W_WEB##*:}"
    [ "$W_LEGACY" = 1 ] && for a in ${W_FSD//,/ }; do printf 'tcp %s\n' "${a##*:}"; done
    [ "$W_HTTPS" = caddy ] && printf 'tcp 80\ntcp 443\n'
    return 0
}
# shellcheck disable=SC2120
# ports_free [N]: none of them is held by anything but this service, Caddy and, before it stops, the old server N
ports_free() {
    local n=${1:-} proto port name pid bad=0
    while read -r proto port; do
        read -r name pid <<<"$(port_holder "$proto" "$port")"
        [ -n "$name" ] || continue
        [ "$name" = caddy ] && continue
        [ "$(as_root readlink "/proc/$pid/exe" 2>/dev/null)" = "$BIN" ] && ! legacy_owns "$n" "$pid" && [ -z "${PORTS_STRICT:-}" ] && continue
        if [ -n "$n" ] && { legacy_owns "$n" "$pid" || legacy_publishes "$n" "$port"; }; then continue; fi
        [ -n "${PORTS_QUIET:-}" ] || log "port $port is in use by $name$([ "$pid" != 0 ] && echo " (process $pid)")"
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
# (root) db_replace DB FILE KEPT: a copy of FILE becomes the database; the one that was there is at KEPT
db_replace() {
    if ! { cp -p "$2" "$1.restore" && cmp -s "$2" "$1.restore" && chown "$SVC_USER:$SVC_USER" "$1.restore"; }; then
        rm -f "$1.restore"
        log "cannot copy $2 to $1.restore (is the disk full?); the database is as it was"
        return 1
    fi
    if db_aside "$1" "$3" && mv "$1.restore" "$1"; then return 0; fi
    db_putback "$1" "$3" "$1.unused.$(date +%Y%m%d-%H%M%S)"
    log "cannot put $2 in the place of $1; the database is as it was"
    return 1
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
            [ "$c" = true ] && { $a start "$b" >/dev/null || ok=0; }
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
        mapfile -d "" -t args <"$1/cmdline"
        while IFS= read -r -d "" kv; do export "$kv" 2>/dev/null; done <"$1/environ"
        exec setpriv --reuid="$3" --regid="$4" --init-groups -- "$2" "${args[@]:1}"'
    if [ "$HAS_SYSTEMD" = 1 ]; then
        (trap - INT TERM HUP PIPE; exec systemd-run --scope --quiet --collect env -i bash -c "$run" bash "$d" "$path" "$uid" "$gid") >>"$log" 2>&1 </dev/null &
    else
        (trap - INT TERM HUP PIPE; exec setsid env -i bash -c "$run" bash "$d" "$path" "$uid" "$gid") >>"$log" 2>&1 </dev/null &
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
        echo "Nothing was lost: everything runs as before. The reason is above, and in $RUN_LOG"
    else
        echo "Your data is untouched, but the server is not running as before yet; see above and $RUN_LOG" >&2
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
    local s me
    CLUSTER_WHY=''
    in_cluster || return 0
    # no leader now: a restart cannot make it worse
    s=$(cluster_status_leader) || return 0
    me=$(env_or OPENFSD_CLUSTER_NODE_ID "")
    printf '%s' "$s" | jq -e --arg me "$me" '
        [.members[] | select(.raft == "voter" or .raft == "witness")] as $v
        | ([$v[] | select((.id|tostring) != $me and .connected and ((.last_ack_ms // 0) < 3000))] | length)
          >= (($v | length) / 2 | floor) + 1' >/dev/null && return 0
    CLUSTER_WHY=$(printf '%s' "$s" | jq -r --arg me "$me" '[.members[] | select((.raft == "voter" or .raft == "witness")
        and (.id|tostring) != $me and ((.connected | not) or ((.last_ack_ms // 0) >= 3000))) | "member \(.id)"]
        | join(", ") + " down: restarting member " + $me + " would leave the group without a majority"')
    return 1
}

# Hand leadership away from this node, to a caught-up voter, before a restart.
cluster_step_down() {
    local s me l to
    in_cluster || return 0
    s=$(cluster_status_leader) || return 0
    me=$(env_or OPENFSD_CLUSTER_NODE_ID "")
    l=$(printf '%s' "$s" | jq -r '.leader')
    [ "$l" = "$me" ] || return 0
    to=$(printf '%s' "$s" | jq -r --arg me "$me" '.commit as $c | [.members[]
        | select((.id|tostring) != $me and .raft == "voter" and .connected and ((.match // 0) >= $c))][0].id // empty')
    [ -n "$to" ] || { log "no caught-up voter to hand leadership to"; return 0; }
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
update_lock() {
    [ -z "${UPD_LOCKED:-}" ] || return 0
    have flock || return 0
    { exec 9>/run/openfsdctl-update.lock; } 2>/dev/null && flock -n 9 || return 1
    UPD_LOCKED=1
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

# The version "rollback" leads to, put aside during an update. An update that undoes itself puts it back: what is in its
# place then is the version that just failed.
prev_aside() {
    local f
    for f in openfsd.prev openfsd.prev.version; do
        as_root rm -f "$SHARE/$f.before"
        [ ! -e "$SHARE/$f" ] || as_root mv -f "$SHARE/$f" "$SHARE/$f.before"
    done
}
prev_back() {
    local f
    for f in openfsd.prev openfsd.prev.version; do
        as_root rm -f "$SHARE/$f"
        [ ! -e "$SHARE/$f.before" ] || as_root mv -f "$SHARE/$f.before" "$SHARE/$f"
    done
}

# update_apply BUNDLE: install, restart, check; on failure go back to the
# binary that ran before and mark the version bad on this node. UPDATE_WHY says what went wrong.
update_apply() {
    local b=$1 d new old
    UPDATE_WHY=''
    update_lock || { UPDATE_WHY="another update is running"; log "not updating: $UPDATE_WHY"; return 1; }
    old=$(bin_version)
    d=$(bundle_unpack "$b") || { UPDATE_WHY="the file $b cannot be used"; return 1; }
    new=$(bin_version "$d/openfsd")
    rm -rf "$(dirname "$d")"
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
    if in_cluster; then
        cluster_caught_up || log "warning: the cluster is not fully caught up ($CLUSTER_WHY)"
        cluster_step_down
    fi
    prev_aside
    if ! bundle_install "$b"; then
        [ "$(bin_version)" != "$old" ] || prev_back
        UPDATE_WHY="its files could not be installed"
        return 1
    fi
    svc restart 2>/dev/null || true # wait_healthy says what is wrong, in the server's words
    if wait_healthy "${UPDATE_WAIT:-180}"; then
        if in_cluster && ! is_witness; then
            local i=0
            while ! cluster_caught_up && [ $i -lt 60 ]; do sleep 2; i=$((i + 1)); done
        fi
        upd_conf LAST_UPDATE "$(date -u +%Y-%m-%dT%H:%M:%SZ) $old -> $new"
        KV_MODE=0640 as_root_kv unset "$CONF" UPDATE_FAILED
        upd_good "$new"
        upd_say updated "updated from $old to $new"
        as_root rm -f "$SHARE/openfsd.prev.before" "$SHARE/openfsd.prev.version.before"
        notice_settle "$new"
        log "updated to $new"
        return 0
    fi
    UPDATE_WHY=$HEALTH
    log "openfsd $new does not work here ($HEALTH): going back to $old"
    if rollback_binary; then log "openfsd $old runs again"; else log "openfsd $old does not come up either ($HEALTH). See: sudo openfsdctl status"; fi
    [ "$(bin_version)" != "$old" ] || prev_back
    upd_bad "$new" # also when there was no way back
    upd_conf UPDATE_FAILED "$(date -u +%Y-%m-%dT%H:%M:%SZ) $new $UPDATE_WHY"
    upd_say undone "$(upd_undone)"
    return 1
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
pre_update_backup() { # FROM-VERSION
    local f
    in_cluster && return 0
    db_sqlite_path >/dev/null || return 0
    f="$DATA/backups/pre-update-$1-$(date +%Y%m%d-%H%M%S).db"
    cmd_backup "$f" || return 1
    printf '%s\n' "$f" | as_root tee "$SHARE/$PRE_UPDATE_FILE" >/dev/null
    as_root sh -c "ls -1t '$DATA/backups'/pre-update-*.db 2>/dev/null | tail -n +4 | xargs rm -f"
}

# After going back to the older binary: if it refuses the database because
# the newer one migrated it, put back the copy from before the update. The
# database as the newer release left it is kept beside it.
pre_update_restore() {
    local f db aside
    in_cluster && return 1
    db=$(db_sqlite_path) || return 1
    f=$(cat "$SHARE/$PRE_UPDATE_FILE" 2>/dev/null)
    [ -n "$f" ] && as_root test -f "$f" || return 1
    [ "$HAS_SYSTEMD" = 1 ] || return 1
    grep -q "is newer than this binary" < <(as_root journalctl -u openfsd -n 80 --no-pager -o cat 2>/dev/null) || return 1
    aside="$db.from-$(date +%Y%m%d-%H%M%S)"
    log "openfsd $(bin_version) cannot read the database the update migrated: restoring the copy from before it"
    svc stop
    root_fn db_replace "$db" "$f" "$aside" || return 1
    log "restored $f; the database as the update left it is in $aside (changes made since the update are only there)"
    svc start
    wait_healthy 120
}

# Back to the version from before the last update (and forward again, when it is called twice). What it leaves is marked
# bad when it goes back, so that the next automatic update does not bring it again.
rollback_binary() {
    [ -x "$SHARE/openfsd.prev" ] || { log "there is no earlier version on this machine to go back to"; return 1; }
    local cur old level hi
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
    as_root cp -p "$BIN" "$SHARE/openfsd.rolledback" || return 1
    as_root install -m 0755 "$SHARE/openfsd.prev" "$BIN.new" && as_root mv -f "$BIN.new" "$BIN" || return 1
    as_root cp -p "$SHARE/openfsd.rolledback" "$SHARE/openfsd.prev"
    printf '%s\n' "$cur" | as_root tee "$SHARE/openfsd.prev.version" >/dev/null
    upd_good "$old"
    if ver_lt "$old" "$cur"; then upd_bad "$cur"; fi
    notice_settle "$old"
    svc restart 2>/dev/null || true
    wait_healthy 120 || pre_update_restore || return 1
    upd_conf LAST_UPDATE "$(date -u +%Y-%m-%dT%H:%M:%SZ) $cur -> $old"
    upd_say updated "went from $cur to $old"
}
# rollback_try: rollback_binary, and back again when that version does not work and the one before did
rollback_try() {
    local cur was=0 why
    cur=$(bin_version)
    health && was=1
    rollback_binary && return 0
    why=$HEALTH
    [ "$(bin_version)" != "$cur" ] || return 1 # it was refused, nothing has changed
    [ $was = 1 ] || { log "openfsd $(bin_version) does not work here either ($why). See: sudo openfsdctl status"; return 1; }
    log "openfsd $(bin_version) does not work here ($why): going back to $cur"
    if rollback_binary; then log "openfsd $cur runs again"; else log "openfsd $cur does not come up any more ($HEALTH). See: sudo openfsdctl status"; fi
    return 1
}
cmd_rollback() { # [--yes]
    local a cur old back
    for a in "$@"; do case $a in --yes | -y) ASSUME_YES=1 ;; *) bad_use "unknown argument: $a" ;; esac; done
    [ -x "$SHARE/openfsd.prev" ] || die "there is no earlier version on this machine to go back to"
    cur=$(bin_version)
    old=$(bin_version "$SHARE/openfsd.prev")
    if ver_lt "$old" "$cur"; then back="Go back from openfsd $cur to $old"; else back="Go on to openfsd $old again (this server went back from it)"; fi
    ask_first "$back? The server restarts; everyone online is connected again within seconds." if-asked
    update_lock || die "another update is running"
    rollback_try || return 1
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
    [ -z "$bundle" ] || [ -f "$bundle" ] || die "there is no file $bundle"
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
    if ver_is_release "$cur" && ver_lt "$v" "$cur"; then die "openfsd $v is older than $cur, which runs here, and may not be able to read its database. Back to the version before the last update: sudo openfsdctl rollback"; fi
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

# auto-update: what the timer runs every hour. It always looks, and installs what there is when automatic updates are on
# and nothing speaks against it now; UPDATE_STATUS says what does.
cmd_auto_update() {
    local cur target at
    installed || return 0
    update_lock || { log "another update is running"; return 0; }
    auto_say() { upd_say "$1" "$2$U_NOTE"; log "auto-update: $2$U_NOTE"; }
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
# HTTP API (as a signed-in administrator)
#
# Calls go to API_NODE ("" = this machine) with the token and body passed on
# curl's stdin (never on a command line). Results: API_CODE and API_BODY.
# ----------------------------------------------------------------------------

API_TOKEN='' API_REFRESH='' API_EXP=0 API_NODE='' API_CID=''
api_raw() { # METHOD PATH [JSON]
    local m=$1 p=$2 body=${3:-} cfg base out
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
api_err() { printf '%s' "$API_BODY" | jq -r '.err // empty' 2>/dev/null || printf 'HTTP %s' "$API_CODE"; }

api_login() { # CID PASSWORD
    local tok=$API_TOKEN
    API_TOKEN=''
    if ! api_raw POST /api/v1/auth/login "$(jq -cn --argjson c "$1" --arg p "$2" '{cid:$c,password:$p,remember_me:true}')"; then
        API_TOKEN=$tok
        return 1
    fi
    API_TOKEN=$(printf '%s' "$API_BODY" | jq -r '.data.access_token')
    API_REFRESH=$(printf '%s' "$API_BODY" | jq -r '.data.refresh_token')
    API_EXP=$(($(now) + 840))
    API_CID=$1
}
api() { # METHOD PATH [JSON]: refreshes the access token when it is due
    if [ -n "$API_REFRESH" ] && [ "$(now)" -ge "$API_EXP" ]; then
        local t=$API_TOKEN
        API_TOKEN=''
        if api_raw POST /api/v1/auth/refresh "$(jq -cn --arg r "$API_REFRESH" '{refresh_token:$r}')"; then
            API_TOKEN=$(printf '%s' "$API_BODY" | jq -r '.data.access_token')
            API_EXP=$(($(now) + 840))
        else
            API_TOKEN=$t
        fi
    fi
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
fleet_self() { cat "$ETC/node-name" 2>/dev/null; }

fleet_write() { # writes stdin (node lines) as the new inventory, serial+1
    local tmp serial net
    serial=$(($(fleet_serial) + 1))
    net=$(fleet_network)
    tmp=$(mktemp)
    {
        printf '# openfsd fleet (openfsdctl). The same on every node; the highest serial wins.\n'
        printf 'serial\t%s\n' "$serial"
        printf 'network\t%s\n' "${FLEET_NETWORK:-${net:-openfsd}}"
        sed 's/^/node\t/'
    } >"$tmp"
    if [ "$FLEET" = "$ETC/fleet.conf" ]; then
        as_root install -d -m 0750 "$ETC"
        as_root install -m 0640 "$tmp" "$FLEET"
    else
        mkdir -p "$(dirname "$FLEET")"
        install -m 0600 "$tmp" "$FLEET"
    fi
    rm -f "$tmp"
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

ssh_args() { # TARGET -> arguments for ssh (in SSH_ARGS) and the host (SSH_DEST)
    local t=$1 port=''
    case $t in
    *@\[*\]:*) port=${t##*:}; t=${t%:*} ;;
    *@*:*) port=${t##*:}; t=${t%:*} ;;
    esac
    mkdir -p "$HOME/.ssh" 2>/dev/null
    SSH_ARGS=(-o BatchMode=yes -o ConnectTimeout=10 -o ServerAliveInterval=10 -o ServerAliveCountMax=3
        -o StrictHostKeyChecking=accept-new -o ControlMaster=auto -o "ControlPath=$HOME/.ssh/openfsdctl-%C"
        -o ControlPersist=120)
    [ -n "$port" ] && SSH_ARGS+=(-p "$port")
    [ -n "${OPENFSD_SSH_KEY:-}" ] && SSH_ARGS+=(-i "$OPENFSD_SSH_KEY")
    SSH_DEST=$t
}
ssh_sudo() { case ${1%%@*} in root | "$1") echo "" ;; *) echo "sudo -n " ;; esac; }

# ssh_to TARGET CMD: run a shell command on TARGET as root.
ssh_to() {
    ssh_args "$1"
    ssh "${SSH_ARGS[@]}" "$SSH_DEST" "$(ssh_sudo "$1")bash -c $(printf '%q' "$2")"
}

# node_ssh NAME CMD: as ssh_to, by inventory name; this node itself runs it here.
node_ssh() {
    if [ "$1" = "$(fleet_self)" ] || [ "$1" = local ]; then
        as_root bash -c "$2"
        return
    fi
    local t
    t=$(fleet_field "$1" 2)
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
    ssh "${SSH_ARGS[@]}" "$SSH_DEST" "$(ssh_sudo "$1")bash -c $(printf '%q' "cat > $3.part && chmod $4 $3.part && mv -f $3.part $3")" <"$2" || return 1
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
    [ -f "$SHARE/release.json" ] && cp -p "$SHARE/release.json" "$d/openfsd/"
    bin_version >"$d/openfsd/VERSION"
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
    [ -d "$(dirname -- "$out")" ] || die "there is no folder $(dirname -- "$out")"
    [ ! -d "$out" ] || die "$out is a folder; give the name of a file"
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
        as_root bash -c "$(declare -f bundle_make bin_version self_file self_script); BIN=$BIN CTL=$CTL UNIT=$UNIT SHARE=$SHARE ARCH=$ARCH; bundle_make $cdir/$ver/openfsd-linux-$tarch.tar.gz" >/dev/null || return 1
        printf '%s\n' "$cdir/$ver/openfsd-linux-$tarch.tar.gz"
        return 0
    fi
    if ver_is_release "$ver"; then
        rel_fetch "$ver" "$tarch" "$cdir/$ver"
        return
    fi
    log "no bundle of $ver for $tarch (a source build can only be copied to the same architecture)"
    return 1
}

fleet_version() { # the version the fleet should run: this node's, else the first node's
    if installed; then bin_version; return; fi
    local n
    n=$(fleet_nodes | head -n1 | cut -f1)
    [ -n "$n" ] && node_ctl "$n" version
}

# ---- facts ---------------------------------------------------------------------

declare -A FACTS 2>/dev/null
fleet_refresh() { # gathers facts from every node in parallel (FACTS[name|key])
    local name dir pids=() n k v
    dir=$(mktemp -d)
    while IFS=$'\t' read -r name _; do
        [ -n "$name" ] || continue
        (node_ctl "$name" facts >"$dir/$name" 2>"$dir/$name.err" || echo "unreachable=1" >>"$dir/$name") &
        pids+=($!)
    done < <(fleet_nodes)
    for n in "${pids[@]}"; do wait "$n"; done
    FACTS=()
    for n in "$dir"/*; do
        [ -f "$n" ] || continue
        case $n in *.err) continue ;; esac
        name=$(basename "$n")
        while IFS='=' read -r k v; do
            [ -n "$k" ] && FACTS["$name|$k"]=$v
        done <"$n"
        [ -s "$n.err" ] && FACTS["$name|error"]=$(tail -n1 "$n.err")
    done
    rm -rf "$dir"
}
fleet_fact() { printf '%s' "${FACTS["$1|$2"]:-}"; }
target_facts() { # TARGET -> facts into TF[key]
    declare -gA TF
    TF=()
    local k v
    while IFS='=' read -r k v; do [ -n "$k" ] && TF[$k]=$v; done < <(target_ctl "$1" facts)
    [ -n "${TF[ctl_proto]:-}" ]
}

fleet_cores() { fleet_nodes | awk -F'\t' '$3=="all"||$3=="core"{print $1}'; }
fleet_edges() { fleet_nodes | awk -F'\t' '$3=="edge"||$3=="relay"{print $1}'; }
fleet_members() { fleet_nodes | awk -F'\t' '$7!="-"&&$7!=""{print $1}'; }
fleet_has_cluster() { [ -n "$(fleet_members)" ]; }
fleet_edge_keys() { fleet_nodes | awk -F'\t' '($3=="edge"||$3=="relay")&&$10!="-"{print $10}' | paste -sd, -; }
fleet_peers() {
    fleet_nodes | awk -F'\t' '$7!="-"&&$7!=""{r=($8=="voter"||$8=="-")?"":"/"$8; print $7"@"$9"#"$11 r}' | paste -sd, -
}
fleet_core_links() { # comma-separated join links of the core nodes, in order
    local n l out=''
    for n in $(fleet_cores); do
        l=$(fleet_fact "$n" join_link)
        [ -z "$l" ] && l=$(node_ctl "$n" link 2>/dev/null)
        [ -n "$l" ] && out=${out:+$out,}$l
    done
    printf '%s' "$out"
}
next_edge_id() {
    fleet_nodes | awk -F'\t' 'BEGIN{m=1} $5!="-"&&$5+0>m{m=$5+0} $7!="-"&&$7+0>m{m=$7+0} END{print m+1}'
}
next_cluster_node() { fleet_nodes | awk -F'\t' 'BEGIN{m=0} $7!="-"&&$7+0>m{m=$7+0} END{print m+1}'; }

# Copy the inventory to every node (best effort; unreachable nodes catch up
# the next time a manager pushes).
fleet_push() {
    local name rc=0 tmp
    tmp=$(mktemp)
    cat "$FLEET" >"$tmp"
    while IFS=$'\t' read -r name _; do
        [ "$name" = "$(fleet_self)" ] && continue
        node_ssh "$name" "$CTL fleet-receive" <"$tmp" >/dev/null 2>&1 || { log "could not update the fleet list on $name"; rc=1; }
    done < <(fleet_nodes)
    rm -f "$tmp"
    return $rc
}
cmd_fleet_receive() { # stdin: an inventory; kept when its serial is higher
    local tmp s
    tmp=$(mktemp)
    cat >"$tmp"
    s=$(awk -F'\t' '$1=="serial"{print $2}' "$tmp")
    if [ "${s:-0}" -gt "$(fleet_serial)" ]; then
        install -d -m 0750 "$ETC" && install -m 0640 "$tmp" "$ETC/fleet.conf"
    fi
    rm -f "$tmp"
}
# Adopt the newest inventory any node has.
fleet_sync() {
    local name best best_s s tmp
    best_s=$(fleet_serial)
    best=''
    tmp=$(mktemp)
    while IFS=$'\t' read -r name _; do
        [ "$name" = "$(fleet_self)" ] && continue
        s=$(node_ssh "$name" "awk -F'\t' '\$1==\"serial\"{print \$2}' $ETC/fleet.conf" 2>/dev/null)
        if [ "${s:-0}" -gt "$best_s" ] 2>/dev/null; then best_s=$s best=$name; fi
    done < <(fleet_nodes)
    if [ -n "$best" ]; then
        node_ssh "$best" "cat $ETC/fleet.conf" >"$tmp" && [ -s "$tmp" ] && {
            if [ "$FLEET" = "$ETC/fleet.conf" ]; then as_root install -m 0640 "$tmp" "$FLEET"; else install -m 0600 "$tmp" "$FLEET"; fi
            log "adopted the fleet list from $best (serial $best_s)"
        }
    fi
    rm -f "$tmp"
}

# The local node in the inventory (first use of the fleet on a server).
fleet_ensure_self() { # SSH_TARGET_FOR_OTHERS
    local me
    installed || return 0
    me=$(fleet_self)
    [ -n "$me" ] && [ -n "$(fleet_field "$me" 1)" ] && return 0
    me=${me:-$(hostname -s)}
    printf '%s\n' "$me" | as_root tee "$ETC/node-name" >/dev/null
    local role cnode
    role=$(node_role)
    cnode=$(env_or OPENFSD_CLUSTER_NODE_ID "")
    is_witness && role=witness
    fleet_upsert "$me" "$1" "$role" "$(env_or OPENFSD_V2_PUBLIC_HOST "")" "$(env_or OPENFSD_EDGE_ID 1)" \
        "$(env_or OPENFSD_REGION "")" "$cnode" "${cnode:+voter}" "" "$(v2_pubkey 2>/dev/null)" ""
}

# ---- fleet operations ------------------------------------------------------------
#
# Each operation is a list of steps (steps_add ...; steps_run). A step is a
# function that may run again after a failure without harm: re-running an
# operation picks up where it stopped. Steps hand results on through files in
# $RUN.

fs_connect() { # TARGET
    ssh_to "$1" "true" || { log "cannot log in to $1 with SSH (keys only, no passwords; run openfsdctl as your own user, not with sudo, so it can use your SSH agent)"; return 1; }
    grep -qx 0 < <(ssh_to "$1" "command -v bash >/dev/null && id -u") || { log "$1: needs root, or passwordless sudo for its user"; return 1; }
}
fs_install() { # TARGET NAME
    local t=$1 n=$2 a v b
    push_ctl "$t" || return 1
    a=$(ssh_to "$t" "uname -m")
    case $a in x86_64 | amd64) a=x86_64 ;; aarch64 | arm64) a=aarch64 ;; esac
    v=$(fleet_version)
    b=$(bundle_for "$v" "$a") || return 1
    push_file "$t" "$b" /tmp/openfsd-bundle.tar.gz 0644 || return 1
    target_ctl "$t" install --yes --no-start --no-console --bundle /tmp/openfsd-bundle.tar.gz --name "$n"
}
fs_key() { target_ctl "$1" key >"$RUN/$2.v2key" && [ -s "$RUN/$2.v2key" ]; }
fs_cluster_key() { target_ctl "$1" cluster-key >"$RUN/$2.ckey" && [ -s "$RUN/$2.ckey" ]; }

# Every core node accepts KEY (one at a time; each restart is health-checked,
# and its clients resume).
fs_cores_accept() { # KEY
    local n
    for n in $(fleet_cores); do
        log "core $n: accepting the new key"
        node_ctl "$n" list-add OPENFSD_EDGE_KEYS "$1" || return 1
    done
}
fs_cores_forget() { # KEY [restart]
    local n
    for n in $(fleet_cores); do
        if [ "${2:-}" = restart ]; then
            node_ctl "$n" list-del OPENFSD_EDGE_KEYS "$1" || return 1
        else
            node_ctl "$n" list-del OPENFSD_EDGE_KEYS "$1" --no-restart || return 1
        fi
    done
}

fs_start_edge() { # TARGET ROLE EDGE_ID REGION HOST
    local links relink
    links=$(fleet_core_links)
    [ -n "$links" ] || { log "no core join link known"; return 1; }
    relink=$(node_ctl "$(fleet_cores | head -n1)" get OPENFSD_FLIGHT_PLAN_RELINK 2>/dev/null)
    target_ctl "$1" set OPENFSD_ROLE="$2" OPENFSD_CORE="$links" OPENFSD_EDGE_ID="$3" OPENFSD_REGION="$4" \
        OPENFSD_V2_PUBLIC_HOST="$5" ${relink:+OPENFSD_FLIGHT_PLAN_RELINK="$relink"}
}

# Restart the edges and relays one at a time with new core links.
fs_edges_relink() {
    local n links
    links=$(fleet_core_links)
    for n in $(fleet_edges); do
        log "edge $n: core links"
        node_ctl "$n" set OPENFSD_CORE="$links" || return 1
    done
}

# fleet_add TARGET NAME ROLE HOST REGION [CLUSTER_ADDR]
# ROLE: edge, relay (a new edge), voter, witness or spare (a new member of the
# core group; the group must exist: see fleet_make_group).
fleet_add() {
    local t=$1 n=$2 role=$3 host=$4 region=$5 caddr=${6:-} id
    run_dir
    steps_reset
    step_add "Connect to $t" fs_connect "$t"
    step_add "Install openfsd $(fleet_version) on $n" fs_install "$t" "$n"
    step_add "Read its keys" fs_key "$t" "$n"
    case $role in
    edge | relay)
        id=$(next_edge_id)
        step_add "Let the core accept $n (rolling restart of the core)" fs_add_edge_accept "$n"
        step_add "Start $n as $role $id" fs_start_edge "$t" "$role" "$id" "$region" "$host"
        step_add "Open its firewall" target_ctl "$t" firewall
        step_add "Add $n to the fleet list" fs_record "$n" "$t" "$role" "$host" "$id" "$region" "" "" ""
        ;;
    voter | witness | spare)
        fleet_has_cluster || { log "the core is not a group yet: make it redundant first"; return 1; }
        id=$(next_cluster_node)
        step_add "Read its cluster key" fs_cluster_key "$t" "$n"
        step_add "Start $n as member $id ($role)" fs_member_start "$t" "$n" "$id" "$role" "$caddr" "$host"
        step_add "Add member $id to the group" fs_member_add "$n" "$id" "$role" "$caddr"
        step_add "Open the cluster port between members" fs_cluster_firewall "$t" "$caddr"
        step_add "Add $n to the fleet list" fs_record "$n" "$t" "$( [ "$role" = witness ] && echo witness || fleet_field "$(fleet_members | head -n1)" 3)" "$host" "$id" "" "$id" "$role" "$caddr"
        [ "$role" = voter ] && step_add "Give the edges the new core link" fs_edges_relink
        ;;
    *) log "unknown role $role"; return 1 ;;
    esac
    step_add "Copy the fleet list to every node" fleet_push
    steps_run "Add $n" "Adding $t to the network as $role."
}
fs_add_edge_accept() { fs_cores_accept "$(cat "$RUN/$1.v2key")"; }
fs_record() { # NAME SSH ROLE HOST EDGE REGION CNODE CROLE CADDR
    local ck=''
    [ -f "$RUN/$1.ckey" ] && ck=$(cat "$RUN/$1.ckey")
    fleet_upsert "$1" "$2" "$3" "$4" "$5" "$6" "$7" "$8" "$9" "$(cat "$RUN/$1.v2key" 2>/dev/null)" "$ck"
}

fs_member_start() { # TARGET NAME ID ROLE CADDR HOST
    local t=$1 n=$2 id=$3 role=$4 caddr=$5 host=$6 peers suffix first cid erole ekeys
    first=$(fleet_members | head -n1)
    cid=$(node_ctl "$first" get OPENFSD_CLUSTER_ID)
    erole=$(node_ctl "$first" get OPENFSD_ROLE 2>/dev/null)
    ekeys=$(node_ctl "$first" get OPENFSD_EDGE_KEYS 2>/dev/null)
    suffix=''
    [ "$role" != voter ] && suffix="/$role"
    peers=$(list_add "$(fleet_peers)" "$id@$caddr#$(cat "$RUN/$n.ckey")$suffix")
    target_ctl "$t" set --no-wait OPENFSD_CLUSTER_ID="$cid" OPENFSD_CLUSTER_NODE_ID="$id" OPENFSD_CLUSTER_PEERS="$peers" \
        OPENFSD_CLUSTER_DIR="$DATA/cluster" OPENFSD_CLUSTER_LISTEN="0.0.0.0:${caddr##*:}" \
        ${erole:+OPENFSD_ROLE="$erole"} ${ekeys:+OPENFSD_EDGE_KEYS="$ekeys"} OPENFSD_V2_PUBLIC_HOST="$host" \
        OPENFSD_EDGE_ID="$id"
}
fs_member_add() { # NAME ID ROLE CADDR
    local first spec m
    first=$(fleet_members | head -n1)
    spec="$2@$4#$(cat "$RUN/$1.ckey")/$3"
    node_ctl "$first" cluster add "$spec" || return 1
    # every member keeps the full list for its next start
    for m in $(fleet_members); do
        node_ctl "$m" list-add OPENFSD_CLUSTER_PEERS "${spec%/voter}" --no-restart || return 1
    done
    log "waiting for member $2 to catch up"
    local i
    for i in $(seq 1 90); do
        node_ctl "$first" cluster-caught-up >/dev/null 2>&1 && return 0
        sleep 2
    done
    log "member $2 did not catch up in 3 minutes"
    return 1
}
fs_cluster_firewall() { # TARGET_OR_NAME CADDR: open the cluster port on every member to the others
    local m ip ips
    ips=$(fleet_nodes | awk -F'\t' '$9!="-"{split($9,a,":"); print a[1]}')
    [ -n "${2:-}" ] && ips=$(printf '%s\n%s\n' "$ips" "${2%:*}")
    for m in $(fleet_members); do
        for ip in $ips; do node_ctl "$m" firewall-allow "$CLUSTER_PORT/udp" "$ip" || true; done
    done
    for ip in $ips; do target_ctl "$1" firewall-allow "$CLUSTER_PORT/udp" "$ip" || true; done
}

# fleet_make_group CLUSTER_ID FIRST_ADDR TARGET2 NAME2 ADDR2 HOST2 TARGET3 NAME3 ADDR3 HOST3 ROLE3
# Turn the single server (this node) into the first member of a replicated
# group, with two more members (ROLE3: voter or witness). Data is kept:
# the group is seeded from the server's database (a backup is taken first).
fleet_make_group() {
    local cid=$1 a1=$2 t2=$3 n2=$4 a2=$5 h2=$6 t3=$7 n3=$8 a3=$9 h3=${10} r3=${11:-voter} me
    run_dir
    me=$(fleet_self)
    steps_reset
    step_add "Connect to $t2 and $t3" fs_connect2 "$t2" "$t3"
    step_add "Install openfsd on $n2" fs_install "$t2" "$n2"
    step_add "Install openfsd on $n3" fs_install "$t3" "$n3"
    step_add "Read the members' keys" fs_group_keys "$me" "$t2" "$n2" "$t3" "$n3"
    step_add "Back up this server's database" cmd_backup
    step_add "Seed the group from this server's data" fs_group_seed "$cid" "$me" "$a1" "$n2" "$a2" "$n3" "$a3" "$r3"
    step_add "Restart this server as member 1" fs_group_start_first "$cid"
    step_add "Start $n2 as member 2" fs_group_start_other "$t2" "$cid" 2 "$h2" "$a2"
    step_add "Start $n3 as member 3 ($r3)" fs_group_start_other "$t3" "$cid" 3 "$h3" "$a3"
    step_add "Wait for the members to catch up" fs_group_wait
    step_add "Record the group in the fleet list" fs_group_record "$me" "$a1" "$t2" "$n2" "$a2" "$h2" "$t3" "$n3" "$a3" "$h3" "$r3"
    step_add "Open the cluster port between members" fs_group_firewall "$a1" "$a2" "$a3"
    step_add "Give the edges every core link" fs_edges_relink
    step_add "Copy the fleet list to every node" fleet_push
    steps_run "Make the core redundant" "This server becomes member 1 of group $cid; its clients resume within seconds. A backup of the database is taken first, and the database itself is only read."
}
fs_connect2() { fs_connect "$1" && fs_connect "$2"; }
fs_group_keys() { # ME T2 N2 T3 N3
    cluster_pubkey >"$RUN/$1.ckey" && fs_cluster_key "$2" "$3" && fs_cluster_key "$4" "$5" &&
        target_ctl "$2" key >"$RUN/$3.v2key" && target_ctl "$4" key >"$RUN/$5.v2key"
}
fs_group_seed() { # CID ME A1 N2 A2 N3 A3 ROLE3
    local peers s3=''
    [ "$8" != voter ] && s3="/$8"
    peers="1@$3#$(cat "$RUN/$2.ckey"),2@$5#$(cat "$RUN/$4.ckey"),3@$7#$(cat "$RUN/$6.ckey")$s3"
    printf '%s' "$peers" >"$RUN/peers"
    if [ -f "$(cluster_dir)/raft.log" ] || [ -f "$(cluster_dir)/raft.snap" ]; then
        log "already seeded ($(cluster_dir) holds a log)"
        return 0
    fi
    svc stop
    as_svc "$BIN" cluster seed "$(env_or OPENFSD_DB "$DATA/openfsd.db")" --cluster-id "$1" --node-id 1 \
        --peers "$peers" --cluster-dir "$(cluster_dir)" || { svc start; return 1; }
}
fs_group_start_first() { # CID
    local peers
    peers=$(cat "$RUN/peers")
    cfg_begin
    cfg_set OPENFSD_CLUSTER_ID "$1"
    cfg_set OPENFSD_CLUSTER_NODE_ID 1
    cfg_set OPENFSD_CLUSTER_PEERS "$peers"
    cfg_set OPENFSD_CLUSTER_DIR "$(cluster_dir)"
    cfg_set OPENFSD_CLUSTER_LISTEN "0.0.0.0:$CLUSTER_PORT"
    cfg_set OPENFSD_V2_KEY "$(v2_key_path)"
    if ! cfg_commit; then
        # back to a single server on the untouched database
        as_root mv "$(cluster_dir)" "$(cluster_dir).failed.$(date +%s)"
        return 1
    fi
}
fs_group_start_other() { # TARGET CID ID HOST ADDR
    local ekeys role
    ekeys=$(env_or OPENFSD_EDGE_KEYS "")
    role=$(node_role)
    target_ctl "$1" set --no-wait OPENFSD_CLUSTER_ID="$2" OPENFSD_CLUSTER_NODE_ID="$3" \
        OPENFSD_CLUSTER_PEERS="$(cat "$RUN/peers")" OPENFSD_CLUSTER_DIR="$DATA/cluster" \
        OPENFSD_CLUSTER_LISTEN="0.0.0.0:${5##*:}" OPENFSD_ROLE="$role" ${ekeys:+OPENFSD_EDGE_KEYS="$ekeys"} \
        OPENFSD_V2_PUBLIC_HOST="$4" OPENFSD_EDGE_ID="$3"
}
fs_group_wait() {
    local i
    for i in $(seq 1 120); do
        cluster_caught_up && return 0
        sleep 2
    done
    log "the group did not catch up in 4 minutes: $CLUSTER_WHY"
    return 1
}
fs_group_record() { # ME A1 T2 N2 A2 H2 T3 N3 A3 H3 R3
    local r1 r3
    r1=$(node_role)
    r3=$r1
    [ "${11}" = witness ] && r3=witness
    fleet_set_field "$1" 7 1
    fleet_set_field "$1" 8 voter
    fleet_set_field "$1" 9 "$2"
    fleet_set_field "$1" 11 "$(cat "$RUN/$1.ckey")"
    fleet_upsert "$4" "$3" "$r1" "$6" 2 "" 2 voter "$5" "$(cat "$RUN/$4.v2key")" "$(cat "$RUN/$4.ckey")"
    fleet_upsert "$8" "$7" "$r3" "${10}" 3 "" 3 "${11}" "$9" "$(cat "$RUN/$8.v2key")" "$(cat "$RUN/$8.ckey")"
}
fs_group_firewall() {
    local m ip
    for m in $(fleet_members); do
        for ip in "${1%:*}" "${2%:*}" "${3%:*}"; do node_ctl "$m" firewall-allow "$CLUSTER_PORT/udp" "$ip" || true; done
    done
}

# fleet_remove_node NAME: take a node out of the network (its files stay).
fleet_remove_node() {
    local n=$1 role cnode
    run_dir
    role=$(fleet_field "$n" 3)
    cnode=$(fleet_field "$n" 7)
    steps_reset
    if [ -n "$cnode" ]; then
        step_add "Remove member $cnode from the group" fs_member_remove "$n" "$cnode"
    fi
    step_add "Stop openfsd on $n" node_ctl "$n" stop-disable
    case $role in
    edge | relay) step_add "Stop accepting its key on the core" fs_cores_forget "$(fleet_field "$n" 10)" ;;
    esac
    step_add "Remove $n from the fleet list" fleet_remove "$n"
    [ -n "$cnode" ] && step_add "Give the edges the remaining core links" fs_edges_relink
    step_add "Copy the fleet list to every node" fleet_push
    steps_run "Remove $n" "Clients on $n move to the other servers."
}
fs_member_remove() { # NAME ID
    local other m spec
    other=$(fleet_members | grep -vx "$1" | head -n1)
    [ -n "$other" ] || { log "no other member"; return 1; }
    node_ctl "$other" cluster remove "$2" || return 1
    spec="$2@$(fleet_field "$1" 9)#$(fleet_field "$1" 11)"
    for m in $(fleet_members); do
        [ "$m" = "$1" ] && continue
        node_ctl "$m" list-del OPENFSD_CLUSTER_PEERS "$spec" --no-restart
        node_ctl "$m" list-del OPENFSD_CLUSTER_PEERS "$spec/$(fleet_field "$1" 8)" --no-restart
    done
    return 0
}

# The order a rolling operation visits nodes: relays, edges, then the core
# (members that do not lead first).
fleet_rolling_order() {
    local leader n m
    local -a order=() down=() up=()
    mapfile -t -O 0 order < <(fleet_nodes | awk -F'\t' '$3=="relay"{print $1}')
    mapfile -t -O "${#order[@]}" order < <(fleet_nodes | awk -F'\t' '$3=="edge"{print $1}')
    leader=''
    if fleet_has_cluster; then
        for m in $(fleet_members); do
            leader=$(fleet_fact "$m" cluster_leader)
            [ -n "$leader" ] && [ "$leader" != 0 ] && break
        done
    fi
    mapfile -t -O "${#order[@]}" order < <(fleet_nodes | awk -F'\t' -v l="$leader" '($3=="all"||$3=="core"||$3=="witness") && $7!=l {print $1}')
    [ -n "$leader" ] && mapfile -t -O "${#order[@]}" order < <(fleet_nodes | awk -F'\t' -v l="$leader" '$7==l{print $1}')
    # nodes already down go first: they cost nothing to restart, the new
    # version may be their fix, and a cluster member back up restores the
    # majority the others' restarts need
    for n in "${order[@]}"; do
        if [ "$(fleet_fact "$n" healthy)" = 1 ]; then up+=("$n"); else down+=("$n"); fi
    done
    printf '%s\n' "${down[@]}" "${up[@]}" | sed '/^$/d'
}

# fleet_update VERSION: rolling update, one node at a time, each checked
# before the next. Stops at the first node that does not come back (that
# node is rolled back by itself).
fleet_update() {
    local v=$1 n
    run_dir
    fleet_refresh
    steps_reset
    for n in $(fleet_rolling_order); do
        [ "$(fleet_fact "$n" version)" = "$v" ] && continue
        step_add "Update $n to $v" fs_update_node "$n" "$v"
        step_add "Let $n settle" fs_settle "$n"
    done
    [ ${#S_LABELS[@]} = 0 ] && { log "every node runs $v"; return 0; }
    steps_run "Update the network to $v" "One server at a time; each must be healthy before the next. Clients of a server that restarts resume on it or move to another."
}
fs_update_node() { # NAME VERSION
    local t a b
    t=$(fleet_field "$1" 2)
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
        push_file "$t" "$b" /tmp/openfsd-bundle.tar.gz 0644 && node_ctl "$1" update --bundle /tmp/openfsd-bundle.tar.gz $force
    fi
}
fs_settle() { sleep "${SETTLE_SECONDS:-20}"; node_ctl "$1" health; }

fleet_restart() {
    local n
    run_dir
    fleet_refresh
    steps_reset
    for n in $(fleet_rolling_order); do
        step_add "Restart $n" node_ctl "$n" restart
    done
    steps_run "Rolling restart"
}

# fleet_set_all KEY=VALUE...: settings on every node, rolling.
fleet_set_all() {
    local n
    run_dir
    fleet_refresh
    steps_reset
    for n in $(fleet_rolling_order); do step_add "$n: ${*%%=*}" node_ctl "$n" set "$@"; done
    steps_run "Change ${*%%=*} everywhere"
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
OPENFSD_FSD_LEGACY|Network|addrs|Classic FSD listen address (officially unsupported)|Plaintext FSD for unmodified clients. Officially unsupported: unencrypted, no help with it, and it may go away in any release (docs/v2-server.md). 127.0.0.1:6809: this machine only, the default of a new server. 0.0.0.0:6809: everyone, the default after moving from an older openfsd, until your users have changed over. off: nobody. Several addresses with commas between them.|127.0.0.1:6809
OPENFSD_FSD_ADDR|Network|addr|Classic FSD address (old name)|The same as the classic FSD listen address, officially unsupported like it; kept for older setups.|
OPENFSD_TRUSTED_PROXY|Network|ip|Trusted reverse proxy|The address of a reverse proxy whose X-Forwarded-For is believed (127.0.0.1 with HTTPS through Caddy).|
OPENFSD_P2P|Network|onoff|Peer to peer|Server-vetted direct links between nearby pilots who both opt in (not yet reviewed by outside security experts).|off
OPENFSD_P2P_RANGE_NM|Network|num:0.5-50|Peer-to-peer range (nm)|Pilots closer than this may peer.|5
OPENFSD_P2P_PEERS|Network|int:1-16|Peers per pilot|Direct peers per pilot at most.|8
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
OPENFSD_FSD_MAX_CLIENTS|Limits|int:0-1000000|Classic FSD connections in total|Connecting this way is officially unsupported.|1024
OPENFSD_FSD_MAX_PER_IP|Limits|int:0-1000000|Classic FSD connections per address|IPv6: per /64. Connecting this way is officially unsupported.|16
OPENFSD_FSD_LOGINS_PER_MIN|Limits|int:0-100000|Classic FSD logins per address per minute|Connecting this way is officially unsupported.|10
OPENFSD_FSD_IDLE_TIMEOUT|Limits|dur:30-86400|Classic FSD idle time|A client that sends nothing for this long is disconnected. Connecting this way is officially unsupported.|5m
OPENFSD_AUTH_QUEUE|Limits|int:0-100000|Password checks waiting|More logins are refused as busy.|256
OPENFSD_FSD_FLUSH_MS|Performance|int:0-1000|Write batching (ms)|Relayed positions wait up to this long to share one write per client. 0: written at once.|25
OPENFSD_FSD_FLUSH_LEADING|Performance|01|Leading write|1: a client written nothing for that long gets its next line at once.|1
OPENFSD_FSD_TIERS|Performance|text|Fast position tiers|default, off, or NM:MS,...,*:MS (see openfsd --help).|default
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
OPENFSD_LOG_FILE|Storage|text|Log file|Append the log to a file instead of the journal.|the journal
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

# validate KEY VALUE: prints what is expected and fails when VALUE does not fit. An empty value is the default.
validate() {
    local k=$1 v=$2 t min='' max='' n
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
        for n in ${v//,/ }; do
            if [ "$t" = addr ] && [ "$n" != "$v" ] || ! is_listen "$n"; then
                if [ "$t" = addr ]; then echo "an address and port such as 0.0.0.0:6810 or :8000$([ "$k" = OPENFSD_HTTP_ADDR ] || echo ", or off")"
                else echo "an address and port such as 127.0.0.1:6809, several with commas between them, or off"; fi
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
    metar) case $v in off | http://*'{station}'* | https://*'{station}'*) ;; *) echo "off, or an address such as https://example.org/metar/{station}"; return 1 ;; esac ;;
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
    hide_pw "$2"
}
hide_pw() { if [[ $1 =~ ^([^:]*://[^/@:]*:).*(@[^@]*)$ ]]; then printf '%s(hidden)%s' "${BASH_REMATCH[1]}" "${BASH_REMATCH[2]}"; else printf '%s' "$1"; fi; }

# ----------------------------------------------------------------------------
# Node commands (also what a manager runs on a node over SSH)
# ----------------------------------------------------------------------------

# set [--no-restart|--no-wait] KEY=VALUE...: change server settings as one
# transaction (restart, health check, rollback on failure).
cmd_set() {
    local restart=1 wait=1 kv k v any=0
    local -a pairs=()
    for kv in "$@"; do
        case $kv in
        --no-restart) restart=0 ;;
        --no-wait) wait=0 ;;
        -*) bad_use "unknown option: $kv" ;;
        *=*) setting "${kv%%=*}"; pairs+=("$REPLY=${kv#*=}") ;;
        *) bad_use "expected NAME=VALUE, got: $kv" ;;
        esac
    done
    [ ${#pairs[@]} -gt 0 ] || bad_use "nothing to set"
    for kv in "${pairs[@]}"; do
        k=${kv%%=*} v=${kv#*=}
        case $k in OPENFSD_*) ;; *) die "not a server setting: $k" ;; esac
        local why
        # empty is the default for every setting but this one: the server takes it for "no website"
        [ "$k=$v" != OPENFSD_HTTP_ADDR= ] || v=off
        why=$(validate "$k" "$v") || die "$k: expected $why"
        [ -n "${OPENFSD_CTL_CALLER:-}" ] || [ "$(cat_field "$k" 2)" != - ] || log "warning: $k is set by openfsdctl itself when servers become a network (Network, or openfsdctl fleet). A wrong value keeps this server out of it"
    done
    cfg_begin
    for kv in "${pairs[@]}"; do
        k=${kv%%=*} v=${kv#*=}
        if [ "$(env_get "$k" 2>/dev/null)" != "$v" ] || ! env_get "$k" >/dev/null 2>&1; then
            if [ -z "$v" ]; then cfg_unset "$k"; else cfg_set "$k" "$v"; fi
            any=1
            log "set $k"
        fi
    done
    [ $any = 0 ] && { log "no change"; return 0; }
    [ $restart = 0 ] && { log "$APPLIES_LATER"; return 0; }
    if [ $wait = 0 ]; then svc restart; return; fi
    cfg_commit
}
cmd_unset() {
    local k restart=1
    local -a keys=()
    for k in "$@"; do
        case $k in --no-restart) restart=0 ;; -*) bad_use "unknown option: $k" ;; *) setting "$k"; env_get "$REPLY" >/dev/null && keys+=("$REPLY") ;; esac
        [ "$k" = --no-restart ] || any=1
    done
    [ "${any:-0}" = 1 ] || bad_use "which setting?"
    [ ${#keys[@]} -gt 0 ] || { log "no change: not set, the default applies already"; return 0; }
    cfg_begin
    for k in "${keys[@]}"; do cfg_unset "$k" || return 1; log "$k is back to its default"; done
    if [ $restart = 0 ]; then log "$APPLIES_LATER"; else cfg_commit; fi
}
cmd_list_edit() { # add|del KEY ITEM [--no-restart]
    local op=$1 k=$2 item=$3 cur new
    cur=$(env_or "$k" "")
    if [ "$op" = add ]; then new=$(list_add "$cur" "$item"); else new=$(list_del "$cur" "$item"); fi
    [ "$new" = "$cur" ] && return 0
    if [ "${4:-}" = --no-restart ]; then cmd_set --no-restart "$k=$new"; else cmd_set "$k=$new"; fi
}

cmd_start() {
    no_args "$@"
    if health; then log "openfsd runs already"; return 0; fi
    svc start 2>/dev/null # wait_healthy says what is wrong, in the server's words
    wait_healthy 120 && log "openfsd runs"
}
cmd_stop() {
    no_args "$@"
    svc stop || die "openfsd could not be stopped. What systemd says: sudo systemctl status openfsd"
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
    local follow=0 n=200
    while [ $# -gt 0 ]; do
        case $1 in -f | --follow) follow=1 ;; -n | --lines) need_val "$@"; n=$2; shift ;; -n[0-9]*) n=${1#-n} ;; *) bad_use "unknown argument: $1" ;; esac
        shift
    done
    case $n in *[!0-9]*) bad_use "-n takes a number of lines" ;; esac
    if [ $follow = 1 ]; then as_root journalctl -u openfsd -o cat -f -n "$n"; else as_root journalctl -u openfsd --no-pager -o short-iso -n "$n"; fi
}

cmd_backup() { # [FILE]
    local f=${1:-} out=''
    case $f in "" | "$DATA"/*) ;; -*) bad_use "unknown option: $f" ;; *) out=$f f='' ;; esac
    as_root install -d -m 0700 -o "$SVC_USER" -g "$SVC_USER" "$DATA/backups"
    if [ -n "$out" ]; then
        # made in our own folder, then moved: a folder that is not ours keeps its owner and rights
        [ -d "$(dirname -- "$out")" ] || die "there is no folder $(dirname -- "$out")"
        f=$DATA/backups/.out.$$
    fi
    if in_cluster; then
        f=${f:-$DATA/backups/openfsd-cluster-$(date +%Y%m%d-%H%M%S).db}
        as_svc "$BIN" backup --db "$(cluster_dir)/store.db" "$f"
    else
        f=${f:-$DATA/backups/openfsd-$(date +%Y%m%d-%H%M%S).db}
        as_svc "$BIN" backup --db "$(env_or OPENFSD_DB "$DATA/openfsd.db")" "$f"
    fi >/dev/null || return 1
    if [ -n "$out" ]; then { as_root install -m 0600 "$f" "$out" && as_root rm -f "$f"; } || return 1; f=$out; fi
    log "backup: $f"
}
cmd_backups() { as_root sh -c "ls -1t '$DATA/backups'/*.db 2>/dev/null" | while read -r f; do
    printf '%s\t%s\t%s\n' "$(date -r "$f" '+%Y-%m-%d %H:%M' 2>/dev/null)" "$(du -h "$f" 2>/dev/null | cut -f1)" "$f"
done; }

# restore FILE: replace the database with a backup (single server only).
cmd_restore() {
    local f=$1 db kept rc
    in_cluster && die "a cluster member is restored by seeding a new group (docs/runbook.md)"
    case $f in */*) ;; *) as_root test -f "$f" || f=$DATA/backups/$f ;; esac
    as_root test -f "$f" || die "there is no backup $1. 'openfsdctl backups' lists them"
    as_root "$BIN" backup --check "$f" >&2 || die "$f is damaged, or not a database"
    as_root grep -aq password_hash "$f" || die "$f is not a database of openfsd"
    ask_first "Replace the database with $(basename "$f")? Everyone is disconnected, and changes since then are lost."
    db=$(env_or OPENFSD_DB "$DATA/openfsd.db")
    cmd_backup "$DATA/backups/before-restore-$(date +%Y%m%d-%H%M%S).db" || true
    svc stop
    kept=$db.before-restore.$(date +%Y%m%d-%H%M%S)
    root_fn db_replace "$db" "$f" "$kept"
    rc=$?
    [ $rc = 0 ] && log "the database as it was before is kept: $kept"
    svc start
    wait_healthy 90 && return $rc
}

cmd_uninstall() { # [--purge]
    local left='' data=0 purge=0 a
    for a in "$@"; do case $a in --purge) purge=1 ;; --yes | -y) ASSUME_YES=1 ;; *) bad_use "unknown argument: $a" ;; esac; done
    if [ $purge = 1 ]; then ask_first "Remove openfsd with all users, backups and the server's key? There is no way back."; else ask_first "Remove openfsd? Its data stays in $DATA."; fi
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
    as_root systemctl disable --now openfsd-update.timer >/dev/null 2>&1
    if bin_is_ours "$BIN"; then as_root rm -f "$BIN"; elif [ -e "$BIN" ]; then left+="  $BIN: an older server's program"$'\n'; fi
    as_root rm -f "$UPD_SERVICE" "$UPD_TIMER" "$CTL" "$COMPLETION"
    [ "$HAS_SYSTEMD" = 1 ] && as_root systemctl daemon-reload
    if [ $purge = 0 ]; then
        purge_dir "$SHARE" "programs and tools"
        as_root rm -rf "$CACHE"
        log "removed openfsd; its data stays in $DATA and settings in $ETC"
        [ -n "$left" ] && log "left alone, because an older server uses it or may use it:"$'\n'"${left%$'\n'}"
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
    log "removed openfsd and its data"
    [ -n "$left" ] && log "left alone, because an older server uses it or may use it:"$'\n'"${left%$'\n'}"
    return 0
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
@logs
logs [-f] [-n LINES]
What the server wrote: the last 200 lines, oldest first.
  -f, --follow      keep printing new lines (ctrl-c ends it, not the server)
  -n, --lines N     how many lines
@link
link
The join link: your users open it, or paste it into the openfsd client.
@health
health
For monitoring: "healthy" and exit status 0, or what is wrong and 1.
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
set NAME=VALUE... [--no-restart]
Change settings. All values are checked first. Then the server restarts, and
if it does not come up healthy, the old settings are put back.
  --no-restart      only write them: they apply from the next restart
Examples:  openfsdctl set demo_pilots=0
           openfsdctl set v2_max_per_ip=50 backup_interval=1h
@unset
unset NAME... [--no-restart]
Put settings back to their defaults. Restarts the server, like set.
@setup
setup
Ask the questions of the installation again: address, name, website, updates.
@backup
backup [FILE]
Copy the database while the server runs, without FILE into
/var/lib/openfsd/backups. It holds your users and their password hashes: keep
copies on another machine, in a safe place.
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
rollback [--yes]
Go back to the version from before the last update. Asks first; --yes does
not.
@auto-update
auto-update [on|off] [OPTIONS]
Automatic updates: show how they are set, or change it.
  --channel C       stable: releases. beta: release candidates too.
                    dev: every development build
  --window 02-05    only between these hours, this machine's time
  --window any      at any time
  --soak 24         hours to wait after a release is published
  --stagger 30      minutes between the servers of a network
@firewall
firewall
Open the ports this server needs in ufw or firewalld, and list them for a
firewall elsewhere (your hosting company's, for example).
@fleet
fleet COMMAND
Several servers as one network, managed from here over SSH.
  list                  the servers
  status                their health, versions and clients
  add USER@HOST --name N --role R --host ADDRESS [--region G]
      [--cluster-addr IP:PORT]
                        add a server. R: edge, relay, voter, witness, spare
  remove NAME [--yes]   take a server out of the network and stop it. Asks first
  restart               restart them, one at a time
  update [VERSION] [--yes]
                        bring them to VERSION, or to the version of this
                        server, one at a time. Asks first
  set NAME=VALUE...     change settings on all of them
  make-group --id ID --addr IP:PORT SSH2 NAME2 IP2:PORT HOST2
      SSH3 NAME3 IP3:PORT HOST3 [voter|witness]
                        keep the data on three servers; this is the first
  sync                  fetch the newest list of servers and send it to all
  push                  send this server's list to all
SSH needs a key (no password), and root or sudo without a password.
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
  --yes                 no questions: the defaults, and the options below
  --host ADDRESS        the name or address your users connect to
  --server-name NAME    the name they see
  --domain DOMAIN       the website with HTTPS on this domain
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
Remove openfsd from this machine. The database and the settings stay. With
--purge they go too: users, backups and the server's key are gone for good.
Asks first; --yes does not.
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
    local me
    me=$(self_script) || return 0
    have sudo || die "run this as root (sudo is not installed)"
    [ -t 2 ] || sudo -n true 2>/dev/null || die "this needs root: sudo openfsdctl $*"
    exec sudo -- "$me" "$@"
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
    die "there is no setting $1.$n All of them: openfsdctl settings"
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
    for g in Network Limits Performance Health Backups Storage Cluster -; do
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
        [ -n "$w" ] && die "no setting about \"$w\". All of them: openfsdctl settings"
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
    local k v b word
    if [ "${1:-}" = --json ]; then
        cmd_facts | jq -Rn '[inputs | capture("^(?<key>[^=]+)=(?<value>.*)$")] | from_entries
            | with_entries(if .key == "healthy" or .key == "installed" or .key == "systemd" or .key == "witness" then .value = (.value == "1")
                elif .value == "" then .value = null
                elif (.key | test("_(mb|ms|serial|proto|level)$|^(sessions|fsd_clients|compat)$")) then .value = ((.value | tonumber?) // .value) else . end)'
        return
    fi
    no_args "$@"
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
    [ "${F[role]}" = all ] || st_row Role "${F[role]}${F[edge_id]:+ (edge ${F[edge_id]})}"
    [ -z "${F[cluster_id]}" ] || st_row Cluster "${F[cluster_id]}, member ${F[cluster_node]}, $([ "${F[cluster_writable]:-}" = true ] && echo "in order" || echo "cannot write: too few members answer")"
    for k in $(fsd_public_ports); do st_row "Port $k" "open to classic clients: officially unsupported, unencrypted"; done
    v="${F[version]}"
    if [ -n "${F[update_available]}" ]; then v+=", ${C_WARN}${F[update_available]} is out${C_0}: sudo openfsdctl update"
    elif [ "${F[update_kind]}" = newest ]; then
        v+=", the newest release"
        k=$(epoch "${F[last_check]}") && [ $(($(now) - k)) -gt 172800 ] && v+=" when it last looked, $(when "$k")"
    fi
    st_row Version "$v"
    st_row Updates "$([ "${F[auto_update]}" = on ] && echo "automatic (${F[channel]})" || echo "by hand; automatic: sudo openfsdctl auto-update on")"
    case ${F[update_kind]}:${F[update_status]} in new:* | newest:* | updated:* | undone:* | :*) ;; *) st_row "" "${F[update_status]}" ;; esac
    [ -z "${F[update_undone]}" ] || st_row Undone "${F[update_undone]}" "$C_WARN"
    b=$(cmd_backups | head -n1)
    if [ -n "$b" ]; then st_row Backup "newest from ${b%%$'\t'*}"; else st_row Backup "${C_WARN}none yet${C_0}: sudo openfsdctl backup"; fi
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
  firewall  key  bundle  cluster  health  version  completion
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
    local i
    logo_lines
    UI_TITLE=''
    UI_BODY=("")
    for i in "${LOGO[@]}"; do UI_BODY+=("  ${C_ACC}${C_B}${i}${C_0}"); done
    UI_BODY+=("" "  ${C_B}Welcome.${C_0} This sets up an openfsd server on this machine: a shared"
        "  world for flight simulators and air traffic control clients."
        "" "  A few questions, about two minutes. Nothing changes until you confirm at"
        "  the end, and you can change every answer later: ${C_ACC}sudo openfsdctl${C_0}."
        "" "  ${C_D}Installed: openfsd $(bin_version) on ${OS_NAME} (${ARCH})${C_0}")
    UI_HINT="⏎ start  esc quit"
    ui_draw
    while ui_key; do
        case $KEY in enter | space | right) return 0 ;; esc | q) return 1 ;; esac
    done
}

v_name() { case $1 in "") echo "give it a name"; return 1 ;; *:* | *$'\n'*) echo "no colons"; return 1 ;; esac; [ ${#1} -le 63 ] || { echo "63 characters at most"; return 1; }; }
v_host() { case $1 in "" | *[!A-Za-z0-9.:\[\]-]*) echo "a host name or IP address"; return 1 ;; esac; }
v_pw() { [ ${#1} -ge 8 ] && [ ${#1} -le 72 ] || { echo "8 to 72 characters"; return 1; }; }
v_pw_opt() { [ -z "$1" ] || v_pw "$1"; }
v_domain() {
    case $1 in "" | *[!A-Za-z0-9.-]* | *.) echo "a domain name such as fsd.example.org"; return 1 ;; esac
    case $1 in *.*) return 0 ;; esac
    echo "a full domain name such as fsd.example.org"
    return 1
}

# Answers not given yet get their defaults: the older server's own, when one
# is replaced (W_MIGRATE: its index in LG), else this machine's.
fsd_port_list() { printf '%s' "$W_FSD" | sed 's/[^,]*://g; s/,/, /g'; }
wiz_where() { # N: where that server's data is, for people
    case ${LG["$1|src"]} in
    postgres) printf 'its PostgreSQL database' ;;
    mysql) printf 'its MySQL database' ;;
    *) printf '%s' "${LG["$1|db"]:-its container}" ;;
    esac
}
wiz_move_text() { # what was found, and what the new server will do with it
    local n=$W_MIGRATE new fwk
    printf 'Found: %s, with %s account%s.\n' "${LG["$n|title"]}" "${LG["$n|accounts"]}" "$([ "${LG["$n|accounts"]}" = 1 ] || echo s)"
    if [ "${LG["$n|src"]}" = mysql ]; then
        echo "Kept: every account. Its FSD password now opens the website too."
    else
        echo "Kept: every account with its number, password and rating, and the settings."
    fi
    printf 'Server name: %s%s\n' "$W_NAME" "$([ -n "${LG["$n|ident"]:-}" ] || echo " (the old server had none)")"
    printf 'Address: %s%s, website %s\n' "$W_HOST" "$([ -n "${LG["$n|host"]:-}" ] || echo " (this machine's: the old server had none set)")" "$(web_url)"
    if [ "$W_LEGACY" = 1 ]; then
        echo "Clients: port $(fsd_port_list) stays open, so nobody is cut off today. Connecting there is officially unsupported (unencrypted, and may go away in any release): move people to the openfsd client, then close it."
    else
        echo "Clients: encrypted only. The clients people have now CANNOT connect any more."
    fi
    new=", encryption (UDP 6810)"
    [ "$W_BACKUPS" = 1 ] && new+=", a backup every 6 hours"
    [ "$W_AUTOUPD" = 1 ] && new+=", automatic updates"
    fwk=$(fw_kind)
    [ "$W_FIREWALL" = 1 ] && [ "$fwk" != none ] && new+=", its ports opened in $fwk"
    [ "$W_HTTPS" = caddy ] && new+=", HTTPS for $W_DOMAIN with a free certificate"
    echo "New: ${new#, }."
}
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
        # its users' clients connect to 6809 and to the website's address: both stay as they are
        W_LEGACY=${W_LEGACY:-1}
        W_WEB=${W_WEB:-${LG["$n|web"]:-:8000}}
        W_FSD=${W_FSD:-${LG["$n|fsd"]:-0.0.0.0:6809}}
        W_IDLE=${W_IDLE:-${LG["$n|idle"]:-}}
    fi
    W_NAME=${W_NAME:-$(conf_or SERVER_NAME "$(hostname -s | tr '[:lower:]' '[:upper:]')")}
    W_LOCATION=${W_LOCATION:-$(conf_or LOCATION "")}
    W_HOST=${W_HOST:-$(env_or OPENFSD_V2_PUBLIC_HOST "$pub")}
    if [ -n "$(fsd_public_ports)" ]; then
        W_LEGACY=${W_LEGACY:-1} W_FSD=${W_FSD:-$(env_get OPENFSD_FSD_LEGACY)}
    fi
    if [ "$(conf_or HTTPS none)" = caddy ] && [ -z "${W_HTTPS:-}" ]; then W_HTTPS=caddy W_DOMAIN=${W_DOMAIN:-$(conf_or DOMAIN "")}; fi
    if [ -z "${W_WEB:-}" ]; then
        W_WEB=$(http_addr)
        case $W_WEB in 127.0.0.1:*) [ "${W_HTTPS:-}" = caddy ] && W_WEB=:${W_WEB##*:} ;; '') W_WEB=:8000 ;; esac
    fi
    W_LEGACY=${W_LEGACY:-0} W_BACKUPS=${W_BACKUPS:-1} W_FIREWALL=${W_FIREWALL:-1} W_AUTOUPD=${W_AUTOUPD:-1}
    W_DEMO=${W_DEMO:-0} W_HTTPS=${W_HTTPS:-none} W_DOMAIN=${W_DOMAIN:-} W_ADMIN_PW=${W_ADMIN_PW:-}
    W_FSD=${W_FSD:-0.0.0.0:6809} W_IDLE=${W_IDLE:-}
}
# The website's address as people type it
web_url() {
    case $W_HTTPS in
    caddy) printf 'https://%s' "$W_DOMAIN" ;;
    keep) printf '%s' "${LG["$W_MIGRATE|url"]:-http://$W_HOST:${W_WEB##*:}}" ;;
    *) printf 'http://%s:%s' "$W_HOST" "${W_WEB##*:}" ;;
    esac
}
went_back() { as_root test -f "$OLDD/parts.done" && ! as_root test -f "$OLDD/parts"; } # legacy-rollback was the last thing done
own_db_exists() { as_root test -f "$(env_or OPENFSD_DB "$DATA/openfsd.db")" && ! places_taken; }

# The questions. Results in W_* variables; status 1 when the user quits. An older server on this machine has
# answered them already: then there is one screen, and the questions only for who wants to change something.
wizard() { # [welcome]
    local step=1 total=6 pub dns ans n picked=''
    local g_name=${W_NAME:-} g_host=${W_HOST:-} g_loc=${W_LOCATION:-} g_legacy=${W_LEGACY:-} g_https=${W_HTTPS:-} g_domain=${W_DOMAIN:-}
    local -a old=()
    W_MIGRATE=''
    busy "Looking at this machine…"
    pub=$(public_ip)
    legacy_scan
    for ((n = 0; n < LG_N; n++)); do [ "${LG["$n|src"]}" = none ] || old+=("$n"); done
    if [ -n "${W_MIGRATE_ARG:-}" ]; then
        legacy_pick "$W_MIGRATE_ARG" || { ui_msg "No old database there" "$W_MIGRATE_ARG is not a file. Give --migrate the path of the older server's openfsd.db, or nothing: an older server on this machine is found by itself." err; return 1; }
        W_MIGRATE=$REPLY step=move
        legacy_look "$W_MIGRATE" || { ui_msg "Cannot read the old data" "$(tail -n 3 "$RUN_LOG")" err; return 1; }
    elif [ "$LG_N" -gt 0 ] && [ "${W_FRESH:-0}" != 1 ]; then
        step=pick
    elif [ "${1:-}" = welcome ]; then
        wiz_welcome || return 1
    fi
    [ $step = pick ] || wiz_defaults "$pub"
    while :; do
        case $step in [1-9]) UI_STEP="step $step of $total" ;; *) UI_STEP='' ;; esac
        case $step in
        pick)
            if [ -z "$picked" ] && [ ${#old[@]} = 1 ] && { ! own_db_exists || went_back; }; then
                REPLY_KEY=${old[0]} # no choice to make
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
                n=''
                [ ${#old[@]} = 0 ] && n=none
                if ! ui_menu "An older openfsd server is on this machine" "Its users can go on with the new server as they are." "$n"; then
                    [ -n "$W_MIGRATE" ] || return 1
                    step=move
                    continue
                fi
            fi
            picked=1
            case $REPLY_KEY in
            none?*)
                ui_msg "Nothing to bring over" "That server kept its accounts in memory only: they are gone when it stops. Start fresh, and stop it yourself first, because both use the same ports."
                continue
                ;;
            esac
            W_NAME=$g_name W_HOST=$g_host W_LOCATION=$g_loc W_LEGACY=$g_legacy W_HTTPS=$g_https W_DOMAIN=$g_domain W_WEB='' W_FSD='' W_IDLE=''
            W_MIGRATE='' step=1
            case $REPLY_KEY in
            own | none) ;;
            *)
                busy "Reading the old server's accounts…"
                if ! legacy_look "$REPLY_KEY"; then
                    ui_msg "Cannot read the old data" "Nothing was changed. $(tail -n 3 "$RUN_LOG")" err
                    step=pick
                    continue
                fi
                W_MIGRATE=$REPLY_KEY step=move
                ;;
            esac
            wiz_defaults "$pub"
            ;;
        move)
            menu_reset
            n=''
            [ "${LG["$W_MIGRATE|active"]}" = 1 ] && n="The old server is stopped for less than a minute, not deleted, and started again if anything fails. "
            menu_add go "Move over now" "${n}You can go back to it later."
            menu_add change "Change something first" "Name, address, HTTPS, ports, backups and updates, one question at a time."
            if [ -z "${W_MIGRATE_ARG:-}" ]; then menu_add other "Something else" "Start fresh, or use another server's accounts."; fi
            menu_add quit "Quit" "The old server goes on as it is."
            ui_menu "Move your server to the new openfsd" "$(wiz_move_text)" go || return 1
            case $REPLY_KEY in go) return 0 ;; change) step=1 ;; other) step=pick ;; quit) return 1 ;; esac
            ;;
        1)
            if ui_input "Name your server" "Shown to pilots and controllers in their clients and on the website (for example EUROPE or VIRTUAL-OPS)." "$W_NAME" "" v_name; then
                W_NAME=$REPLY
                step=2
            else
                if [ -n "$W_MIGRATE" ]; then step=move; elif [ -n "$picked" ]; then step=pick; else return 1; fi
            fi
            ;;
        2)
            menu_reset
            if [ -n "$W_MIGRATE" ] && [ -n "${LG["$W_MIGRATE|host"]:-}" ]; then
                menu_add keep "Keep the address it has: ${LG["$W_MIGRATE|host"]}" "Nobody has to change anything. The website stays at $(W_HTTPS=keep W_HOST=${LG["$W_MIGRATE|host"]} web_url)."
            fi
            menu_add domain "I have a domain name for it" "Recommended: for example fsd.example.org, pointed at this server's address ($pub). The website gets a free HTTPS certificate."
            menu_add ip "Use the address $pub" "Clients connect to this IP address; the website is plain http on port ${W_WEB##*:}."
            menu_add other "Type another address" "A name or address of your own (a LAN address for a server at home, a DNS name you manage elsewhere)."
            local def=ip
            [ -n "$W_DOMAIN" ] && def=domain
            [ "$W_HTTPS" = keep ] && def=keep
            if ! ui_menu "How will people reach this server?" "Clients connect to it by a name or an IP address. It becomes part of the join link users paste into their client." "$def"; then step=1; continue; fi
            case $REPLY_KEY in
            keep) W_HOST=${LG["$W_MIGRATE|host"]} W_DOMAIN='' W_HTTPS=keep ;;
            domain)
                ui_input "Your domain name" "Point an A record for it at $pub first (it can be done now; the certificate is requested once the server starts)." "${W_DOMAIN:-}" "" v_domain || continue
                W_DOMAIN=$REPLY W_HOST=$REPLY
                dns=$(resolve_host "$W_DOMAIN")
                if [ -n "$dns" ] && [ "$dns" != "$pub" ]; then
                    ui_confirm "That name points elsewhere" "$W_DOMAIN resolves to $dns, not to this server ($pub). Clients would not reach it until DNS is changed. Use it anyway?" no "Use it anyway" "Choose again" || continue
                elif [ -z "$dns" ]; then
                    ui_confirm "That name does not resolve yet" "$W_DOMAIN has no address yet. Fine if you are about to create the DNS record; HTTPS starts working once it points here. Go on?" yes "Go on" "Choose again" || continue
                fi
                menu_reset
                menu_add caddy "Yes, set up HTTPS (recommended)" "Installs Caddy, which gets and renews a free certificate. The website is then at https://$W_DOMAIN (ports 80 and 443).$([ -n "$W_MIGRATE" ] && echo " Port ${W_WEB##*:} stays open too: your users' clients may be set to it.")"
                menu_add none "No, plain http on port ${W_WEB##*:}" "Or put your own reverse proxy in front later."
                ui_menu "Secure the website with HTTPS?" "Passwords are typed on the website; HTTPS keeps them private." "$([ "$W_HTTPS" = caddy ] || [ -z "${W_HTTPS_ASKED:-}" ] && echo caddy || echo none)" || continue
                W_HTTPS=$REPLY_KEY W_HTTPS_ASKED=1
                ;;
            ip) W_DOMAIN='' W_HTTPS=none W_HOST=$pub ;;
            other)
                ui_input "The address clients use" "A host name or IP address." "$W_HOST" "" v_host || continue
                W_HOST=$REPLY W_DOMAIN='' W_HTTPS=none
                ;;
            esac
            step=3
            ;;
        3)
            menu_reset
            menu_add 0 "Encrypted only (recommended)" "Pilots and controllers use the openfsd client: everything is encrypted, and their sessions survive restarts and network changes."
            menu_add 1 "Also let classic clients connect directly (officially unsupported)" "Opens port ${W_FSD##*:} to the network. Unencrypted: anyone on the way can read passwords. There is no help with it, and it may go away in any release."
            if [ -n "$W_MIGRATE" ]; then
                # the other way round: closing it cuts off everyone the old server has
                menu_reset
                menu_add 1 "Keep the old port open for now" "Port $(fsd_port_list) stays open so that nobody is cut off today. Connecting that way is officially unsupported: it is unencrypted and may go away in any release. Move people to the openfsd client, then close it: sudo openfsdctl set OPENFSD_FSD_LEGACY=127.0.0.1:6809"
                menu_add 0 "Encrypted only" "The clients your users have now cannot connect any more until each of them has changed over."
                ans="Your old server's users connect directly."
            else
                ans="You can change this later."
            fi
            ui_menu "How should clients connect?" "$ans" "$W_LEGACY" || { step=2; continue; }
            W_LEGACY=$REPLY_KEY
            step=4
            ;;
        4)
            if [ -n "$W_MIGRATE" ]; then step=5; continue; fi
            ui_input "Administrator password" "You sign in as CID 1 on the website to manage users and settings. Choose a password (8 or more characters), or leave it empty to get a random one shown at the end." "$W_ADMIN_PW" secret v_pw_opt || { step=3; continue; }
            W_ADMIN_PW=$REPLY
            if [ -n "$W_ADMIN_PW" ]; then
                ui_input "Administrator password, again" "To be sure it was typed right." "" secret || continue
                if [ "$REPLY" != "$W_ADMIN_PW" ]; then ui_msg "Passwords differ" "The two passwords were not the same. Try again." err; continue; fi
            fi
            step=5
            ;;
        5)
            menu_reset
            M_CHECKMODE=1
            local fwk
            fwk=$(fw_kind)
            menu_tick backups "Automatic backups" "A copy of the database every 6 hours, the newest 12 kept (in $DATA/backups)." "$W_BACKUPS"
            menu_tick autoupd "Automatic updates" "Checks GitHub for new releases every hour and installs one a day after it is published; a release that does not start cleanly is rolled back by itself." "$W_AUTOUPD"
            if [ "$fwk" != none ]; then
                menu_tick firewall "Open the firewall ports ($fwk)" "Opens the ports openfsd needs in this machine's firewall. Cloud firewalls (security groups) are yours to open." "$W_FIREWALL"
            fi
            menu_tick demo "Demo traffic" "20 simulated aircraft fly around Dublin Airport, so you can see it all working. Turn it off later in Configuration." "$([ "$W_DEMO" != 0 ] && echo 1 || echo 0)"
            ui_menu "Extras" "Space turns an item on or off." || { step=4; [ -n "$W_MIGRATE" ] && step=3; continue; }
            local i
            W_DEMO=0
            for i in "${!M_KEYS[@]}"; do
                case ${M_KEYS[$i]} in
                backups) W_BACKUPS=${M_CHECK[$i]} ;;
                autoupd) W_AUTOUPD=${M_CHECK[$i]} ;;
                firewall) W_FIREWALL=${M_CHECK[$i]} ;;
                demo) [ "${M_CHECK[$i]}" = 1 ] && W_DEMO=20 ;;
                esac
            done
            [ "$fwk" = none ] && W_FIREWALL=0
            step=6
            ;;
        6)
            menu_reset
            menu_add go "Install and start" ""
            menu_add back "Go back" ""
            menu_add quit "Quit without changing anything" ""
            local summary
            summary="Server name: $W_NAME"$'\n'"Address: $W_HOST"$'\n'"Website: $(web_url)"
            summary+=$'\n'"Clients: $([ "$W_LEGACY" = 1 ] && echo "encrypted (UDP 6810), and the old FSD port ($W_FSD: officially unsupported, unencrypted)" || echo "encrypted (UDP 6810)")"
            [ -n "$W_MIGRATE" ] && summary+=$'\n'"Accounts: all ${LG["$W_MIGRATE|accounts"]} of the old server, which is $([ "${LG["$W_MIGRATE|active"]}" = 1 ] && echo "stopped for the change (under a minute), started again if anything fails, and ")not deleted"
            [ -z "$W_MIGRATE" ] && summary+=$'\n'"Administrator: CID 1, $([ -n "$W_ADMIN_PW" ] && echo "the password you chose" || echo "a random password shown at the end")"
            summary+=$'\n'"Backups $([ "$W_BACKUPS" = 1 ] && echo on || echo off), updates $([ "$W_AUTOUPD" = 1 ] && echo automatic || echo manual), firewall $([ "$W_FIREWALL" = 1 ] && echo opened || echo "not changed"), demo traffic $([ "$W_DEMO" != 0 ] && echo on || echo off)"
            ui_menu "Ready" "$summary" go || { step=5; continue; }
            case $REPLY_KEY in go) UI_STEP=''; return 0 ;; back) step=5 ;; quit) return 1 ;; esac
            ;;
        esac
    done
}

# setup_apply: carry out W_* (steps). When an older server is replaced, everything that can go wrong is tried while
# it still runs, and whatever goes wrong after that brings it back.
setup_apply() {
    run_dir
    rm -f "$RUN/old-stopped"
    trap 'exit 130' PIPE # so that the EXIT trap puts things back when nobody reads our output any more
    steps_reset
    if [ -n "$W_MIGRATE" ]; then
        step_add "Try the move with a copy of the old server's data" sa_old_try "$W_MIGRATE"
        step_add "Check that the ports are free" ports_free "$W_MIGRATE"
        step_add "Stop the old server (it is not deleted)" root_fn legacy_stop "$W_MIGRATE"
        step_add "Bring over its accounts and settings" sa_old_import "$W_MIGRATE"
    else
        step_add "Check that the ports are free" ports_free
        [ -d "$SHARE/staged" ] && step_add "Put the new server in place" root_fn legacy_take_places
    fi
    step_add "Write the settings" sa_settings
    [ "$W_FIREWALL" = 1 ] && step_add "Open the firewall" cmd_firewall
    step_add "Start openfsd" sa_start
    if [ -n "$W_MIGRATE" ]; then
        step_add "Check that it answers" sa_answers
        step_add "Keep the old server from starting again" sa_old_retire
    else
        step_add "Name the server and secure the administrator" sa_server_settings
    fi
    [ -z "$W_MIGRATE" ] && [ -d "$SHARE/staged" ] && step_add "Finish" root_fn legacy_retire
    [ "$W_HTTPS" = caddy ] && step_add "Set up HTTPS for $W_DOMAIN" sa_https
    if steps_run "Setting up" "openfsd $(bin_version) on $(hostname)"; then return 0; fi
    move_failed
    return 1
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
    case $W_HTTPS in caddy) url=https://$W_DOMAIN ;; keep) url=${LG["$n|url"]:-} ;; esac
    printf 'API_SERVER_BASE_URL=%s\0' "$url" # empty: taken from each request
    v=${LG["$n|motd"]:-} # version 0.1 had it in its environment
    [ -z "$v" ] || printf 'WELCOME_MESSAGE=%s\0' "$v"
}
sa_old_import() {
    local -a ch
    mapfile -d '' -t ch < <(old_changes "$1")
    root_fn legacy_import "$1" "${ch[@]}"
}
sa_old_retire() { root_fn legacy_retire; }
# The new server greets classic clients, and has the old accounts: what the old one's users need.
sa_answers() {
    local a i
    [ "$W_LEGACY" = 1 ] || return 0
    for a in ${W_FSD//,/ }; do
        for ((i = 0; i < 20; i++)); do fsd_answers "$a" && break; sleep 0.5; done
        fsd_answers "$a" || { log "no FSD server answers on $a"; return 1; }
    done
}
# A certificate can wait (DNS, port 80); the server cannot: without one it stays reachable over http.
sa_https() {
    caddy_setup "$W_DOMAIN" && return 0
    log "HTTPS for $W_DOMAIN is not set up; the website is at http://$W_HOST:${W_WEB##*:} until it is (sudo openfsdctl setup)"
    : >"$RUN/https-failed"
    if [ "$(http_addr)" = "127.0.0.1:${W_WEB##*:}" ]; then
        cfg_set OPENFSD_HTTP_ADDR ":${W_WEB##*:}"
        svc restart && wait_healthy 120
    fi
    as_root_kv set "$CONF" HTTPS none
    return 3
}
sa_settings() {
    local web=$W_WEB fsd=127.0.0.1:6809 low='' p
    root_fn keep_files "$ENVF" "$CONF" "$DROPIN_DIR/20-low-ports.conf" || return 1
    at settings || return 1
    cfg_begin
    cfg_set OPENFSD_V2_PUBLIC_HOST "$W_HOST" || return 1
    # behind Caddy only this machine needs it, except for clients that are set to the old address
    [ -z "$W_MIGRATE" ] || as_root_kv set "$CONF" MOVED 1
    [ "$W_HTTPS" = caddy ] && [ "$(conf_or MOVED 0)" = 0 ] && web=127.0.0.1:${W_WEB##*:}
    if [ "$web" = :8000 ]; then cfg_unset OPENFSD_HTTP_ADDR; else cfg_set OPENFSD_HTTP_ADDR "$web" || return 1; fi
    # a reverse proxy on this machine: Caddy, or the operator's own in front of the old server
    case $W_HTTPS:$web:$([ "$W_HTTPS" = keep ] && web_url) in
    caddy:* | *:127.0.0.1:* | keep:*:https://*) cfg_set OPENFSD_TRUSTED_PROXY 127.0.0.1 ;;
    *) cfg_unset OPENFSD_TRUSTED_PROXY ;;
    esac
    if [ "$W_LEGACY" = 1 ]; then
        fsd=$W_FSD
        cfg_set OPENFSD_FSD_LEGACY "$fsd" || return 1
    elif [ -n "$W_MIGRATE" ]; then
        cfg_set OPENFSD_FSD_LEGACY "$fsd" || return 1 # said outright: with old accounts the server's own default is open
    else
        cfg_unset OPENFSD_FSD_LEGACY
    fi
    case $W_IDLE in '' | *[!0-9]*) ;; *) cfg_set OPENFSD_FSD_IDLE_TIMEOUT "$([ "$W_IDLE" -lt 30 ] && echo 30 || echo "$W_IDLE")s" ;; esac
    for p in $web ${fsd//,/ }; do [ "${p##*:}" -lt 1024 ] 2>/dev/null && low=1; done
    low_ports "$low"
    if [ "$W_BACKUPS" = 1 ]; then cfg_unset OPENFSD_BACKUP_INTERVAL; else cfg_set OPENFSD_BACKUP_INTERVAL off; fi
    if [ "$W_DEMO" != 0 ]; then cfg_set OPENFSD_DEMO_PILOTS "$W_DEMO"; else cfg_unset OPENFSD_DEMO_PILOTS; fi
    as_root_kv set "$CONF" SERVER_NAME "$W_NAME"
    as_root_kv set "$CONF" HTTPS "$([ "$W_HTTPS" = caddy ] && echo caddy || echo none)"
    as_root_kv set "$CONF" DOMAIN "$W_DOMAIN"
    as_root_kv set "$CONF" AUTO_UPDATE "$([ "$W_AUTOUPD" = 1 ] && echo on || echo off)"
    [ -z "${I_CHANNEL:-}" ] || as_root_kv set "$CONF" CHANNEL "$I_CHANNEL"
    [ -f "$ETC/node-name" ] || hostname -s | as_root tee "$ETC/node-name" >/dev/null
    return 0
}
# The service user may only listen below 1024 when the unit allows it (an old server on port 80 did, as root).
low_ports() {
    local f=$DROPIN_DIR/20-low-ports.conf
    [ "$HAS_SYSTEMD" = 1 ] || return 0
    if [ -n "$1" ]; then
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
    svc restart
    wait_healthy 120
}
sa_server_settings() {
    local pw url kv
    pw=$(first_admin_password)
    if [ -z "$pw" ]; then
        log "no first-start password in the journal (the server already had users): skipping"
        return 3
    fi
    API_NODE=''
    api_login 1 "$pw" || { log "cannot sign in as CID 1: $(api_err)"; return 1; }
    url=''
    if [ "$W_HTTPS" = caddy ]; then url="https://$W_DOMAIN"; fi
    kv=$(jq -cn --arg n "$W_NAME" --arg h "$W_HOST" --arg u "$url" --arg l "$W_LOCATION" \
        '{key_value_pairs: ([{key:"FSD_SERVER_IDENT",value:$n},{key:"FSD_SERVER_HOSTNAME",value:$h},{key:"API_SERVER_BASE_URL",value:$u}] + (if $l != "" then [{key:"FSD_SERVER_LOCATION",value:$l}] else [] end))}')
    api POST /api/v1/config/update "$kv" || { log "settings: $(api_err)"; return 1; }
    if [ -n "$W_ADMIN_PW" ]; then
        api PATCH /api/v1/user/update "$(jq -cn --arg p "$W_ADMIN_PW" '{cid:1,password:$p}')" || { log "password: $(api_err)"; return 1; }
        printf 'chosen' >"$RUN/admin_pw"
    else
        printf '%s' "$pw" >"$RUN/admin_pw"
    fi
    chmod 600 "$RUN/admin_pw"
}

# The summary after setup, on screen and printed afterwards (it outlives
# the full-screen view).
moved_passwords() {
    if [ "${LG["$W_MIGRATE|src"]}" = mysql ]; then # version 0.1; the new server has one password an account
        echo "all ${LG["$W_MIGRATE|accounts"]} accounts came over. Of the two passwords version 0.1 had, the FSD one (in people's clients) now works everywhere, on the website too"
    else
        echo "as before: all ${LG["$W_MIGRATE|accounts"]} accounts came over with their passwords"
    fi
}
setup_summary_text() {
    local web link pw ports p
    web=$(web_url)
    [ -e "$RUN/https-failed" ] && web="http://$W_HOST:${W_WEB##*:}"
    link=$(join_link)
    pw=$(cat "$RUN/admin_pw" 2>/dev/null)
    ports=''
    for p in $(fw_ports); do ports="$ports $p"; done
    printf '%s\n' "${C_OK}${G_OK}${C_0} ${C_B}Your server is running.${C_0}" ""
    printf '  %-16s %s\n' "Website" "${C_ACC}$web${C_0}"
    [ -e "$RUN/https-failed" ] && printf '  %-16s %s\n' "" "${C_WARN}no HTTPS yet: $W_DOMAIN must point here and port 80 be open; then: sudo openfsdctl setup${C_0}"
    if [ -n "$W_MIGRATE" ]; then
        printf '  %-16s %s\n' "Sign in" "$(moved_passwords)"
    elif [ "$pw" = chosen ]; then
        printf '  %-16s %s\n' "Sign in" "CID 1 with the password you chose"
    elif [ -n "$pw" ]; then
        printf '  %-16s %s\n' "Sign in" "CID 1, password ${C_B}$pw${C_0}  (shown once: change it under Account)"
    fi
    printf '  %-16s %s\n' "Join link" "${C_B}${link:-starting…}${C_0}"
    printf '  %-16s %s\n' "" "${C_D}users paste this into the openfsd client${C_0}"
    if [ "$W_LEGACY" = 1 ]; then
        printf '  %-16s %s\n' "Old FSD port" "$(fsd_port_list) $([ -n "$W_MIGRATE" ] && echo "stays open, so nobody is cut off today" || echo "is open to the network")" \
            "" "${C_WARN}Connecting there is officially unsupported${C_0}: it is unencrypted, there is no" \
            "" "help with it, and it may go away in any release. Move your users to the" \
            "" "openfsd client, then close it:" \
            "" "${C_ACC}sudo openfsdctl set OPENFSD_FSD_LEGACY=127.0.0.1:6809${C_0}"
    fi
    printf '  %-16s %s\n' "Open ports" "${ports# }"
    printf '  %-16s %s\n' "" "${C_D}also in your cloud provider's firewall, if it has one${C_0}"
    [ -n "$W_MIGRATE" ] && [ -f "$OLDD/parts" ] && printf '  %-16s %s\n' "The old server" "is stopped, with its data as it was. Back to it: ${C_ACC}sudo openfsdctl legacy-rollback${C_0}"
    if [ -n "$W_MIGRATE" ] && [ "${LG["$W_MIGRATE|src"]}" = mysql ]; then # on one line, to copy
        printf '\n  %s\n\n%s\n' "${C_WARN}Tell your members${C_0}, whose separate website password no longer works. For example:" \
            "Our server was updated. On its website, please sign in with your CID and the password you use in your pilot or controller client. The separate website password no longer works. Nothing else changes for you."
    fi
    printf '\n  %s\n' "Manage it any time with ${C_ACC}sudo openfsdctl${C_0}."
}

cmd_setup() { # the interactive setup on an installed node
    ui_start || die "the setup needs a terminal; see openfsdctl help for flags"
    run_dir
    if ! root_fn legacy_settle >"$RUN/settle" 2>&1; then ui_stop; cat "$RUN/settle"; return 1; fi
    if ! wizard welcome; then ui_stop; echo "Nothing was changed."; return 1; fi
    log_start
    if setup_apply; then
        ui_stop
        setup_summary_text
    else
        ui_stop
        echo "Setup stopped at a step that failed. Details: $RUN_LOG"
        echo "Fix the cause and run: sudo openfsdctl setup"
        return 1
    fi
}

# ----------------------------------------------------------------------------
# The console
# ----------------------------------------------------------------------------

# While classic clients can connect from the network: one line for the console's first screen
old_port_note() {
    local ports n
    ports=$(fsd_public_ports | paste -sd, -)
    [ -n "$ports" ] || return 0
    n=$(curl -s -m 2 -H @<(printf 'Authorization: Bearer %s\n' "$(env_or OPENFSD_METRICS_TOKEN "")") "$(http_base)/metrics" 2>/dev/null | sed -n 's/^openfsd_fsd_connections \([0-9]*\).*/\1/p')
    printf 'Port %s is open to classic clients%s. That is officially unsupported: unencrypted, and it may go away in any release. Close it: %s' \
        "$ports" "${n:+ ($n connected now)}" "sudo openfsdctl set OPENFSD_FSD_LEGACY=127.0.0.1:6809"
}
hdr_refresh() {
    local net me st
    net=$(fleet_network)
    me=$(fleet_self)
    HDR_CONTEXT="${net:+$net · }${me:-$(hostname -s)}"
    if health; then st="${C_OK}${G_DOT} running${C_0}"; else st="${C_ERR}${G_DOT} ${HEALTH:0:30}${C_0}"; fi
    HDR_STATUS="$st  ${C_D}$(bin_version)${C_0}"
}

# Sign in for the API screens (once per console session).
need_api() {
    [ -n "$API_TOKEN" ] && return 0
    local cid
    ui_input "Sign in" "The users, clients and settings screens act as an administrator or supervisor on the website. Your CID:" "${API_CID:-1}" "" || return 1
    cid=$REPLY
    case $cid in "" | *[!0-9]*) ui_msg "Sign in" "A CID is a number." err; return 1 ;; esac
    ui_input "Sign in" "Password for CID $cid:" "" secret || return 1
    if ! api_login "$cid" "$REPLY"; then
        ui_msg "Sign in failed" "$(api_err)" err
        return 1
    fi
}

busy() { # MESSAGE: a one-line "working" screen
    UI_TITLE=${UI_TITLE:-}
    UI_BODY=("" "  ${C_ACC}${G_SPIN[0]}${C_0} $1")
    UI_HINT=''
    ui_draw
}

# ---- overview ----------------------------------------------------------------

scr_overview_build() {
    local k v n=0 j
    VIEW_LINES=()
    local -A F=()
    while IFS='=' read -r k v; do F[$k]=$v; done < <(cmd_facts 2>/dev/null)
    VIEW_LINES+=("${C_B}This server${C_0}")
    VIEW_LINES+=("  Status        $([ "${F[healthy]:-0}" = 1 ] && echo "${C_OK}${G_DOT} healthy${C_0}" || echo "${C_ERR}${G_DOT} ${F[health]:-down}${C_0}")   since ${F[since]:-?}")
    VIEW_LINES+=("  Version       ${F[version]:-?}$([ -n "${F[previous_version]:-}" ] && echo "   ${C_D}(previous ${F[previous_version]}, kept for rollback)${C_0}")")
    VIEW_LINES+=("  Role          ${F[role]:-all}$([ -n "${F[cluster_id]:-}" ] && echo ", member ${F[cluster_node]} of group ${F[cluster_id]} (leader ${F[cluster_leader]:-?}, $([ "${F[cluster_writable]:-}" = true ] && echo writable || echo read-only))")")
    [ -n "${F[cluster_level]:-}" ] && VIEW_LINES+=("  Level         compatibility level ${F[cluster_level]} (this release supports up to ${F[compat]:-1})")
    [ -n "${F[cluster_halted]:-}" ] && VIEW_LINES+=("                ${C_ERR}${G_DOT} stopped: ${F[cluster_halted]}${C_0}")
    VIEW_LINES+=("  Clients       ${F[fsd_clients]:-0} online   ${C_D}v2 sessions here ${F[sessions]:-0}${C_0}")
    VIEW_LINES+=("  Join link     ${F[join_link]:-?}")
    VIEW_LINES+=("  Machine       ${F[os]:-?}, ${F[arch]:-?}, load ${F[load]:-?}, ${F[mem_free_mb]:-?} MB free, disk ${F[disk_free_mb]:-?} MB free")
    VIEW_LINES+=("  Clock synced  ${F[clock_synced]:-unknown}")
    VIEW_LINES+=("  Updates       ${F[auto_update]:-on} (${F[channel]:-stable})   ${C_D}${F[update_status]:-not checked yet}${C_0}")
    [ -n "${F[update_available]:-}" ] && VIEW_LINES+=("                ${C_WARN}${G_DOT} openfsd ${F[update_available]} is available${C_0} (Updates)")
    n=$(fleet_count 2>/dev/null)
    if [ "${n:-0}" -gt 1 ]; then
        VIEW_LINES+=("" "${C_B}Network${C_0} ($n servers)")
        fleet_refresh
        local name ssh role host
        while IFS=$'\t' read -r name ssh role host _; do
            local h ver cl
            if [ "$(fleet_fact "$name" unreachable)" = 1 ]; then
                h="${C_ERR}${G_DOT} unreachable${C_0}"
            elif [ "$(fleet_fact "$name" healthy)" = 1 ]; then h="${C_OK}${G_DOT} healthy${C_0}"; else h="${C_WARN}${G_DOT} $(fleet_fact "$name" health)${C_0}"; fi
            ver=$(fleet_fact "$name" version)
            cl=$(fleet_fact "$name" fsd_clients)
            VIEW_LINES+=("  $(fit "$name" 16) $(fit "$role" 8) $(fit "$ver" 22) $(fit "${cl:-0} clients" 12) $h")
        done < <(fleet_nodes)
    fi
    j=$(curl -s -m 3 "$(http_base)/api/v1/online" 2>/dev/null)
    if [ -n "$j" ]; then
        VIEW_LINES+=("" "${C_B}Online now${C_0}")
        while IFS='' read -r v; do VIEW_LINES+=("  $v"); done < <(printf '%s' "$j" | jq -r '.clients | group_by(.kind)[] | "\(.[0].kind)s: \(length)"' 2>/dev/null)
    fi
}
scr_overview() { busy "Looking at the servers…"; scr_overview_build; ui_view "Overview" scr_overview_build 10; }

# ---- clients online ------------------------------------------------------------

scr_clients_fill() {
    local j
    menu_reset
    M_REFRESH=scr_clients_fill M_TICK=5
    j=$(API_TOKEN='' api_raw GET /api/v1/online && printf '%s' "$API_BODY")
    M_HEADER=$(printf '%-10s %-8s %-24s %-9s %s' CALLSIGN CID NAME KIND WHERE)
    local cs cid name kind lat lon alt id
    while IFS=$'\x1f' read -r id cs cid name kind lat lon alt; do
        menu_add "$id|$cs" "$(printf '%-10s %-8s %-24s %-9s %s' "$cs" "$cid" "${name:0:24}" "$kind" "$lat,$lon ${alt}ft")"
    done < <(printf '%s' "$j" | jq -r '.clients | sort_by(.callsign)[] | [.id, .callsign, (.cid|tostring), .name, .kind, ((.latitude*100|round)/100|tostring), ((.longitude*100|round)/100|tostring), ((.altitude // 0)|tostring)] | join("\u001f")' 2>/dev/null)
    [ ${#M_KEYS[@]} = 0 ] && menu_add none "Nobody is online."
    return 0
}
scr_clients() {
    local id cs
    while :; do
        scr_clients_fill
        ui_menu "Clients online" "Everyone connected now (refreshes every 5 s). Select one to message or disconnect them." || return 0
        [ "$REPLY_KEY" = none ] && continue
        id=${REPLY_KEY%%|*} cs=${REPLY_KEY#*|}
        menu_reset
        menu_add msg "Send $cs a message"
        menu_add kick "Disconnect $cs"
        menu_add bc "Message everyone"
        ui_menu "$cs" "" msg || continue
        need_api || continue
        case $REPLY_KEY in
        msg)
            ui_input "Message $cs" "Shown to them as a message from the server." "" || continue
            api POST /api/v1/fsdconn/message "$(jq -cn --arg i "$id" --arg t "$REPLY" '{id:$i,text:$t}')" && ui_msg "Sent" "Message sent to $cs." ok || ui_msg "Not sent" "$(api_err)" err
            ;;
        kick)
            ui_input "Disconnect $cs" "The reason they are shown (optional)." "Disconnected by a supervisor" || continue
            api POST /api/v1/fsdconn/kickuser "$(jq -cn --arg i "$id" --arg r "$REPLY" '{id:$i,reason:$r}')" && ui_msg "Disconnected" "$cs was disconnected." ok || ui_msg "Failed" "$(api_err)" err
            ;;
        bc)
            ui_input "Message everyone" "Every client online gets it." "" || continue
            api POST /api/v1/fsdconn/broadcast "$(jq -cn --arg t "$REPLY" '{text:$t}')" && ui_msg "Sent" "Broadcast sent." ok || ui_msg "Not sent" "$(api_err)" err
            ;;
        esac
    done
}

# ---- users -----------------------------------------------------------------------

RATINGS="-1 Inactive,0 Suspended,1 Observer,2 Student 1,3 Student 2,4 Student 3,5 Controller 1,6 Controller 2,7 Controller 3,8 Instructor 1,9 Instructor 2,10 Instructor 3,11 Supervisor,12 Administrator"
rating_name() { local IFS=, r; for r in $RATINGS; do [ "${r%% *}" = "$1" ] && { printf '%s' "${r#* }"; return; }; done; printf '%s' "$1"; }
pick_rating() { # DEFAULT -> REPLY
    local IFS=, r
    menu_reset
    for r in $RATINGS; do menu_add "${r%% *}" "${r#* }"; done
    unset IFS
    ui_menu "Rating" "" "$1" || return 1
    REPLY=$REPLY_KEY
}

scr_users() {
    local q='' page=1 total cid
    need_api || return 0
    while :; do
        busy "Loading users…"
        api GET "/api/v1/users?page=$page&query=$(jq -rn --arg q "$q" '$q|@uri')" || { ui_msg "Users" "$(api_err)" err; return 0; }
        total=$(printf '%s' "$API_BODY" | jq -r '.data.total')
        menu_reset
        menu_add new "+ Create a user"
        menu_add search "Search: ${q:-everyone}"
        [ "$page" -gt 1 ] && menu_add prev "‹ Previous page"
        menu_sep "Users $(((page - 1) * 50 + 1))–$((page * 50 < total ? page * 50 : total)) of $total"
        local c f l r e
        # \x1f, not a tab: read collapses empty tab-separated fields
        while IFS=$'\x1f' read -r c f l r; do
            menu_add "u$c" "$(printf '%-8s %-34s %s' "$c" "${f} ${l}" "$(rating_name "$r")")"
        done < <(printf '%s' "$API_BODY" | jq -r '.data.users[] | [(.cid|tostring), .first_name, .last_name, (.network_rating|tostring)] | join("\u001f")')
        [ $((page * 50)) -lt "$total" ] && menu_add next "Next page ›"
        ui_menu "Users" "" || return 0
        case $REPLY_KEY in
        new) scr_user_create ;;
        search) ui_input "Search users" "A CID prefix, or part of a name or email. Empty lists everyone." "$q" && { q=$REPLY; page=1; } ;;
        prev) page=$((page - 1)) ;;
        next) page=$((page + 1)) ;;
        u*) scr_user "${REPLY_KEY#u}" ;;
        esac
    done
}
scr_user_create() {
    local f l e r p
    ui_input "New user: first name" "" "" || return
    f=$REPLY
    ui_input "New user: last name" "" "" || return
    l=$REPLY
    ui_input "New user: email" "Optional." "" || return
    e=$REPLY
    pick_rating 1 || return
    r=$REPLY
    ui_input "New user: password" "8 to 72 characters. Leave empty for a random one." "" secret v_pw_opt || return
    p=${REPLY:-$(rand_pw)}
    if api POST /api/v1/user/create "$(jq -cn --arg f "$f" --arg l "$l" --arg e "$e" --argjson r "$r" --arg p "$p" '{first_name:$f,last_name:$l,email:$e,network_rating:$r,password:$p}')"; then
        ui_msg "User created" "CID $(printf '%s' "$API_BODY" | jq -r '.data.cid'), password: $p" ok
    else
        ui_msg "Not created" "$(api_err)" err
    fi
}
scr_user() {
    local cid=$1 j
    while :; do
        api POST /api/v1/user/load "{\"cid\":$cid}" || { ui_msg "User $cid" "$(api_err)" err; return; }
        j=$(printf '%s' "$API_BODY" | jq -c '.data')
        menu_reset
        menu_add first "First name: $(jq -r .first_name <<<"$j")"
        menu_add last "Last name: $(jq -r .last_name <<<"$j")"
        menu_add email "Email: $(jq -r .email <<<"$j")"
        menu_add rating "Rating: $(rating_name "$(jq -r .network_rating <<<"$j")")"
        menu_add pilot "Pilot rating: $(jq -r .pilot_rating <<<"$j")"
        menu_add password "Set a new password" "Signs them out everywhere and disconnects their sessions."
        menu_add delete "Delete this user"
        ui_menu "User $cid" "Created $(jq -r .created_at <<<"$j"), changed $(jq -r .updated_at <<<"$j")." || return
        local body=''
        case $REPLY_KEY in
        first) ui_input "First name" "" "$(jq -r .first_name <<<"$j")" && body=$(jq -cn --argjson c "$cid" --arg v "$REPLY" '{cid:$c,first_name:$v}') ;;
        last) ui_input "Last name" "" "$(jq -r .last_name <<<"$j")" && body=$(jq -cn --argjson c "$cid" --arg v "$REPLY" '{cid:$c,last_name:$v}') ;;
        email) ui_input "Email" "" "$(jq -r .email <<<"$j")" && body=$(jq -cn --argjson c "$cid" --arg v "$REPLY" '{cid:$c,email:$v}') ;;
        rating) pick_rating "$(jq -r .network_rating <<<"$j")" && body=$(jq -cn --argjson c "$cid" --argjson v "$REPLY" '{cid:$c,network_rating:$v}') ;;
        pilot) ui_input "Pilot rating" "0 to 255." "$(jq -r .pilot_rating <<<"$j")" && body=$(jq -cn --argjson c "$cid" --argjson v "${REPLY:-0}" '{cid:$c,pilot_rating:$v}') ;;
        password)
            ui_input "New password for $cid" "8 to 72 characters. Leave empty for a random one." "" secret v_pw_opt || continue
            local p=${REPLY:-$(rand_pw)}
            if api PATCH /api/v1/user/update "$(jq -cn --argjson c "$cid" --arg p "$p" '{cid:$c,password:$p}')"; then ui_msg "Password set" "New password for CID $cid: $p" ok; else ui_msg "Not changed" "$(api_err)" err; fi
            continue
            ;;
        delete)
            ui_confirm "Delete CID $cid?" "This removes the account and disconnects its sessions. It cannot be undone (backups still hold it)." no "Delete" "Keep" || continue
            if api DELETE "/api/v1/user/$cid"; then ui_msg "Deleted" "CID $cid was deleted." ok; return; else ui_msg "Not deleted" "$(api_err)" err; fi
            continue
            ;;
        esac
        if [ -n "$body" ]; then api PATCH /api/v1/user/update "$body" || ui_msg "Not saved" "$(api_err)" err; fi
    done
}

# ---- website settings (stored in the database) ----------------------------------

scr_site() {
    need_api || return 0
    local k v label
    while :; do
        api GET /api/v1/config/load || { ui_msg "Server settings" "$(api_err)" err; return; }
        menu_reset
        while IFS=$'\t' read -r k v; do
            case $k in
            FSD_SERVER_IDENT) label="Server name" ;;
            FSD_SERVER_HOSTNAME) label="Public hostname" ;;
            FSD_SERVER_LOCATION) label="Location" ;;
            API_SERVER_BASE_URL) label="Public web URL" ;;
            WELCOME_MESSAGE) label="Welcome message"; v=${v//\\n/ } ;;
            *) label=$k ;;
            esac
            menu_add "$k" "$(printf '%-18s %s' "$label" "$v")"
        done < <(printf '%s' "$API_BODY" | jq -r '.data.key_value_pairs[] | [.key, (.value|gsub("\n";"\\n"))] | @tsv')
        menu_add rotate "Sign everyone out" "Replaces the token signing secret: every web session and FSD token becomes invalid."
        ui_menu "Server settings" "Stored in the database and shared by every server of the network. Changes apply at once." || return
        case $REPLY_KEY in
        rotate)
            ui_confirm "Sign everyone out?" "Everyone has to sign in again, you included." no "Sign everyone out" "Cancel" || continue
            api POST /api/v1/config/resetsecretkey && { API_TOKEN=''; API_REFRESH=''; ui_msg "Done" "Everyone was signed out. Sign in again to go on." ok; return; }
            ui_msg "Failed" "$(api_err)" err
            ;;
        *)
            local cur
            cur=$(printf '%s' "$API_BODY" | jq -r --arg k "$REPLY_KEY" '.data.key_value_pairs[] | select(.key==$k) | .value')
            local help="One line, no colons."
            [ "$REPLY_KEY" = WELCOME_MESSAGE ] && help="Shown to every client that logs in. Write \\n for a new line."
            [ "$REPLY_KEY" = API_SERVER_BASE_URL ] && help="https://... (empty: taken from each request)."
            ui_input "$REPLY_KEY" "$help" "${cur//$'\n'/\\n}" || continue
            v=$REPLY
            [ "$REPLY_KEY" = WELCOME_MESSAGE ] && v=${v//\\n/$'\n'}
            api POST /api/v1/config/update "$(jq -cn --arg k "$REPLY_KEY" --arg v "$v" '{key_value_pairs:[{key:$k,value:$v}]}')" || ui_msg "Not saved" "$(api_err)" err
            ;;
        esac
    done
}

# ---- configuration (the server's environment) -------------------------------------

scr_config() {
    local g k grp t label help cur
    while :; do
        menu_reset
        for g in Network Limits Performance Health Backups Storage Cluster; do
            menu_add "g:$g" "$g"
        done
        menu_add "g:-" "Managed by openfsdctl (read only)"
        menu_add history "History and undo" "Earlier versions of the settings file; put one back."
        ui_menu "Configuration" "Server settings in $ENVF. A change restarts the server (clients resume within seconds) and is undone by itself if the server does not come back healthy." || return
        [ "$REPLY_KEY" = history ] && { scr_config_history; continue; }
        g=${REPLY_KEY#g:}
        while :; do
            menu_reset
            while IFS='|' read -r k grp t label help def; do
                [ "$grp" = "$g" ] || continue
                if cur=$(env_get "$k" 2>/dev/null); then :; else cur="${C_D}default${C_0}"; fi
                [ "$t" = secret ] && [ -n "$cur" ] && [ "$cur" != "${C_D}default${C_0}" ] && cur="••••••"
                menu_add "$k" "$(printf '%-34s' "$label") $cur" "$help ($k)"
            done < <(catalog)
            ui_menu "Configuration › $([ "$g" = - ] && echo managed || echo "$g")" "" || break
            [ "$g" = - ] && { ui_msg "Managed setting" "$REPLY_KEY is set by the Network screens (roles, clusters, edges), so they stay consistent across servers." warn; continue; }
            scr_config_edit "$REPLY_KEY"
        done
    done
}
scr_config_edit() {
    local k=$1 t label help cur
    CFG_KEY=$k
    t=$(cat_field "$k" 3)
    label=$(cat_field "$k" 4)
    help=$(cat_field "$k" 5)
    cur=$(env_get "$k" 2>/dev/null)
    case $t in
    onoff | 01 | enum:*)
        menu_reset
        local opts o
        case $t in onoff) opts=on,off ;; 01) opts=1,0 ;; *) opts=${t#enum:} ;; esac
        local IFS=,
        for o in $opts; do menu_add "$o" "$o"; done
        unset IFS
        menu_add "" "default (remove the setting)"
        ui_menu "$label" "$help" "$cur" || return
        REPLY=$REPLY_KEY
        ;;
    *)
        ui_input "$label" "$help Empty: the default." "$cur" "$([ "$t" = secret ] && echo secret)" v_cfg || return
        ;;
    esac
    [ "$REPLY" = "$cur" ] && return
    scr_apply "Apply $label" cmd_set "$k=$REPLY"
}
# the validator for the setting being edited (CFG_KEY)
v_cfg() { local w; w=$(validate "$CFG_KEY" "$1") || { echo "expected $w"; return 1; }; }

scr_config_history() {
    local f
    menu_reset
    while IFS='' read -r f; do
        menu_add "$f" "$(date -r "$f" '+%Y-%m-%d %H:%M:%S')  $(diff <(grep -v '^#' "$f") <(grep -v '^#' "$ENVF") 2>/dev/null | grep -c '^[<>]') line(s) differ from now"
    done < <(as_root sh -c "ls -1t '$ETC/history'/openfsd.env.* 2>/dev/null" | head -n 30)
    [ ${#M_KEYS[@]} = 0 ] && { ui_msg "History" "No earlier settings yet." ; return; }
    ui_menu "Settings history" "Select a version to see how it differs and put it back." || return
    f=$REPLY_KEY
    mapfile -t VIEW_LINES < <(diff -u "$ENVF" "$f" 2>/dev/null | sed "s/^-/${C_ERR}-/;s/^+/${C_OK}+/;s/\$/${C_0}/")
    ui_view "Now → $(basename "$f")"
    ui_confirm "Put this version back?" "The server restarts with it (and the current one goes to the history)." no "Put it back" "Cancel" || return
    scr_apply "Restore settings" sh_restore_env "$f"
}
sh_restore_env() { cfg_begin; root_fn put_file "$1" "$ENVF" && cfg_commit; }

# scr_apply TITLE CMD...: run a change as one step, show the outcome.
scr_apply() {
    local title=$1
    shift
    steps_reset
    step_add "$title" "$@"
    if steps_run "$title"; then ui_msg "$title" "Done." ok; else :; fi
    hdr_refresh
}

# ---- network (fleet) -----------------------------------------------------------------

v_ssh() { case $1 in *@?* | ?*) case $1 in *" "*) echo "user@host, no spaces"; return 1 ;; esac ;; *) echo "user@host"; return 1 ;; esac; }
v_caddr() { case $1 in [0-9]*.[0-9]*.[0-9]*.[0-9]*:[0-9]*) return 0 ;; esac; echo "a numeric address with port, like 10.0.0.5:$CLUSTER_PORT"; return 1; }

scr_network_fill() {
    local name ssh role host region cnode crole h
    menu_reset
    M_HEADER=$(printf '%-16s %-8s %-22s %-10s %s' SERVER ROLE VERSION CLIENTS STATUS)
    while IFS=$'\t' read -r name ssh role host _ region cnode crole _; do
        if [ "$(fleet_fact "$name" unreachable)" = 1 ]; then h="${C_ERR}${G_DOT} unreachable${C_0}"
        elif [ "$(fleet_fact "$name" healthy)" = 1 ]; then h="${C_OK}${G_DOT} healthy${C_0}"
        else h="${C_WARN}${G_DOT} $(fleet_fact "$name" health)${C_0}"; fi
        [ "$cnode" != - ] && [ "$(fleet_fact "$name" cluster_leader)" = "$cnode" ] && role="$role*"
        menu_add "n:$name" "$(printf '%-16s %-8s %-22s %-10s' "$name" "$role" "$(fleet_fact "$name" version)" "$(fleet_fact "$name" fsd_clients)") $h" \
            "$ssh · $host$([ "$region" != - ] && echo " · region $region")$([ "$cnode" != - ] && echo " · member $cnode ($crole)")"
    done < <(fleet_nodes)
    menu_sep ""
    menu_add add "+ Add a server" "Install openfsd on another machine over SSH and join it to this network as an edge, a relay or a core member."
    fleet_has_cluster || menu_add group "Make the core redundant" "Two more machines (or one and a small witness) join this server in a replicated group, so the network survives losing any one of them. Data is kept."
    menu_add update "Update every server" "A rolling update: one server at a time, each healthy before the next."
    menu_add restart "Restart every server" "Rolling, one at a time."
    menu_add setall "Change a setting everywhere" "One server setting on every server, rolling."
    menu_add sync "Sync the server list" "Take the newest server list from any server and copy it to all."
    return 0
}
scr_network() {
    local me k grp label
    if [ "$(fleet_count)" -lt 1 ]; then
        ui_input "Your network" "Other servers reach this one over SSH to manage it. How do they log in here? (user@address; a user other than root needs passwordless sudo)" "root@$(primary_ip)" "" v_ssh || return
        fleet_ensure_self "$REPLY"
        FLEET_NETWORK=$(conf_or SERVER_NAME openfsd) fleet_push
    fi
    while :; do
        busy "Asking every server how it is…"
        fleet_refresh
        scr_network_fill
        M_REFRESH="fleet_refresh_fill"
        ui_menu "Network" "The servers of this network. The same list is kept on every server, so you can manage it from any of them (or from your own computer with openfsdctl)." || return
        case $REPLY_KEY in
        n:*) scr_node "${REPLY_KEY#n:}" ;;
        add) scr_add_server ;;
        group) scr_make_group ;;
        update) scr_fleet_update ;;
        restart) ui_confirm "Restart every server?" "One at a time; clients resume." no "Restart" "Cancel" && { fleet_restart; ui_msg "Rolling restart" "Finished." ok; } ;;
        setall)
            local k
            menu_reset
            while IFS='|' read -r k grp _ label _; do [ "$grp" != - ] && menu_add "$k" "$label"; done < <(catalog)
            ui_menu "Change a setting everywhere" "" || continue
            k=$REPLY_KEY
            CFG_KEY=$k
            ui_input "$(cat_field "$k" 4)" "$(cat_field "$k" 5) Empty: the default." "" "" v_cfg || continue
            fleet_set_all "$k=$REPLY" && ui_msg "Done" "$k is set on every server." ok
            ;;
        sync) busy "Syncing…"; fleet_sync; fleet_push; ui_msg "Server list" "Every reachable server has serial $(fleet_serial)." ok ;;
        esac
    done
}
fleet_refresh_fill() { fleet_refresh; scr_network_fill; }

scr_node() {
    local n=$1 k v
    while :; do
        menu_reset
        menu_add facts "Details"
        menu_add logs "Logs"
        menu_add restart "Restart"
        menu_add update "Update to $(fleet_version)"
        menu_add rollback "Roll back to $(fleet_fact "$n" previous_version)"
        menu_add backup "Back up now"
        menu_add remove "Remove from the network"
        ui_menu "Network › $n" "$(fleet_fact "$n" os), $(fleet_fact "$n" arch). $(fleet_fact "$n" health)" || return
        case $REPLY_KEY in
        facts)
            VIEW_LINES=()
            while IFS='=' read -r k v; do VIEW_LINES+=("$(printf '%-18s %s' "$k" "$v")"); done < <(node_ctl "$n" facts 2>&1)
            ui_view "$n"
            ;;
        logs) busy "Reading logs…"; mapfile -t VIEW_LINES < <(node_ctl "$n" logs -n 400 2>&1); ui_view "$n › logs" ;;
        restart) scr_apply "Restart $n" node_ctl "$n" restart ;;
        update) scr_apply "Update $n" fs_update_node "$n" "$(fleet_version)" ;;
        rollback) ui_confirm "Roll $n back?" "To the version it ran before ($(fleet_fact "$n" previous_version))." no "Roll back" "Cancel" && scr_apply "Roll back $n" node_ctl "$n" rollback ;;
        backup) scr_apply "Back up $n" node_ctl "$n" backup ;;
        remove)
            ui_confirm "Remove $n?" "It stops serving and leaves the network; its files stay on the machine. Clients on it move to the other servers." no "Remove" "Keep" || continue
            run_dir new
            fleet_remove_node "$n" && { ui_msg "Removed" "$n left the network." ok; return; }
            ;;
        esac
        fleet_refresh
    done
}

scr_add_server() {
    local t name role host region caddr ip
    ui_input "Add a server: SSH" "The new machine (a fresh Linux server is fine), as user@address. This computer must be able to log in there with an SSH key, as root or a user with passwordless sudo." "root@" "" v_ssh || return
    t=$REPLY
    busy "Connecting to $t…"
    if ! fs_connect "$t" 2>"$RUN_LOG.ssh"; then ui_msg "Cannot connect" "$(tail -n 3 "$RUN_LOG.ssh") Check that 'ssh $t' works without a password from here, and that the user is root or has passwordless sudo." err; return; fi
    ip=$(ssh_to "$t" "ip -4 route get 1.1.1.1 2>/dev/null | sed -n 's/.* src \([0-9.]*\).*/\1/p'")
    name=$(ssh_to "$t" "hostname -s")
    ui_input "Its name" "How it is called in this network." "$name" "" v_name || return
    name=$REPLY
    menu_reset
    menu_add edge "Edge" "Takes clients near it (another region, or more capacity). Positions flow directly between edges. Recommended for growing."
    menu_add relay "Relay" "Forwards traffic between regions so edges need fewer long-distance links. Takes no clients."
    if fleet_has_cluster; then
        menu_add voter "Core member" "Another full member of the replicated core group: it holds a copy of all data and votes."
        menu_add witness "Witness" "A tiny member that only votes (512 MB is enough), so a group of two full members can lose either."
        menu_add spare "Spare" "Kept up to date; takes over the vote of a member that stays down."
    fi
    ui_menu "Its role" "" edge || return
    role=$REPLY_KEY
    ui_input "Its public address" "The name or IP address clients (and other servers) reach it by." "$(ssh_to "$t" "curl -4 -fsS -m 4 https://api.ipify.org 2>/dev/null" || echo "$ip")" "" v_host || return
    host=$REPLY
    region=''
    if [ "$role" = edge ] || [ "$role" = relay ]; then
        ui_input "Its region" "A short name (eu, us-east, ap). A relay serves the edges of its region. Optional for edges." "" "" || return
        region=$REPLY
    else
        ui_input "Its cluster address" "A numeric address and port the other core members reach it on (UDP)." "$ip:$CLUSTER_PORT" "" v_caddr || return
        caddr=$REPLY
    fi
    ui_confirm "Add $name?" "$t becomes $role '$name' at $host. openfsd $(fleet_version) is installed there$([ "$role" = edge ] || [ "$role" = relay ] && echo ", and the core restarts once (one server at a time) to accept it")." yes "Add it" "Cancel" || return
    run_dir new
    if fleet_add "$t" "$name" "$role" "$host" "$region" "$caddr"; then
        ui_msg "$name added" "$name is part of the network and healthy." ok
    fi
}

scr_make_group() {
    local cid a1 t2 n2 a2 h2 t3 n3 a3 h3 r3 ip
    ui_msg "Make the core redundant" "This server becomes member 1 of a replicated group with two more machines. Every member holds all accounts and settings; the network keeps working when any one fails. You need two more Linux machines this one can reach with SSH. Their clocks must be in sync (NTP)."
    ui_input "Group name" "Any short name; members of other groups are refused." "$(conf_or SERVER_NAME openfsd | tr '[:upper:] ' '[:lower:]-')" "" v_name || return
    cid=$REPLY
    ui_input "This server's cluster address" "A numeric address and port the other members reach it on (UDP)." "$(primary_ip):$CLUSTER_PORT" "" v_caddr || return
    a1=$REPLY
    ui_input "Second member: SSH" "user@address" "root@" "" v_ssh || return
    t2=$REPLY
    fs_connect "$t2" 2>/dev/null || { ui_msg "Cannot connect" "Cannot log in to $t2 with an SSH key as root (or passwordless sudo)." err; return; }
    n2=$(ssh_to "$t2" "hostname -s")
    ip=$(ssh_to "$t2" "ip -4 route get 1.1.1.1 | sed -n 's/.* src \([0-9.]*\).*/\1/p'")
    ui_input "Second member: cluster address" "" "$ip:$CLUSTER_PORT" "" v_caddr || return
    a2=$REPLY
    ui_input "Second member: public address" "What clients reach it by." "$ip" "" v_host || return
    h2=$REPLY
    ui_input "Third member: SSH" "user@address" "root@" "" v_ssh || return
    t3=$REPLY
    fs_connect "$t3" 2>/dev/null || { ui_msg "Cannot connect" "Cannot log in to $t3 with an SSH key as root (or passwordless sudo)." err; return; }
    n3=$(ssh_to "$t3" "hostname -s")
    ip=$(ssh_to "$t3" "ip -4 route get 1.1.1.1 | sed -n 's/.* src \([0-9.]*\).*/\1/p'")
    ui_input "Third member: cluster address" "" "$ip:$CLUSTER_PORT" "" v_caddr || return
    a3=$REPLY
    menu_reset
    menu_add voter "A full member" "Serves clients and holds a copy of the data."
    menu_add witness "A witness" "Only votes; a small machine is enough."
    ui_menu "Third member: kind" "" voter || return
    r3=$REPLY_KEY
    h3=$ip
    if [ "$r3" = voter ]; then ui_input "Third member: public address" "" "$ip" "" v_host || return; h3=$REPLY; fi
    ui_confirm "Make the core redundant?" "Group '$cid': this server ($a1), $n2 ($a2), $n3 ($a3, $r3). This server restarts once as member 1; a backup is taken first." yes "Go" "Cancel" || return
    run_dir new
    fleet_make_group "$cid" "$a1" "$t2" "$n2" "$a2" "$h2" "$t3" "$n3" "$a3" "$h3" "$r3" && ui_msg "Redundant" "The core is a group of three. Any one member can fail without taking the network down." ok
}

scr_fleet_update() {
    local cur latest
    busy "Checking for releases…"
    cur=$(fleet_version)
    latest=$(rel_pick "$cur" "$(conf_or CHANNEL stable)" 0)
    menu_reset
    [ -n "$latest" ] && menu_add "$latest" "Update to $latest" "The newest release this network can move to from $cur."
    menu_add same "Bring every server to $cur" "For servers that are behind this one."
    menu_add other "Another version…"
    ui_menu "Update every server" "This server runs $cur." || return
    case $REPLY_KEY in
    same) latest=$cur ;;
    other) ui_input "Version" "A release tag, such as v2.1.0." "" "" || return; latest=$REPLY ;;
    *) latest=$REPLY_KEY ;;
    esac
    if [ "$(fleet_self)" != "" ] && [ "$latest" != "$(bin_version)" ]; then
        :
    fi
    run_dir new
    fleet_update "$latest" && ui_msg "Updated" "Every server runs $latest." ok
}

# ---- updates (this server) ------------------------------------------------------------

scr_updates() {
    local cur latest
    while :; do
        cur=$(bin_version)
        menu_reset
        menu_add check "Check for a new release"
        menu_add auto "Automatic updates: $(conf_or AUTO_UPDATE on)" "Checked hourly; a release is installed $(conf_or SOAK_HOURS 24) h after it is published$([ "$(conf_or WINDOW any)" != any ] && echo ", between $(conf_or WINDOW any) h"). Servers of a network take turns $(conf_or STAGGER_MIN 30) min apart."
        menu_add channel "Channel: $(conf_or CHANNEL stable)" "stable: releases only. beta: also release candidates. dev: also every development build."
        menu_add window "Update window: $(conf_or WINDOW any)" "Hours (local time) when automatic updates may run, such as 02-05."
        menu_add soak "Wait after a release: $(conf_or SOAK_HOURS 24) h" "Let a release prove itself elsewhere first."
        [ -x "$SHARE/openfsd.prev" ] && menu_add rollback "Roll back to $(cat "$SHARE/openfsd.prev.version" 2>/dev/null)" "The version that ran before the last update."
        ui_menu "Updates" "This server runs openfsd $cur. Last check: $(conf_or LAST_CHECK never). $(conf_or UPDATE_STATUS "")" || return
        case $REPLY_KEY in
        check)
            busy "Asking GitHub…"
            if latest=$(rel_pick "$cur" "$(conf_or CHANNEL stable)" 0); then
                if [ "$(fleet_count)" -gt 1 ]; then
                    ui_confirm "openfsd $latest is out" "Update every server of the network, one at a time?" yes "Update the network" "Not now" && { run_dir new; fleet_update "$latest" && ui_msg "Updated" "Every server runs $latest." ok; }
                else
                    ui_confirm "openfsd $latest is out" "Install it now? The server restarts (clients resume) and goes back to $cur by itself if $latest does not come up healthy." yes "Update now" "Not now" && scr_apply "Update to $latest" cmd_update --version "$latest"
                fi
            else
                ui_msg "Up to date" "openfsd $cur is the newest release for this server." ok
            fi
            ;;
        auto) as_root_kv set "$CONF" AUTO_UPDATE "$([ "$(conf_or AUTO_UPDATE on)" = on ] && echo off || echo on)"; cmd_auto_update_units ;;
        channel) menu_reset; menu_add stable stable; menu_add beta beta; menu_add dev dev; ui_menu "Channel" "" "$(conf_or CHANNEL stable)" && as_root_kv set "$CONF" CHANNEL "$REPLY_KEY" ;;
        window) ui_input "Update window" "HH-HH in local time, or any." "$(conf_or WINDOW any)" && as_root_kv set "$CONF" WINDOW "$REPLY" ;;
        soak) ui_input "Wait after a release (hours)" "" "$(conf_or SOAK_HOURS 24)" && as_root_kv set "$CONF" SOAK_HOURS "$REPLY" ;;
        rollback) ui_confirm "Roll back?" "To $(cat "$SHARE/openfsd.prev.version" 2>/dev/null)." no "Roll back" "Cancel" && scr_apply "Roll back" rollback_try ;;
        esac
    done
}
cmd_auto_update_units() {
    # the timer stays on either way: with AUTO_UPDATE=off it only checks
    [ "$HAS_SYSTEMD" = 1 ] || return 0
    as_root systemctl enable --now openfsd-update.timer >/dev/null 2>&1
}

# ---- backups, logs, sharing ------------------------------------------------------------

scr_backups() {
    local d s f
    while :; do
        menu_reset
        menu_add now "Back up now"
        menu_sep "Backups (newest first)"
        while IFS=$'\t' read -r d s f; do menu_add "f:$f" "$(printf '%-17s %6s  %s' "$d" "$s" "$(basename "$f")")"; done < <(cmd_backups)
        ui_menu "Backups" "Copies of the database in $DATA/backups. Scheduled: every $(env_or OPENFSD_BACKUP_INTERVAL 6h), the newest $(env_or OPENFSD_BACKUP_KEEP 12) kept. Copy them off this machine too." || return
        case $REPLY_KEY in
        now) scr_apply "Back up now" cmd_backup ;;
        f:*)
            in_cluster && { ui_msg "Restore" "A cluster member is restored by seeding a new group from a backup (docs/runbook.md)." warn; continue; }
            ui_confirm "Restore $(basename "${REPLY_KEY#f:}")?" "The database is replaced with this backup (the current one is backed up first). Changes since the backup are lost." no "Restore" "Cancel" &&
                scr_apply "Restore" cmd_restore "${REPLY_KEY#f:}"
            ;;
        esac
    done
}
scr_logs_build() { mapfile -t VIEW_LINES < <(as_root journalctl -u openfsd --no-pager -o short-iso -n 500 2>&1 | sed -E "s/(ERROR|error)/${C_ERR}\1${C_0}/; s/(WARN)/${C_WARN}\1${C_0}/"); }
scr_logs() { scr_logs_build; ui_view "Logs (live)" scr_logs_build 2; }
scr_share() {
    local link host ports p
    link=$(join_link)
    host=$(env_or OPENFSD_V2_PUBLIC_HOST "")
    ports=''
    for p in $(fw_ports); do ports="$ports $p"; done
    VIEW_LINES=("${C_B}Join link${C_0}" "  $link" ""
        "Pilots and controllers paste it into the openfsd client, or click" "\"Join this network\" on the website." "")
    case $(env_or OPENFSD_FSD_LEGACY 127.0.0.1:6809) in
    127.* | off | "") ;;
    *) VIEW_LINES+=("${C_B}Classic clients${C_0} (officially unsupported, unencrypted)" "  server $host, port $(fsd_public_ports | paste -sd, -). It may go away in any release: move people to" "  the openfsd client, then close it: sudo openfsdctl set OPENFSD_FSD_LEGACY=127.0.0.1:6809" "") ;;
    esac
    VIEW_LINES+=("${C_B}Ports to open${C_0}" "  ${ports# }")
    ui_view "Share"
}

console() {
    ui_start || die "the console needs a terminal (try: openfsdctl help)"
    log_start
    run_dir
    while :; do
        hdr_refresh
        menu_reset
        menu_add overview "Overview" "This server and the network at a glance."
        menu_add clients "Clients online" "Who is connected; message or disconnect them."
        menu_add users "Users" "Accounts: create, search, change ratings and passwords."
        menu_add site "Server settings" "Name, hostname, location, web address and welcome message."
        menu_add config "Configuration" "Every server setting: ports, limits, performance, backups."
        menu_add network "Network" "The servers of this network: add, remove, update, make the core redundant."
        menu_add updates "Updates" "Versions, automatic updates and rollback."
        menu_add backups "Backups" "Back up and restore the database."
        menu_add logs "Logs" "What the server says, live."
        menu_add share "Join link and ports" "What to give your users."
        menu_add setup "Run the setup again" "The questions from the first install."
        menu_add quit "Quit"
        ui_menu "Home" "$(old_port_note)" "${LAST_HOME:-overview}" || break
        LAST_HOME=$REPLY_KEY
        case $REPLY_KEY in
        overview) scr_overview ;;
        clients) scr_clients ;;
        users) scr_users ;;
        site) scr_site ;;
        config) scr_config ;;
        network) scr_network ;;
        updates) scr_updates ;;
        backups) scr_backups ;;
        logs) scr_logs ;;
        share) scr_share ;;
        setup)
            root_fn legacy_settle >>"${RUN_LOG:-/dev/null}" 2>&1
            if wizard; then
                if setup_apply; then ui_msg "Setup" "Applied." ok; else ui_start; ui_msg "Setup" "A step failed; what was there before still runs. Details: $RUN_LOG" err; fi
            fi
            ;;
        quit) break ;;
        esac
    done
    ui_stop
}

# ----------------------------------------------------------------------------
# install
# ----------------------------------------------------------------------------

ins_tools() { ensure_tools; }
ins_get_bundle() { # writes the bundle's path to $RUN/bundle
    local b=''
    if [ -n "$I_BUNDLE" ]; then
        b=$I_BUNDLE
    elif [ -n "$I_SOURCE" ]; then
        as_root install -d -m 0755 "$CACHE"
        b=$(src_bundle "$I_SOURCE" "/tmp/openfsd-source-$$.tar.gz") || return 1
    else
        as_root install -d -m 0755 "$CACHE"
        local tag=${I_VERSION:-}
        if [ -z "$tag" ]; then
            # the newest on this server's channel; before the first release,
            # the newest pre-release, then the newest development build
            tag=$(rel_newest "${I_CHANNEL:-$(conf_or CHANNEL stable)}")
            [ -n "$tag" ] || tag=$(rel_newest beta)
            [ -n "$tag" ] || tag=$(rel_newest dev)
            if [ -z "$tag" ]; then
                log "no openfsd release for linux-$ARCH yet"
                tag=none
            elif ver_is_dev "$tag" && [ "${I_CHANNEL:-$(conf_or CHANNEL stable)}" != dev ]; then
                log "no openfsd release yet: installing the development build $tag (it moves to the first release on its channel)"
            fi
        fi
        [ "$tag" = none ] || b=$(as_root bash -c "$(declare -f rel_fetch fetch sha256_of have log); REPO=$REPO GH_DL=$GH_DL LOGF=$LOGF; rel_fetch $tag $ARCH $CACHE/$tag") || b=''
        if [ -z "$b" ]; then
            if [ "${I_ALLOW_SOURCE:-0}" = 1 ]; then
                log "no release bundle for linux-$ARCH: building from source ($REF)"
                b=$(src_bundle "$REF" "/tmp/openfsd-source-$$.tar.gz") || return 1
            else
                return 1
            fi
        fi
    fi
    printf '%s' "$b" >"$RUN/bundle"
}
ins_install() {
    local n
    root_fn legacy_settle || return 1
    legacy_scan
    # an older server in use here goes on starting at boot until it is replaced
    for ((n = 0; n < LG_N; n++)); do [ -n "${LG["$n|parts"]:-}" ] && ! installed && NO_ENABLE=1; done
    bundle_install "$(cat "$RUN/bundle")"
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
    [ -z "$I_BUNDLE$I_SOURCE" ] && [ -n "$b" ] && [ -z "${OPENFSDCTL_HANDED_OVER:-}" ] || return 0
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
    local nostart=0 noconsole=0
    local -a given=("$@")
    # the copy we were started from is not needed any more: bash has read all of it
    case ${OPENFSDCTL_HANDED_OVER:-} in /tmp/openfsd-installer.*) rm -rf "$OPENFSDCTL_HANDED_OVER" ;; esac
    I_BUNDLE='' I_SOURCE='' I_VERSION='' I_NAME='' I_ALLOW_SOURCE=0 I_CHANNEL=''
    W_FIREWALL=1 W_AUTOUPD=1
    while [ $# -gt 0 ]; do
        case $1 in --bundle | --source | --version | --channel | --name | --host | --domain | --server-name | --location | --demo | --migrate) need_val "$@" ;; esac
        case $1 in
        --yes | -y) ASSUME_YES=1 ;;
        --bundle) I_BUNDLE=$2; shift ;;
        --source) I_SOURCE=$2; shift ;;
        --from-source) I_SOURCE=$REF ;;
        --version) I_VERSION=$2; shift ;;
        --channel)
            ch_valid "${2:-}" || die "--channel takes stable, beta or dev"
            I_CHANNEL=$2
            shift
            ;;
        --name) I_NAME=$2; shift ;;
        --host) W_HOST=$2; shift ;;
        --domain) W_DOMAIN=$2 W_HOST=$2 W_HTTPS=caddy; shift ;;
        --no-https) W_HTTPS=none ;;
        --server-name) W_NAME=$2; shift ;;
        --location) W_LOCATION=$2; shift ;;
        --legacy-fsd) W_LEGACY=1 ;;
        --no-legacy-fsd) W_LEGACY=0 ;;
        --demo) W_DEMO=$2; shift ;;
        --migrate) W_MIGRATE_ARG=$2; shift ;;
        --fresh) W_FRESH=1 ;;
        --no-firewall) W_FIREWALL=0 ;;
        --no-auto-update) W_AUTOUPD=0 ;;
        --no-backups) W_BACKUPS=0 ;;
        --no-start) nostart=1 ;;
        --no-console) noconsole=1 ;;
        *) die "unknown option: $1 (openfsdctl help)" ;;
        esac
        shift
    done
    W_ADMIN_PW=${W_ADMIN_PW:-${OPENFSD_ADMIN_PASSWORD:-}}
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
    need_root
    ui_open || true
    [ "$noconsole" = 1 ] && UI_TTY=0
    run_dir
    RUN_LOG=${RUN_LOG:-$(mktemp /tmp/openfsd-install.XXXXXX)}
    [ "$UI_TTY" = 1 ] && ui_start

    if installed && [ -z "$I_BUNDLE" ] && [ "$nostart" = 0 ] && [ "$UI_TTY" = 1 ] && [ -z "${W_MIGRATE_ARG:-}" ] && ! went_back; then
        menu_reset
        menu_add console "Open the console" "Manage this server."
        menu_add update "Update openfsd" "Check for a newer release and install it (with automatic rollback)."
        menu_add setup "Run the setup again"
        menu_add quit "Quit"
        ui_menu "openfsd is already installed" "This machine runs openfsd $(bin_version)." console || { ui_stop; return 0; }
        case $REPLY_KEY in
        console) ui_stop; console; return ;;
        update) steps_reset; step_add "Update openfsd" cmd_update; steps_run "Update"; ui_stop; return ;;
        setup) ui_stop; cmd_setup; return ;;
        *) ui_stop; return 0 ;;
        esac
    fi

    steps_reset
    step_add "Install the tools it needs (curl, jq)" ins_tools
    if [ -n "$I_SOURCE" ]; then
        step_add "Build openfsd from source ($I_SOURCE)" ins_get_bundle
    else
        if [ -n "$I_BUNDLE" ]; then step_add "Check the bundle $(basename "$I_BUNDLE")" ins_get_bundle; else step_add "Download openfsd ${I_VERSION:-(latest release)} for $ARCH and check it" ins_get_bundle; fi
    fi
    if ! steps_run "Installing openfsd" "On $OS_NAME ($ARCH)."; then
        if [ -z "$I_SOURCE" ] && [ -z "$I_BUNDLE" ] && ! installed; then
            local build=0
            if [ "$UI_TTY" = 1 ]; then
                ui_confirm "No release to download" "There is no openfsd release for linux-$ARCH on GitHub (or it could not be reached). Build it from source instead? It needs a C compiler (installed if missing) and takes a few minutes." yes "Build from source" "Quit" && build=1
            else
                build=${OPENFSD_BUILD_FALLBACK:-1}
            fi
            if [ $build = 1 ]; then
                I_SOURCE=$REF
                steps_reset
                step_add "Build openfsd from source ($REF)" ins_get_bundle
                steps_run "Installing openfsd" "Building from source." || { ui_stop; die "installation failed; see $RUN_LOG"; }
            else
                ui_stop
                die "installation failed; see $RUN_LOG"
            fi
        else
            ui_stop
            die "installation failed; see $RUN_LOG"
        fi
    fi
    ins_hand_over "${given[@]}"
    steps_reset
    step_add "Install the server and its service" ins_install
    step_add "Name this server" ins_name
    steps_run "Installing openfsd" "On $OS_NAME ($ARCH)." || { ui_stop; die "installation failed; see $RUN_LOG"; }
    if [ "$nostart" = 1 ]; then ui_stop; log "installed (not started)"; return 0; fi

    if [ "$UI_TTY" = 1 ]; then
        if ! wizard welcome; then
            ui_stop
            [ "$LG_N" = 0 ] || echo "The older server was not touched."
            echo "openfsd is installed but not started. Run: sudo openfsdctl setup"
            return 0
        fi
        if setup_apply; then
            ui_stop
            setup_summary_text
        else
            ui_stop
            echo "Setup stopped at a step that failed (details: $RUN_LOG)."
            echo "Fix the cause and run: sudo openfsdctl setup"
            return 1
        fi
    else
        legacy_choose
        wiz_defaults "$(public_ip)"
        setup_apply || die "setup failed; see $RUN_LOG"
        setup_summary_text
    fi
}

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
cmd_migrate_legacy() {
    local n i k
    need_root
    installed || die "install the new server first: openfsdctl install (it finds the older one by itself)"
    run_dir
    log_start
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
cmd_legacy_rollback() {
    local a
    need_root
    run_dir
    as_root test -f "$OLDD/parts" || die "no older server was replaced on this machine (or it is back already)"
    if [ "${1:-}" != --yes ] && [ "${ASSUME_YES:-0}" != 1 ] && { exec 4<>/dev/tty; } 2>/dev/null; then
        printf 'Stop the new openfsd and start the old one again (%s)?\nEveryone online is disconnected. Accounts and passwords changed since the move stay with the new server. [y/N] ' "$(as_root cat "$OLDD/title")" >&4
        read -r a <&4
        exec 4>&-
        case $a in y* | Y*) ;; *) echo "Nothing was changed."; return 1 ;; esac
    fi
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
    cmd_auto_update_units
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
    [ "$(fleet_count)" -gt 0 ] || die "no servers were added to this one yet"
    die "there is no server $1 in the network. There are: $(fleet_nodes | cut -f1 | paste -sd, - | sed 's/,/, /g')"
}
fleet_table() { # list|status
    local n
    if [ "$(fleet_count)" = 0 ]; then echo "This server works alone: no others were added yet. To add one: openfsdctl help fleet"; return; fi
    if [ "$1" = list ]; then
        fleet_nodes | awk -F'\t' 'BEGIN{printf "%-16s %-26s %-8s %-24s %-6s %s\n","NAME","SSH","ROLE","HOST","EDGE","MEMBER"} {printf "%-16s %-26s %-8s %-24s %-6s %s\n",$1,$2,$3,$4,$5,$7}'
        return
    fi
    fleet_refresh
    printf '%-16s %-8s %-24s %-8s %s\n' NAME ROLE VERSION CLIENTS HEALTH
    for n in $(fleet_nodes | cut -f1); do
        printf '%-16s %-8s %-24s %-8s %s\n' "$n" "$(fleet_field "$n" 3)" "$(fleet_fact "$n" version)" "$(fleet_fact "$n" fsd_clients)" \
            "$([ "$(fleet_fact "$n" unreachable)" = 1 ] && echo unreachable || { [ "$(fleet_fact "$n" healthy)" = 1 ] && echo healthy || fleet_fact "$n" health; })"
    done
}
cmd_fleet_add() { # USER@HOST --name N --role R --host ADDRESS [--region G] [--cluster-addr IP:PORT]
    local t='' name='' role=edge host='' region='' caddr='' why
    while [ $# -gt 0 ]; do
        case $1 in
        --name) need_val "$@"; name=$2; shift ;;
        --role) need_val "$@"; role=$2; shift ;;
        --host) need_val "$@"; host=$2; shift ;;
        --region) need_val "$@"; region=$2; shift ;;
        --cluster-addr) need_val "$@"; caddr=$2; shift ;;
        -*) bad_use "unknown option: $1" ;;
        *) [ -z "$t" ] || bad_use "unknown argument: $1"; t=$1 ;;
        esac
        shift
    done
    [ -n "$t" ] || bad_use "which server? USER@HOST, as you would give it to ssh"
    case $role in
    edge | relay) ;;
    voter | witness | spare) is_listen "$caddr" || bad_use "a $role needs --cluster-addr IP:PORT, where the other members reach it" ;;
    *) bad_use "--role takes edge, relay, voter, witness or spare" ;;
    esac
    [ -z "$host" ] || why=$(validate OPENFSD_V2_PUBLIC_HOST "$host") || bad_use "--host takes $why"
    [ -z "$name" ] || [ -z "$(fleet_field "$name" 1)" ] || die "there is a server $name in the network already"
    fleet_ensure_self "root@$(primary_ip)"
    name=${name:-$(ssh_to "$t" "hostname -s")}
    [ -n "$name" ] || die "no answer from $t over SSH. Try it by hand: ssh $t"
    host=${host:-${t#*@}}
    fleet_add "$t" "$name" "$role" "$host" "$region" "$caddr"
}
cmd_fleet_group() { # --id ID --addr IP:PORT SSH2 NAME2 IP2:PORT HOST2 SSH3 NAME3 IP3:PORT HOST3 [voter|witness]
    local id='' addr='' a
    while [ $# -gt 0 ]; do
        case $1 in
        --id) need_val "$@"; id=$2; shift 2 ;;
        --addr) need_val "$@"; addr=$2; shift 2 ;;
        -*) bad_use "unknown option: $1" ;;
        *) break ;;
        esac
    done
    [ -n "$id" ] || bad_use "make-group needs --id ID"
    if [ $# -lt 8 ] || [ $# -gt 9 ]; then bad_use "make-group takes SSH NAME IP:PORT HOST for the second server, and the same for the third"; fi
    for a in "$addr" "$3" "$7"; do is_listen "$a" || bad_use "make-group: \"$a\" is not an address and port such as 10.0.0.5:$CLUSTER_PORT"; done
    case ${9:-voter} in voter | witness) ;; *) bad_use "the third server is a voter or a witness, not \"$9\"" ;; esac
    fleet_ensure_self "root@$(primary_ip)"
    fleet_make_group "$id" "$addr" "$@"
}
cmd_fleet_set() { # NAME=VALUE...
    local kv why
    local -a pairs=()
    [ $# -gt 0 ] || bad_use "nothing to set"
    for kv in "$@"; do
        case $kv in -*) bad_use "unknown option: $kv" ;; *=*) ;; *) bad_use "expected NAME=VALUE, got: $kv" ;; esac
        setting "${kv%%=*}"
        why=$(validate "$REPLY" "${kv#*=}") || die "$REPLY: expected $why"
        pairs+=("$REPLY=${kv#*=}")
    done
    fleet_set_all "${pairs[@]}"
}
cmd_fleet() {
    local sub=${1:-help} a
    local -a rest=()
    [ $# = 0 ] || shift
    case $sub in help) cli_help fleet; return ;; esac
    run_dir
    case $sub in
    add) cmd_fleet_add "$@"; return ;;
    make-group) cmd_fleet_group "$@"; return ;;
    set) [ "$(fleet_count)" -gt 0 ] || die "no servers were added to this one yet. For this server alone: openfsdctl set"; cmd_fleet_set "$@"; return ;;
    init) fleet_ensure_self "${1:-root@$(primary_ip)}"; return ;;
    esac
    for a in "$@"; do case $a in --yes | -y) ASSUME_YES=1 ;; -*) bad_use "unknown option: $a" ;; *) rest+=("$a") ;; esac; done
    set -- "${rest[@]}"
    case $sub in
    list | status) no_args "$@"; fleet_table "$sub"; return ;;
    remove) [ $# -le 1 ] || bad_use "one server at a time" ;;
    update) [ $# -le 1 ] || bad_use "update takes one VERSION" ;;
    sync | push | restart) no_args "$@" ;;
    *)
        a=$(cli_words fleet | nearest "$sub") && a=" Did you mean: openfsdctl fleet $a"
        bad_use "there is no command fleet $sub.$a"
        ;;
    esac
    [ $sub = remove ] || [ "$(fleet_count)" -gt 0 ] || die "no servers were added to this one yet. For this server alone: openfsdctl $sub"
    case $sub in
    sync) fleet_sync && fleet_push ;;
    push) fleet_push ;;
    restart) fleet_restart ;;
    remove)
        fleet_known "${1:-}"
        ask_first "Take $1 out of the network and stop openfsd on it? Its files stay there." if-asked
        fleet_remove_node "$1"
        ;;
    update)
        a=${1:-$(fleet_version)}
        case $a in [0-9]*) a=v$a ;; esac
        ask_first "Bring every server of the network to openfsd $a, one at a time?" if-asked
        fleet_update "$a"
        ;;
    esac
}

# Commands about the server on this machine need one here; the rest say themselves what they can do without. A managing
# openfsdctl reads what it always read.
cli_installed() { # COMMAND
    case $1 in status | fleet | completion | install | migrate-legacy | legacy-rollback | uninstall) return 0 ;; esac
    installed || [ -n "${OPENFSD_CTL_CALLER:-}" ]
}

main() {
    ctl_consts
    sys_detect
    ui_locale
    ui_glyphs
    ui_colors
    [ -t 2 ] || { C_0='' C_B='' C_D='' C_ACC='' C_ACC2='' C_OK='' C_WARN='' C_ERR='' C_SEL=''; }
    shopt -s extglob
    W_MOVER=$$
    unset RUN # ours, whatever the environment says: it is deleted at the end
    # a move from an older server that is cut short (Ctrl-C, a lost connection) brings that server back
    trap 'ui_stop; log_clean; legacy_undo; run_clean' EXIT
    trap 'ui_stop; exit 130' INT TERM HUP
    local cmd=${1:-} a
    CLI_CMD=''
    case $cmd in
    help | -h | --help)
        [ -z "${2:-}" ] && { usage; return; }
        cli_help "$2" && return
        a=$(cli_commands | nearest "$2") && die "there is no command $2. Did you mean: openfsdctl help $a"
        die "there is no command $2. All of them: openfsdctl help"
        ;;
    --version | -V) printf 'openfsdctl %s\nopenfsd %s\n' "$CTL_VERSION" "$(installed && bin_version || echo "(not installed)")"; return ;;
    esac
    if [ -n "$cmd" ] && grep -qxF -- "$cmd" < <(cli_commands); then
        CLI_CMD=$cmd
        if [ "$cmd" != cluster ]; then for a in "${@:2}"; do case $a in -h | --help) cli_help "$cmd"; return ;; esac; done; fi
        cli_installed "$cmd" || die "openfsd is not installed on this machine. To install it: sudo openfsdctl install"
    fi
    case $cmd in version | completion | install | migrate-legacy | legacy-rollback | uninstall | -*) ;; *) cli_elevate "$@" ;; esac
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
        if installed; then
            need_root
            ui_open || die "no terminal: see openfsdctl help"
            if [ ! -s "$ENVF" ] || ! grep -q '^OPENFSD_V2_PUBLIC_HOST=' "$ENVF" 2>/dev/null && [ "$(fleet_count)" -lt 1 ] && [ "$(conf_or SERVER_NAME "")" = "" ]; then
                cmd_setup
            else
                console
            fi
        else
            cmd_install "$@"
        fi
        ;;
    install) cmd_install "$@" ;;
    setup) no_args "$@"; need_root; ui_open || die "the setup needs a terminal"; cmd_setup ;;
    console) no_args "$@"; need_root; ui_open || die "the console needs a terminal"; console ;;
    status) cmd_status "$@" ;;
    settings) cmd_settings "$@" ;;
    completion) cmd_completion "$@" ;;
    facts) cmd_facts ;;
    health) no_args "$@"; if health; then echo healthy; else echo "$HEALTH"; return 1; fi ;;
    version) no_args "$@"; bin_version ;;
    link) no_args "$@"; join_link || die "no join link: the server is not running. sudo openfsdctl status says more" ;;
    key) no_args "$@"; v2_pubkey ;;
    cluster-key) cluster_pubkey ;;
    get) cmd_get "$@" ;;
    set) cmd_set "$@" ;;
    unset) cmd_unset "$@" ;;
    list-add) cmd_list_edit add "$@" ;;
    list-del) cmd_list_edit del "$@" ;;
    start) cmd_start "$@" ;;
    stop) cmd_stop "$@" ;;
    stop-disable) as_root systemctl disable --now openfsd ;;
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
    auto-update) if [ $# -gt 0 ] || [ -t 1 ]; then CLI_CMD=auto-update; cmd_auto_update_config "$@"; else cmd_auto_update; fi ;;
    auto-update-config) cmd_auto_update_config "$@" ;;
    firewall) cmd_firewall "$@" ;;
    firewall-allow) fw_open "$1" "${2:-}" ;;
    cluster) ocluster "$@" ;;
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
