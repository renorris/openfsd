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
run_clean() {
    case ${RUN:-} in
    /tmp/openfsdctl-run.*) rm -rf "$RUN" 2>/dev/null || as_root rm -rf "$RUN" 2>/dev/null ;; # root_fn's are root's
    esac
    unset RUN
}

die() {
    [ "${UI_ACTIVE:-0}" = 1 ] && ui_stop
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

ui_glyphs() {
    local utf=0
    case "${LC_ALL:-${LC_CTYPE:-${LANG:-}}}" in *[Uu][Tt][Ff]-8* | *[Uu][Tt][Ff]8*) utf=1 ;; esac
    if [ $utf = 1 ]; then
        G_H='─' G_V='│' G_TL='╭' G_TR='╮' G_BL='╰' G_BR='╯' G_SEL='▸' G_OK='✔' G_NO='✖' G_DOT='●'
        G_ODOT='○' G_ON='◉' G_OFF='◯' G_WARN='▲' G_ELL='…' G_DIAMOND='◆' G_ARROW='›' G_BLOCK='█'
        G_SPIN=(⠋ ⠙ ⠹ ⠸ ⠼ ⠴ ⠦ ⠧ ⠇ ⠏)
    else
        G_H='-' G_V='|' G_TL='+' G_TR='+' G_BL='+' G_BR='+' G_SEL='>' G_OK='+' G_NO='x' G_DOT='*'
        G_ODOT='o' G_ON='[x]' G_OFF='[ ]' G_WARN='!' G_ELL='...' G_DIAMOND='*' G_ARROW='>' G_BLOCK='_'
        G_SPIN=('|' '/' '-' '\')
    fi
}

ui_colors() {
    C_0='' C_B='' C_D='' C_ACC='' C_ACC2='' C_OK='' C_WARN='' C_ERR='' C_SEL=''
    if [ -n "${NO_COLOR:-}" ] || [ "${TERM:-dumb}" = dumb ]; then return; fi
    local e=$'\e'
    C_0="${e}[0m" C_B="${e}[1m" C_D="${e}[2m"
    case "${COLORTERM:-}${TERM:-}" in
    *truecolor* | *24bit* | *256*)
        C_ACC="${e}[38;5;75m" C_ACC2="${e}[38;5;141m" C_OK="${e}[38;5;114m" C_WARN="${e}[38;5;221m"
        C_ERR="${e}[38;5;203m" C_SEL="${e}[48;5;24m${e}[38;5;231m" C_D="${e}[38;5;245m"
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

ui_size() {
    local s
    s=$(stty size <&3 2>/dev/null) || s="24 80"
    ROWS=${s% *} COLS=${s#* }
    [ "$ROWS" -gt 8 ] 2>/dev/null || ROWS=24
    [ "$COLS" -gt 30 ] 2>/dev/null || COLS=80
    W=$((COLS - 4))
    [ $W -gt 100 ] && W=100
    MARGIN=$(((COLS - W) / 2))
    PAD=$(printf '%*s' "$MARGIN" '')
}

ui_start() {
    [ "$UI_TTY" = 1 ] || return 1
    [ "${UI_ACTIVE:-0}" = 1 ] && return 0
    UI_STTY=$(stty -g <&3)
    stty -echo -icanon min 1 time 0 <&3
    printf '\e[?1049h\e[?25l' >&3
    UI_ACTIVE=1
    UI_RESIZED=0
    trap 'UI_RESIZED=1' WINCH
    ui_size
}

ui_stop() {
    [ "${UI_ACTIVE:-0}" = 1 ] || return 0
    printf '\e[?25h\e[?1049l' >&3
    [ -n "${UI_STTY:-}" ] && stty "$UI_STTY" <&3
    UI_ACTIVE=0
}
ui_suspend() { ui_stop; }
ui_resume() { ui_start; }

# Visible width of a string with ANSI color codes.
vlen() {
    local s=$1
    shopt -s extglob
    s=${s//$'\e'\[*([0-9;])m/}
    printf '%s' "${#s}"
}

# Pad (or cut) $1 to $2 visible columns.
fit() {
    local s=$1 w=$2 n
    n=$(vlen "$s")
    if [ "$n" -gt "$w" ]; then
        shopt -s extglob
        local plain=${s//$'\e'\[*([0-9;])m/}
        printf '%s%s' "${plain:0:$((w - 1))}" "$G_ELL"
    else
        printf '%s%*s' "$s" $((w - n)) ''
    fi
}

hr() { local n=${1:-$W} s; printf -v s '%*s' "$n" ''; printf '%s' "${s// /$G_H}"; }

# Word-wrap plain text to the body width, one array element per line.
wrap_into() { # ARRAY_NAME WIDTH TEXT
    local __n=$1 __w=$2 __t=$3 __l
    eval "$__n=()"
    while IFS='' read -r __l; do
        eval "$__n+=(\"\$__l\")"
    done < <(printf '%s\n' "$__t" | fold -s -w "$__w" | sed 's/ *$//')
}

# Screen state, set by each screen before ui_draw.
#   UI_TITLE  breadcrumb, e.g. "Fleet › Add a server"
#   UI_BODY   array of body lines (may hold color codes)
#   UI_HINT   footer key help
#   UI_STEP   right side of the footer
UI_BODY=()
ui_header() {
    local left right status
    left="${C_ACC}${C_B}${G_DIAMOND} openfsd${C_0}"
    [ -n "${HDR_CONTEXT:-}" ] && left="$left ${C_D}${HDR_CONTEXT}${C_0}"
    status=${HDR_STATUS:-}
    right=$status
    local lw rw
    lw=$(vlen "$left")
    rw=$(vlen "$right")
    if [ $((lw + rw + 1)) -gt "$W" ]; then right=""; rw=0; fi
    printf '%s%s%*s%s\e[K\n' "$PAD" "$left" $((W - lw - rw)) '' "$right"
    printf '%s%s%s%s\e[K\n' "$PAD" "$C_D" "$(hr)" "$C_0"
    if [ -n "${UI_TITLE:-}" ]; then
        printf '%s%s%s%s\e[K\n' "$PAD" "$C_B" "$UI_TITLE" "$C_0"
    else
        printf '\e[K\n'
    fi
    printf '\e[K\n'
}

ui_draw() {
    local out i avail
    ui_size
    avail=$((ROWS - 7))
    {
        printf '\e[H'
        ui_header
        for ((i = 0; i < avail; i++)); do
            if [ $i -lt ${#UI_BODY[@]} ]; then
                printf '%s%s\e[K\n' "$PAD" "${UI_BODY[$i]}"
            else
                printf '\e[K\n'
            fi
        done
        printf '%s%s%s%s\e[K\n' "$PAD" "$C_D" "$(hr)" "$C_0"
        local hint=${UI_HINT:-} step=${UI_STEP:-} hw sw
        hw=$(vlen "$hint")
        sw=$(vlen "$step")
        [ $((hw + sw + 1)) -gt "$W" ] && step="" sw=0
        printf '%s%s%s%s%*s%s%s%s\e[K' "$PAD" "$C_D" "$hint" "$C_0" $((W - hw - sw)) '' "$C_D" "$step" "$C_0"
        printf '\e[J'
    } >&3
}

# Read one key into KEY: up down left right pgup pgdn home end enter esc tab
# backspace space, or the character. Returns 1 on a timeout (with $1 seconds).
ui_key() {
    local k rest
    KEY=''
    if [ -n "${1:-}" ]; then
        IFS='' read -rsn1 -t "$1" -u 3 k || return 1
    else
        while :; do
            IFS='' read -rsn1 -t 1 -u 3 k && break
            if [ "${UI_RESIZED:-0}" = 1 ]; then UI_RESIZED=0; KEY=resize; return 0; fi
        done
    fi
    case $k in
    $'\e')
        rest=''
        IFS='' read -rsn1 -t 0.03 -u 3 k && rest=$k
        if [ "$rest" = "[" ] || [ "$rest" = "O" ]; then
            while IFS='' read -rsn1 -t 0.03 -u 3 k; do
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
    $'\x15') KEY=ctrl-u ;;
    $'\x17') KEY=ctrl-w ;;
    " ") KEY=space ;;
    *) KEY=$k ;;
    esac
    return 0
}

# ---- menus -----------------------------------------------------------------
#
#   menu_reset; menu_add KEY LABEL [DESCRIPTION] [RIGHT]; ui_menu "Title" "Intro" [DEFAULT_KEY]
#
# The chosen key is in REPLY_KEY; status 1 when the user went back (esc, q,
# left). A KEY starting with "-" is a separator line (not selectable) whose
# LABEL is shown as a section heading. M_HEADER (optional) is a column heading
# drawn above the items. M_CHECK (array, optional): checkbox mode, toggled
# with space; enter confirms.

menu_reset() { M_KEYS=() M_LABELS=() M_DESCS=() M_RIGHT=() M_HEADER='' M_CHECKMODE=0 M_CHECK=() M_REFRESH='' M_TICK=''; }
menu_add() {
    M_KEYS+=("$1")
    M_LABELS+=("$2")
    M_DESCS+=("${3:-}")
    M_RIGHT+=("${4:-}")
    M_CHECK+=(0)
}
menu_tick() { menu_add "$1" "$2" "$3"; M_CHECK[${#M_CHECK[@]} - 1]=$4; } # KEY LABEL DESC 1|0: one with a box
menu_sep() { menu_add "-$((${#M_KEYS[@]}))" "$1"; }

ui_menu() {
    local title=$1 intro=${2:-} def=${3:-} sel=0 top=0 i n=${#M_KEYS[@]} k
    local -a intro_lines desc_lines
    UI_TITLE=$title
    for ((i = 0; i < n; i++)); do
        if [ "${M_KEYS[$i]}" = "$def" ]; then sel=$i; fi
    done
    while [ "$sel" -lt "$n" ] && [ "${M_KEYS[$sel]:0:1}" = "-" ]; do sel=$((sel + 1)); done
    while :; do
        ui_size
        wrap_into intro_lines "$W" "$intro"
        [ -z "$intro" ] && intro_lines=()
        wrap_into desc_lines $((W - 4)) "${M_DESCS[$sel]:-}"
        [ -z "${M_DESCS[$sel]:-}" ] && desc_lines=()
        local avail=$((ROWS - 7 - ${#intro_lines[@]} - (${#intro_lines[@]} > 0 ? 1 : 0) - ${#desc_lines[@]} - 1))
        [ -n "$M_HEADER" ] && avail=$((avail - 1))
        [ $avail -lt 3 ] && avail=3
        if [ $sel -lt $top ]; then top=$sel; fi
        if [ $sel -ge $((top + avail)) ]; then top=$((sel - avail + 1)); fi
        UI_BODY=()
        for i in "${intro_lines[@]}"; do UI_BODY+=("$i"); done
        [ ${#intro_lines[@]} -gt 0 ] && UI_BODY+=("")
        [ -n "$M_HEADER" ] && UI_BODY+=("    ${C_D}${M_HEADER}${C_0}")
        local end=$((top + avail)) label right line rw lw mark
        [ $end -gt $n ] && end=$n
        for ((i = top; i < end; i++)); do
            label=${M_LABELS[$i]}
            right=${M_RIGHT[$i]}
            if [ "${M_KEYS[$i]:0:1}" = "-" ]; then
                UI_BODY+=("  ${C_ACC2}${label}${C_0}")
                continue
            fi
            mark=''
            if [ "$M_CHECKMODE" = 1 ]; then
                if [ "${M_CHECK[$i]}" = 1 ]; then mark="${C_OK}${G_ON}${C_0} "; else mark="${C_D}${G_OFF}${C_0} "; fi
            fi
            rw=$(vlen "$right")
            lw=$((W - 4 - rw - 1))
            if [ $i = $sel ]; then
                line="$(fit "$mark$label" $lw)"
                shopt -s extglob
                line=${line//$'\e'\[*([0-9;])m/}
                right=${right//$'\e'\[*([0-9;])m/}
                UI_BODY+=("  ${C_ACC}${G_SEL}${C_0} ${C_SEL} ${line} ${right}${C_0}")
            else
                UI_BODY+=("     $(fit "$mark$label" $lw) ${right}")
            fi
        done
        if [ $top -gt 0 ] || [ $end -lt $n ]; then
            UI_BODY+=("    ${C_D}$((sel + 1))/$n${C_0}")
        else
            UI_BODY+=("")
        fi
        for i in "${desc_lines[@]}"; do UI_BODY+=("    ${C_D}${i}${C_0}"); done
        if [ "$M_CHECKMODE" = 1 ]; then
            UI_HINT="↑↓ move  space toggle  ⏎ continue  esc back"
        else
            UI_HINT="↑↓ move  ⏎ select  esc back"
        fi
        [ -n "$M_REFRESH" ] && UI_HINT="$UI_HINT  r refresh"
        ui_draw
        if [ -n "$M_TICK" ]; then
            if ! ui_key "$M_TICK"; then
                "$M_REFRESH" && n=${#M_KEYS[@]}
                [ $sel -ge $n ] && sel=$((n > 0 ? n - 1 : 0))
                continue
            fi
        else
            ui_key
        fi
        case $KEY in
        up | k)
            k=$sel
            while [ $k -gt 0 ]; do
                k=$((k - 1))
                [ "${M_KEYS[$k]:0:1}" != "-" ] && { sel=$k; break; }
            done
            ;;
        down | j)
            k=$sel
            while [ $k -lt $((n - 1)) ]; do
                k=$((k + 1))
                [ "${M_KEYS[$k]:0:1}" != "-" ] && { sel=$k; break; }
            done
            ;;
        pgup) sel=$((sel - avail)); [ $sel -lt 0 ] && sel=0 ;;
        pgdn) sel=$((sel + avail)); [ $sel -ge $n ] && sel=$((n - 1)) ;;
        home) sel=0 ;;
        end) sel=$((n - 1)) ;;
        space)
            if [ "$M_CHECKMODE" = 1 ]; then
                if [ "${M_CHECK[$sel]}" = 1 ]; then M_CHECK[$sel]=0; else M_CHECK[$sel]=1; fi
            fi
            ;;
        enter | right)
            [ "$KEY" = right ] && [ "$M_CHECKMODE" = 1 ] && continue
            REPLY_KEY=${M_KEYS[$sel]}
            return 0
            ;;
        r) [ -n "$M_REFRESH" ] && { "$M_REFRESH"; n=${#M_KEYS[@]}; [ $sel -ge $n ] && sel=$((n > 0 ? n - 1 : 0)); } ;;
        esc | q | left) REPLY_KEY='' ; return 1 ;;
        [1-9])
            # number keys pick the Nth selectable item
            local want=$KEY cnt=0
            for ((i = 0; i < n; i++)); do
                [ "${M_KEYS[$i]:0:1}" = "-" ] && continue
                cnt=$((cnt + 1))
                if [ $cnt = "$want" ]; then
                    sel=$i
                    if [ "$M_CHECKMODE" != 1 ]; then REPLY_KEY=${M_KEYS[$sel]}; return 0; fi
                fi
            done
            ;;
        esac
        [ $sel -lt 0 ] && sel=0
        while [ "${M_KEYS[$sel]:0:1}" = "-" ] && [ $sel -lt $((n - 1)) ]; do sel=$((sel + 1)); done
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
    local title=$1 text=$2 val=${3:-} secret=${4:-} validator=${5:-} err='' shown i
    local -a lines
    UI_TITLE=$title
    while :; do
        ui_size
        wrap_into lines "$W" "$text"
        UI_BODY=()
        for i in "${lines[@]}"; do UI_BODY+=("$i"); done
        UI_BODY+=("")
        if [ "$secret" = secret ]; then
            shown=$(printf '%*s' "${#val}" '')
            shown=${shown// /•}
            [ "$G_DOT" = '*' ] && shown=${shown//•/*}
        else
            shown=$val
        fi
        local fw=$((W - 6))
        if [ ${#shown} -ge $fw ]; then shown="${G_ELL}${shown: -$((fw - 2))}"; fi
        UI_BODY+=("  ${C_ACC}${G_TL}$(hr $((W - 6)))${G_TR}${C_0}")
        UI_BODY+=("  ${C_ACC}${G_V}${C_0} $(fit "${C_B}${shown}${C_0}${C_ACC}${G_BLOCK}${C_0}" $((W - 8))) ${C_ACC}${G_V}${C_0}")
        UI_BODY+=("  ${C_ACC}${G_BL}$(hr $((W - 6)))${G_BR}${C_0}")
        if [ -n "$err" ]; then
            UI_BODY+=("  ${C_ERR}${G_NO} ${err}${C_0}")
        fi
        UI_HINT="⏎ continue  esc back  ctrl-u clear"
        ui_draw
        ui_key
        case $KEY in
        enter)
            if [ -n "$validator" ]; then
                if ! err=$("$validator" "$val"); then continue; fi
            fi
            REPLY=$val
            return 0
            ;;
        esc) return 1 ;;
        backspace) val=${val%?}; err='' ;;
        ctrl-u) val='' ; err='' ;;
        ctrl-w) val=$(printf '%s' "$val" | sed 's/[^ ]* *$//'); err='' ;;
        space) val+=" " ;;
        resize | up | down | left | right | pgup | pgdn | home | end | tab | delete | unknown) ;;
        *) [ ${#KEY} = 1 ] && val+=$KEY ;;
        esac
    done
}

ui_confirm() { # TITLE TEXT [yes|no default] [YES_LABEL] [NO_LABEL]
    menu_reset
    menu_add yes "${4:-Yes}"
    menu_add no "${5:-No}"
    ui_menu "$1" "$2" "${3:-yes}" || return 1
    [ "$REPLY_KEY" = yes ]
}

# ui_msg TITLE TEXT [KIND ok|warn|err]: a message and "press any key".
ui_msg() {
    local -a lines
    local i icon=''
    UI_TITLE=$1
    case ${3:-} in
    ok) icon="${C_OK}${G_OK}${C_0} " ;;
    warn) icon="${C_WARN}${G_WARN}${C_0} " ;;
    err) icon="${C_ERR}${G_NO}${C_0} " ;;
    esac
    ui_size
    wrap_into lines "$((W - 2))" "$2"
    UI_BODY=()
    local first=1
    for i in "${lines[@]}"; do
        if [ $first = 1 ] && [ -n "$icon" ]; then UI_BODY+=("$icon$i"); first=0; else UI_BODY+=("  $i"); fi
    done
    UI_HINT="press any key"
    ui_draw
    ui_key
    [ "$KEY" = resize ] && ui_msg "$@"
    return 0
}

# ---- text viewer -------------------------------------------------------------
#
#   VIEW_LINES=(...); ui_view "Title" [REFRESH_FN] [SECONDS]
#
# Scrollable; REFRESH_FN rebuilds VIEW_LINES ('r', and every SECONDS when
# given; follows the end when the view was at the end).
ui_view() {
    local title=$1 refresh=${2:-} every=${3:-} top=0 avail n follow=0
    UI_TITLE=$title
    [ -n "$every" ] && follow=1
    while :; do
        ui_size
        avail=$((ROWS - 7))
        n=${#VIEW_LINES[@]}
        [ $follow = 1 ] && top=$((n - avail))
        [ $top -gt $((n - avail)) ] && top=$((n - avail))
        [ $top -lt 0 ] && top=0
        UI_BODY=("${VIEW_LINES[@]:$top:$avail}")
        local i
        for ((i = 0; i < ${#UI_BODY[@]}; i++)); do UI_BODY[$i]=$(fit "${UI_BODY[$i]}" "$W"); done
        UI_HINT="↑↓ pgup pgdn scroll  esc back"
        [ -n "$refresh" ] && UI_HINT="$UI_HINT  r refresh"
        UI_STEP="$((top + 1))-$((top + ${#UI_BODY[@]}))/$n"
        ui_draw
        UI_STEP=''
        if [ -n "$every" ]; then
            if ! ui_key "$every"; then "$refresh"; continue; fi
        else
            ui_key
        fi
        case $KEY in
        up | k) top=$((top - 1)); follow=0 ;;
        down | j) top=$((top + 1)) ;;
        pgup) top=$((top - avail)); follow=0 ;;
        pgdn | space) top=$((top + avail)) ;;
        home | g) top=0; follow=0 ;;
        end | G) top=$n; [ -n "$every" ] && follow=1 ;;
        r) [ -n "$refresh" ] && "$refresh" ;;
        esc | q | left | enter) return 0 ;;
        esac
        [ $top -ge $((n - avail)) ] && [ -n "$every" ] && follow=1
    done
}

# ---- steps with progress -----------------------------------------------------
#
#   steps_reset; step_add "Label" fn [args...]; steps_run "Title" ["Intro"]
#
# Runs each step in order with a spinner; their output goes to RUN_LOG. Stops
# at the first step that fails and shows the end of its output. Steps run in a
# subshell: pass results back through files in $RUN.
steps_reset() { S_LABELS=() S_CMDS=() S_STATE=(); }
step_add() {
    S_LABELS+=("$1")
    shift
    local q
    q=$(printf '%q ' "$@")
    S_CMDS+=("$q")
    S_STATE+=(todo)
}

steps_draw() {
    local title=$1 intro=$2 cur=$3 spin=$4 i mark
    local -a lines
    UI_TITLE=$title
    UI_BODY=()
    if [ -n "$intro" ]; then
        wrap_into lines "$W" "$intro"
        for i in "${lines[@]}"; do UI_BODY+=("$i"); done
        UI_BODY+=("")
    fi
    for ((i = 0; i < ${#S_LABELS[@]}; i++)); do
        case ${S_STATE[$i]} in
        ok) mark="${C_OK}${G_OK}${C_0}" ;;
        fail) mark="${C_ERR}${G_NO}${C_0}" ;;
        run) mark="${C_ACC}${G_SPIN[$spin]}${C_0}" ;;
        skip) mark="${C_D}-${C_0}" ;;
        *) mark="${C_D}${G_ODOT}${C_0}" ;;
        esac
        if [ "${S_STATE[$i]}" = run ]; then
            UI_BODY+=("  $mark ${C_B}${S_LABELS[$i]}${C_0}")
        elif [ "${S_STATE[$i]}" = todo ]; then
            UI_BODY+=("  $mark ${C_D}${S_LABELS[$i]}${C_0}")
        else
            UI_BODY+=("  $mark ${S_LABELS[$i]}")
        fi
    done
    if [ "$cur" -ge 0 ] && [ -s "$RUN_LOG" ]; then
        local last
        last=$(tail -n 1 "$RUN_LOG" 2>/dev/null | tr -d '\r' | cut -c1-$((W - 6)))
        UI_BODY+=("" "    ${C_D}${last}${C_0}")
    fi
    UI_HINT="working${G_ELL} (log: $RUN_LOG)"
    ui_draw
}

steps_run() {
    local title=$1 intro=${2:-} i pid rc spin=0
    : "${RUN_LOG:=$(mktemp /tmp/openfsdctl.XXXXXX)}"
    for ((i = 0; i < ${#S_LABELS[@]}; i++)); do
        S_STATE[$i]=run
        printf '\n== %s\n' "${S_LABELS[$i]}" >>"$RUN_LOG"
        if [ "${UI_ACTIVE:-0}" = 1 ]; then
            (eval "${S_CMDS[$i]}") >>"$RUN_LOG" 2>&1 </dev/null &
            pid=$!
            while kill -0 "$pid" 2>/dev/null; do
                steps_draw "$title" "$intro" "$i" "$spin"
                spin=$(((spin + 1) % ${#G_SPIN[@]}))
                ui_key 0.12 || true
            done
            wait "$pid"
            rc=$?
        else
            printf '%s %s%s%s\n' "${C_ACC}${G_ARROW}${C_0}" "$C_B" "${S_LABELS[$i]}" "$C_0" >&2
            (eval "${S_CMDS[$i]}") >>"$RUN_LOG" 2>&1 </dev/null
            rc=$?
        fi
        if [ $rc = 0 ]; then
            S_STATE[$i]=ok
        elif [ $rc = 3 ]; then
            S_STATE[$i]=skip
        else
            S_STATE[$i]=fail
            log "step failed: ${S_LABELS[$i]} (exit $rc)"
            if [ "${UI_ACTIVE:-0}" = 1 ]; then
                steps_draw "$title" "$intro" -1 0
                local -a tail_lines
                mapfile -t tail_lines < <(tail -n $((ROWS - 12 - ${#S_LABELS[@]})) "$RUN_LOG" | cut -c1-$((W - 4)))
                UI_BODY+=("" "  ${C_ERR}${G_NO} ${S_LABELS[$i]} failed.${C_0} The end of its output:" "")
                local l
                for l in "${tail_lines[@]}"; do UI_BODY+=("    ${C_D}${l}${C_0}"); done
                UI_HINT="press any key  (full log: $RUN_LOG)"
                ui_draw
                ui_key
            else
                printf '%s %s failed; the end of the log (%s):\n' "${C_ERR}${G_NO}${C_0}" "${S_LABELS[$i]}" "$RUN_LOG" >&2
                tail -n 25 "$RUN_LOG" | sed 's/^/    /' >&2
            fi
            return 1
        fi
    done
    if [ "${UI_ACTIVE:-0}" = 1 ]; then steps_draw "$title" "$intro" -1 0; fi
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

# rel_list [CHANNEL]: tag, published time and min_upgrade_from of each release
# on CHANNEL (default stable) with a bundle for this machine, in GitHub's
# order (newest first by date, not by version: rel_pick and rel_newest sort).
rel_json() { curl -fsSL -m 20 -H 'Accept: application/vnd.github+json' "$GH_API/releases?per_page=100"; }
rel_list() {
    local ch=${1:-stable} asset="openfsd-linux-${ARCH}.tar.gz" json
    # one request per check: REL_JSON_CACHE holds the answer within a run
    if [ -n "${REL_JSON_CACHE:-}" ]; then json=$REL_JSON_CACHE; else json=$(rel_json) || return 1; fi
    printf '%s' "$json" | jq -r --arg a "$asset" --arg ch "$ch" '
        .[] | select(.draft | not)
        | select((.prerelease | not) or $ch == "dev"
                 or ($ch == "beta" and (.tag_name | test("[.-]dev\\.[0-9]+$") | not)))
        | select([.assets[].name] | index($a))
        | [.tag_name, .published_at, (.body // "" | capture("min_upgrade_from: *(?<m>v[0-9A-Za-z.+-]+)").m // "")] | @tsv'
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

# rel_pick CURRENT [CHANNEL] [SOAK_HOURS]: the release to move to from CURRENT,
# or nothing. Skips releases younger than SOAK_HOURS, versions marked bad on
# this node and ones CURRENT may not upgrade to directly (min_upgrade_from);
# of the rest, the highest version.
rel_pick() {
    local cur=$1 ch=${2:-stable} soak=${3:-0} tag pub min t now_s bad best=''
    now_s=$(now)
    bad=$(conf_or BAD_VERSIONS "")
    while IFS=$'\t' read -r tag pub min; do
        [ -z "$tag" ] && continue
        ver_lt "$cur" "$tag" || continue
        list_has "$bad" "$tag" && continue
        t=$(date -d "$pub" +%s 2>/dev/null || echo 0)
        [ $((now_s - t)) -lt $((soak * 3600)) ] && continue
        if [ -n "$min" ] && ver_is_release "$cur" && ver_lt "$cur" "$min"; then continue; fi
        if [ -z "$best" ] || ver_lt "$best" "$tag"; then best=$tag; fi
    done < <(rel_list "$ch")
    [ -n "$best" ] || return 1
    printf '%s\n' "$best"
}

# rel_fetch TAG ARCH DIR: download and check a bundle; prints its path.
rel_fetch() {
    local tag=$1 dir=$3 asset="openfsd-linux-$2.tar.gz" want got
    mkdir -p "$dir"
    if [ "$tag" = latest ]; then
        fetch "https://github.com/$REPO/releases/latest/download/$asset" "$dir/$asset" || return 1
        fetch "https://github.com/$REPO/releases/latest/download/SHA256SUMS" "$dir/SHA256SUMS" || return 1
    else
        fetch "$GH_DL/$tag/$asset" "$dir/$asset" || return 1
        fetch "$GH_DL/$tag/SHA256SUMS" "$dir/SHA256SUMS" || return 1
    fi
    want=$(awk -v a="$asset" '$2 == a || $2 == "*" a {print $1}' "$dir/SHA256SUMS")
    got=$(sha256_of "$dir/$asset")
    if [ -z "$want" ] || [ "$want" != "$got" ]; then
        log "checksum mismatch for $asset ($got, want ${want:-none})"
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
    as_root install -m 0755 "$f" "$CTL.new" && as_root mv -f "$CTL.new" "$CTL"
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

# health: 0 when this node serves; HEALTH says why not.
health() {
    HEALTH=''
    if [ "$HAS_SYSTEMD" = 1 ] && ! systemctl is-active --quiet openfsd; then
        HEALTH="the service is $(systemctl is-active openfsd 2>/dev/null)"
        return 1
    fi
    if is_witness; then
        if ocluster status >/dev/null 2>&1; then return 0; fi
        HEALTH="the cluster does not answer"
        return 1
    fi
    local j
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

wait_healthy() { # [SECONDS]
    local deadline=$(($(now) + ${1:-90}))
    while [ "$(now)" -lt "$deadline" ]; do
        health && return 0
        # a unit that failed (gave up restarting) will not come back by itself
        if [ "$HAS_SYSTEMD" = 1 ] && systemctl is-failed --quiet openfsd; then
            log "the service failed: $(journalctl -u openfsd -n 3 --no-pager -o cat 2>/dev/null | tr '\n' ' ')"
            return 1
        fi
        sleep 1
    done
    log "not healthy after ${1:-90}s: $HEALTH"
    return 1
}

svc() { # start|stop|restart
    if [ "$HAS_SYSTEMD" = 1 ]; then as_root systemctl "$1" openfsd; else log "no systemd: $1 the server yourself"; return 1; fi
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
    svc restart || true
    if wait_healthy "${CFG_WAIT:-120}"; then
        log "configuration applied"
        return 0
    fi
    log "the server is not healthy with the new settings ($HEALTH): putting the old ones back"
    if [ -n "${CFG_SNAP:-}" ] && [ -f "$CFG_SNAP" ]; then
        root_fn put_file "$CFG_SNAP" "$ENVF"
        svc restart || true
        wait_healthy 60 || log "still not healthy after the rollback: $HEALTH"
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
    printf 'role=%s\nedge_id=%s\nregion=%s\n' "$(node_role)" "$(env_or OPENFSD_EDGE_ID "")" "$(env_or OPENFSD_REGION "")"
    printf 'http_base=%s\n' "$(http_base 2>/dev/null)"
    printf 'v2_listen=%s\nv2_host=%s\nhttp=%s\nfsd_legacy=%s\n' "$(env_or OPENFSD_V2_LISTEN 0.0.0.0:6810)" \
        "$(env_or OPENFSD_V2_PUBLIC_HOST "")" "$(http_addr)" "$(env_or OPENFSD_FSD_LEGACY 127.0.0.1:6809)"
    printf 'cluster_id=%s\ncluster_node=%s\nwitness=%s\n' "$(env_or OPENFSD_CLUSTER_ID "")" \
        "$(env_or OPENFSD_CLUSTER_NODE_ID "")" "$(is_witness && echo 1 || echo 0)"
    if health; then printf 'healthy=1\n'; else printf 'healthy=0\nhealth=%s\n' "$HEALTH"; fi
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
    printf 'update_available=%s\n' "$(cat "$(notice_file)" 2>/dev/null)"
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
cmd_firewall() {
    local p
    for p in $(fw_ports); do fw_open "$p"; done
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

# update_apply BUNDLE: install, restart, check; on failure go back to the
# binary that ran before and mark the version bad on this node.
update_apply() {
    local b=$1 d new old
    old=$(bin_version)
    d=$(bundle_unpack "$b") || return 1
    new=$(bin_version "$d/openfsd")
    rm -rf "$(dirname "$d")"
    if [ "$new" = "$old" ]; then
        log "already on $new"
        ctl_install_from_bundle "$b"
        return 0
    fi
    if in_cluster && [ "${UPDATE_FORCE:-0}" != 1 ] && ! cluster_spare_me; then
        log "not updating: $CLUSTER_WHY (bring it back first, or --force)"
        return 1
    fi
    if ! pre_update_backup "$old" && [ "${UPDATE_FORCE:-0}" != 1 ]; then
        log "not updating: the backup before it failed (--force to update anyway)"
        return 1
    fi
    log "updating $old -> $new"
    if in_cluster; then
        cluster_caught_up || log "warning: the cluster is not fully caught up ($CLUSTER_WHY)"
        cluster_step_down
    fi
    bundle_install "$b" || return 1
    svc restart || true
    if wait_healthy "${UPDATE_WAIT:-180}"; then
        if in_cluster && ! is_witness; then
            local i=0
            while ! cluster_caught_up && [ $i -lt 60 ]; do sleep 2; i=$((i + 1)); done
        fi
        KV_MODE=0640 as_root_kv set "$CONF" LAST_UPDATE "$(date -u +%Y-%m-%dT%H:%M:%SZ) $old -> $new"
        notice_settle "$new"
        log "updated to $new"
        return 0
    fi
    log "openfsd $new is not healthy ($HEALTH): going back to $old"
    rollback_binary
    KV_MODE=0640 as_root_kv set "$CONF" BAD_VERSIONS "$(list_add "$(conf_or BAD_VERSIONS "")" "$new")"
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

rollback_binary() {
    [ -x "$SHARE/openfsd.prev" ] || { log "no previous binary kept"; return 1; }
    local cur old level hi
    cur=$(bin_version)
    old=$(cat "$SHARE/openfsd.prev.version" 2>/dev/null)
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
    as_root cp -p "$BIN" "$SHARE/openfsd.rolledback"
    as_root install -m 0755 "$SHARE/openfsd.prev" "$BIN.new" && as_root mv -f "$BIN.new" "$BIN"
    as_root cp -p "$SHARE/openfsd.rolledback" "$SHARE/openfsd.prev"
    printf '%s\n' "$cur" | as_root tee "$SHARE/openfsd.prev.version" >/dev/null
    svc restart || true
    wait_healthy 120 && return 0
    pre_update_restore
}

# update_target [VERSION]: download the bundle for VERSION (or the newest
# release this node may move to) into the cache; prints its path.
update_target() {
    local want=${1:-} cur
    cur=$(bin_version)
    if [ -z "$want" ]; then
        want=$(rel_pick "$cur" "$(conf_or CHANNEL stable)" 0) || { log "openfsd $cur is up to date"; return 3; }
    fi
    rel_fetch "$want" "$ARCH" "$CACHE/$want"
}

cmd_update() {
    local bundle='' version='' force=0
    while [ $# -gt 0 ]; do
        case $1 in
        --bundle) bundle=$2; shift ;;
        --version) version=$2; shift ;;
        --force) force=1 ;;
        esac
        shift
    done
    installed || die "openfsd is not installed here"
    UPDATE_FORCE=$force
    if [ $force = 0 ] && ! health; then
        log "not updating: this node is not healthy ($HEALTH); --force to update anyway"
        return 1
    fi
    if [ -z "$bundle" ]; then
        bundle=$(update_target "$version")
        local rc=$?
        [ $rc = 3 ] && return 0
        [ $rc = 0 ] || return 1
    fi
    update_apply "$bundle"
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
# newer release, and left alone when GitHub cannot be reached.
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
notice_update() { # CURRENT [CHANNEL]
    local cur=$1 ch=${2:-$(conf_or CHANNEL stable)} t
    if ! ver_is_release "$cur"; then as_root rm -f "$(notice_file)"; return 0; fi
    REL_JSON_CACHE=$(rel_json) || { REL_JSON_CACHE=''; return 1; }
    if t=$(rel_pick "$cur" "$ch" 0); then
        [ "$(cat "$(notice_file)" 2>/dev/null)" = "$t" ] || { notice_write "$t"; log "update available: $t"; }
    else
        as_root rm -f "$(notice_file)"
    fi
}

cmd_auto_update() {
    local cur target pub idx stagger soak win h from to eligible
    exec 9>/run/openfsdctl-update.lock
    flock -n 9 || { log "another update is running"; return 0; }
    installed || return 0
    KV_MODE=0640 as_root_kv set "$CONF" LAST_CHECK "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    status() { KV_MODE=0640 as_root_kv set "$CONF" UPDATE_STATUS "$*"; log "auto-update: $*"; }
    cur=$(bin_version)
    if ! notice_update "$cur"; then status "GitHub could not be reached"; return 0; fi
    if [ "$(conf_or AUTO_UPDATE on)" != on ]; then
        status "automatic updates off$([ -s "$(notice_file)" ] && echo "; $(cat "$(notice_file)") is available")"
        return 0
    fi
    if ! ver_is_release "$cur"; then status "built from source ($cur): not updated automatically"; return 0; fi
    soak=$(conf_or SOAK_HOURS 24)
    target=$(rel_pick "$cur" "$(conf_or CHANNEL stable)" "$soak") || { status "up to date ($cur)"; return 0; }
    win=$(conf_or WINDOW any)
    if [ "$win" != any ]; then
        h=$((10#$(date +%H)))
        from=$((10#${win%-*})) to=$((10#${win#*-}))
        if { [ $from -le $to ] && { [ $h -lt $from ] || [ $h -ge $to ]; }; } ||
            { [ $from -gt $to ] && [ $h -lt $from ] && [ $h -ge $to ]; }; then
            status "$target waits for the update window $win"
            return 0
        fi
    fi
    idx=$(fleet_order_index)
    stagger=$(conf_or STAGGER_MIN 30)
    pub=$(rel_list "$(conf_or CHANNEL stable)" | awk -F'\t' -v t="$target" '$1==t{print $2}')
    eligible=$(($(date -d "$pub" +%s 2>/dev/null || echo 0) + soak * 3600 + idx * stagger * 60))
    if [ "$(now)" -lt "$eligible" ]; then
        status "$target waits for this node's turn ($(date -d "@$eligible" '+%Y-%m-%d %H:%M'))"
        return 0
    fi
    if ! health; then status "$target waits: this node is not healthy ($HEALTH)"; return 0; fi
    if in_cluster && ! cluster_caught_up; then status "$target waits: cluster not caught up ($CLUSTER_WHY)"; return 0; fi
    status "updating to $target"
    if cmd_update --version "$target"; then
        status "updated to $target"
    else
        status "update to $target failed and was rolled back"
        return 1
    fi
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
cmd_bundle() { # OUT
    local out=${1:-/tmp/openfsd-$(bin_version)-linux-$ARCH.tar.gz} d
    d=$(mktemp -d)
    mkdir "$d/openfsd"
    cp -p "$BIN" "$d/openfsd/openfsd"
    cp -p "$(self_script)" "$d/openfsd/install.sh"
    cp -p "$UNIT" "$d/openfsd/openfsd.service"
    [ -f "$SHARE/legacy-export.sh" ] && cp -p "$SHARE/legacy-export.sh" "$d/openfsd/"
    [ -f "$SHARE/release.json" ] && cp -p "$SHARE/release.json" "$d/openfsd/"
    bin_version >"$d/openfsd/VERSION"
    tar -czf "$out" -C "$d" openfsd
    rm -rf "$d"
    printf '%s\n' "$out"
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
        as_root bash -c "$(declare -f cmd_bundle bin_version self_file self_script); BIN=$BIN CTL=$CTL UNIT=$UNIT SHARE=$SHARE ARCH=$ARCH; cmd_bundle $cdir/$ver/openfsd-linux-$tarch.tar.gz" >/dev/null || return 1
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

# fleet_set_all KEY VALUE: one setting on every node, rolling.
fleet_set_all() {
    local n
    run_dir
    fleet_refresh
    steps_reset
    for n in $(fleet_rolling_order); do step_add "$n: $1" node_ctl "$n" set "$1=$2"; done
    steps_run "Change $1 everywhere"
}

# ----------------------------------------------------------------------------
# Server settings catalog: every environment variable the server reads (make
# ctl-check compares this list with the server's source). Fields:
#   KEY|GROUP|TYPE|LABEL|HELP
# TYPE: text, int, addr, dur, onoff, 01, list, secret, or enum:a,b,c. A
# setting whose GROUP is "-" is managed by openfsdctl (roles, clusters) and
# shown read-only.
# ----------------------------------------------------------------------------

catalog() {
    cat <<'CATALOG'
OPENFSD_V2_PUBLIC_HOST|Network|text|Public address|The name or IP address clients connect to; it is part of the join link.
OPENFSD_V2_LISTEN|Network|addr|v2 listen address|Encrypted v2 protocol (UDP). Default 0.0.0.0:6810; off disables it.
OPENFSD_HTTP_ADDR|Network|addr|Web listen address|Website and API. Default :8000; empty disables it. 127.0.0.1:8000 behind a reverse proxy.
OPENFSD_FSD_LEGACY|Network|addrs|Classic FSD listen address (officially unsupported)|Plaintext FSD for unmodified clients. Officially unsupported: unencrypted, no help with it, and it may go away in any release (docs/v2-server.md). 127.0.0.1:6809: this machine only, the default of a new server. 0.0.0.0:6809: everyone, the default after moving from an older openfsd, until your users have changed over. off: nobody. Several addresses with commas between them.
OPENFSD_FSD_ADDR|Network|addr|Classic FSD address (old name)|The same as the classic FSD listen address, officially unsupported like it; kept for older setups.
OPENFSD_TRUSTED_PROXY|Network|text|Trusted reverse proxy|The address of a reverse proxy whose X-Forwarded-For is believed (127.0.0.1 with HTTPS through Caddy).
OPENFSD_P2P|Network|onoff|Peer to peer|Server-vetted direct links between nearby pilots who both opt in (default off; not yet reviewed by outside security experts).
OPENFSD_P2P_RANGE_NM|Network|text|Peer-to-peer range (nm)|Pilots closer than this may peer (default 5, 0.5 to 50).
OPENFSD_P2P_PEERS|Network|int|Peers per pilot|Direct peers per pilot at most (default 8, 1 to 16).
OPENFSD_FLIGHT_PLAN_RELINK|Network|dur|Flight plan memory|A stored flight plan is attached again when its pilot reconnects with the same callsign within this time (default 24h).
OPENFSD_METAR_URL|Network|text|Weather reports|Where METARs come from: a URL with {station} for the airport's code, or off (default: the US National Weather Service; the server fetches them with curl).
OPENFSD_DEMO_PILOTS|Network|int|Demo traffic|Simulated aircraft the server flies itself, so you can see it working (0 = none, up to 1000).
OPENFSD_DEMO_CENTER|Network|text|Demo traffic centre|Where demo aircraft fly: LAT,LON (default 53.42,-6.27, Dublin Airport).
OPENFSD_SWEATBOX|Network|enum:auto,on,off|Sweatbox|Aircraft the server flies for controllers in training, steered by instructors (docs/sweatbox.md). auto (default): as an administrator switched it with the command "sweatbox on"; off at first.
OPENFSD_SWEATBOX_MIN_RATING|Network|int|Sweatbox: rating of instructors|The account rating it takes to steer the aircraft, 1 to 12 (8 = I1, the default). Set here, it wins over the command "sweatbox rating".
OPENFSD_SWEATBOX_SESSIONS|Limits|int|Sweatbox sessions|Training sessions at once (default 16, 1 to 64).
OPENFSD_SWEATBOX_AIRCRAFT|Limits|int|Sweatbox aircraft per session|Default 200, 1 to 500.
OPENFSD_SWEATBOX_TOTAL|Limits|int|Sweatbox aircraft in all|All sessions together (default 500, 1 to 2000).
OPENFSD_SWEATBOX_LIBRARY_MB|Limits|int|Sweatbox library (MB)|Airports, scenarios and saved sessions kept in the database, in all (default 64, 1 to 1024); an account may use an eighth of it.
OPENFSD_V2_MAX_SESSIONS|Limits|int|v2 sessions in total|More logins are refused as full (default 20000, 0 = no limit).
OPENFSD_V2_MAX_PER_IP|Limits|int|v2 sessions per address|Raise for events where many users share one address (default 16).
OPENFSD_V2_LOGINS_PER_MIN|Limits|int|v2 logins per address per minute|Also the burst (default 10). 0 lifts every per-address limit: load tests only.
OPENFSD_V2_HANDSHAKES_PER_S|Limits|int|New v2 connections per second|For everyone together, so a reconnect storm cannot starve the sessions already up (default 500 per handshake thread).
OPENFSD_FSD_MAX_CLIENTS|Limits|int|Classic FSD connections in total|Default 1024. Connecting this way is officially unsupported.
OPENFSD_FSD_MAX_PER_IP|Limits|int|Classic FSD connections per address|Default 16 (IPv6 per /64). Connecting this way is officially unsupported.
OPENFSD_FSD_LOGINS_PER_MIN|Limits|int|Classic FSD logins per address per minute|Default 10. Connecting this way is officially unsupported.
OPENFSD_FSD_IDLE_TIMEOUT|Limits|dur|Classic FSD idle time|A client that sends nothing for this long is disconnected (default 5m, 30s to 1d). Connecting this way is officially unsupported.
OPENFSD_AUTH_QUEUE|Limits|int|Password checks waiting|More logins are refused as busy (default 256).
OPENFSD_FSD_FLUSH_MS|Performance|int|Write batching (ms)|Relayed positions wait up to this long to share one write per client (default 25; 0 writes at once).
OPENFSD_FSD_FLUSH_LEADING|Performance|01|Leading write|1: a client written nothing for that long gets its next line at once (default 1).
OPENFSD_FSD_TIERS|Performance|text|Fast position tiers|default, off, or NM:MS,...,*:MS (see openfsd --help).
OPENFSD_FSD_WRITE_THREADS|Performance|int|Write threads|Threads sharing socket writes (default: one per CPU beyond the first, at most 7).
OPENFSD_OVERLOAD_LOOP_LAG_MS|Health|int|Overload: event loop lag (ms)|Not ready above this (default 500; 0 disables).
OPENFSD_OVERLOAD_STORE_MS|Health|int|Overload: database deadline (ms)|Default 2000.
OPENFSD_OVERLOAD_QUEUE|Health|int|Overload: jobs waiting|Default 256.
OPENFSD_OVERLOAD_BACKLOG_MB|Health|int|Overload: output queued (MB)|Default 256.
OPENFSD_OVERLOAD_SHED|Health|onoff|Refuse logins while overloaded|Default on.
OPENFSD_SHUTDOWN_GRACE_MS|Health|int|Shutdown grace (ms)|On stop, how long clients are given to be told and flushed (default 5000).
OPENFSD_METRICS_TOKEN|Health|secret|Metrics token|Bearer token for /metrics; without it, /metrics answers this machine only.
OPENFSD_BACKUP_DIR|Backups|text|Backup folder|Scheduled online backups go here.
OPENFSD_BACKUP_INTERVAL|Backups|dur|Backup interval|30m, 6h, 1d; off disables (default 6h with a folder).
OPENFSD_BACKUP_KEEP|Backups|int|Backups kept|Newest backups kept (default 12).
OPENFSD_DB|Storage|text|Database|A SQLite file, or postgres://... with a PostgreSQL build.
OPENFSD_STORE|Storage|text|Database (wins over the above)|The same as the database setting.
OPENFSD_UPDATE_NOTICE|-|text|Update notice file|The file naming a newer release, for the notice administrators get at login (openfsdctl writes it).
OPENFSD_V2_KEY|Storage|text|Server key file|The v2 static key; clients pin it, so keep it with the database.
OPENFSD_LOG_FILE|Storage|text|Log file|Append the log to a file instead of the journal.
OPENFSD_ROLE|-|enum:all,core,edge,relay|Role|all-in-one, core, edge or relay (managed from Network).
OPENFSD_CORE|-|list|Core links|Edges and relays: the core's join links.
OPENFSD_EDGE_KEYS|-|list|Edge keys|Core: keys of the edges and relays that may register.
OPENFSD_EDGE_ID|-|int|Edge number|Unique in the network.
OPENFSD_REGION|-|text|Region|A relay serves the edges of its region.
OPENFSD_RELAY_POLICY|Network|enum:auto,always,never|Relay policy|Edges: use relays for other regions (auto), always, or never.
OPENFSD_MARGIN_NM|Network|int|Edge margin (nm)|Edges subscribe this far beyond what clients see (default 30).
OPENFSD_CANARY|-|text|Canary|Synthetic probe clients (off).
OPENFSD_CLUSTER_ID|-|text|Cluster|The replicated group this node belongs to.
OPENFSD_CLUSTER_NODE_ID|-|int|Cluster member id|Never reused.
OPENFSD_CLUSTER_PEERS|-|list|Cluster members|id@ip:port#key[/role],...
OPENFSD_CLUSTER_LISTEN|-|addr|Cluster listen address|UDP, for cluster traffic.
OPENFSD_CLUSTER_DIR|-|text|Cluster directory|Raft log, snapshots and keys.
OPENFSD_CLUSTER_KEY|-|text|Cluster key file|Default: in the cluster directory.
OPENFSD_CLUSTER_SPARE_AFTER|Cluster|dur|Spare takes over after|A silent voter's vote goes to a spare after this long (default 5m; off).
CATALOG
}

cat_field() { catalog | awk -F'|' -v k="$1" -v f="$2" '$1==k{print $f}'; }

# validate KEY VALUE: prints a reason and fails when VALUE does not fit.
validate() {
    local k=$1 v=$2 t
    t=$(cat_field "$k" 3)
    [ -z "$v" ] && return 0
    case $t in
    int) case $v in *[!0-9]*) echo "a whole number"; return 1 ;; esac ;;
    01) case $v in 0 | 1) ;; *) echo "0 or 1"; return 1 ;; esac ;;
    onoff) case $v in on | off) ;; *) echo "on or off"; return 1 ;; esac ;;
    dur) case $v in off | 0 | [0-9]*[smhd] | [0-9]*ms | [0-9]*) ;; *) echo "a duration such as 90s, 30m, 6h, 1d (or off)"; return 1 ;; esac ;;
    addr)
        case $v in off) ;; *:[0-9]*) ;; *) echo "an address such as 0.0.0.0:6810, :8000 or off"; return 1 ;; esac
        ;;
    addrs)
        local a
        [ "$v" = off ] || for a in ${v//,/ }; do
            case $a in *:[0-9]*) ;; *) echo "off, an address such as 0.0.0.0:6809, or several with commas between them"; return 1 ;; esac
        done
        ;;
    enum:*)
        list_has "${t#enum:}" "$v" || { echo "one of ${t#enum:}"; return 1; }
        ;;
    esac
    case $v in *$'\n'*) echo "one line"; return 1 ;; esac
    return 0
}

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
        *=*) pairs+=("$kv") ;;
        *) die "expected KEY=VALUE, got: $kv" ;;
        esac
    done
    for kv in "${pairs[@]}"; do
        k=${kv%%=*} v=${kv#*=}
        case $k in OPENFSD_*) ;; *) die "not a server setting: $k" ;; esac
        local why
        why=$(validate "$k" "$v") || die "$k: expected $why"
    done
    cfg_begin
    for kv in "${pairs[@]}"; do
        k=${kv%%=*} v=${kv#*=}
        if [ "$(env_get "$k" 2>/dev/null)" != "$v" ] || ! env_get "$k" >/dev/null 2>&1; then
            if [ -z "$v" ] && [ "$k" != OPENFSD_HTTP_ADDR ]; then cfg_unset "$k"; else cfg_set "$k" "$v"; fi
            any=1
            log "set $k"
        fi
    done
    [ $any = 0 ] && { log "no change"; return 0; }
    [ $restart = 0 ] && return 0
    if [ $wait = 0 ]; then svc restart; return; fi
    cfg_commit
}
cmd_unset() {
    local k restart=1
    cfg_begin
    for k in "$@"; do
        case $k in --no-restart) restart=0; continue ;; esac
        cfg_unset "$k"
    done
    [ $restart = 1 ] && cfg_commit
    return 0
}
cmd_list_edit() { # add|del KEY ITEM [--no-restart]
    local op=$1 k=$2 item=$3 cur new
    cur=$(env_or "$k" "")
    if [ "$op" = add ]; then new=$(list_add "$cur" "$item"); else new=$(list_del "$cur" "$item"); fi
    [ "$new" = "$cur" ] && return 0
    if [ "${4:-}" = --no-restart ]; then cmd_set --no-restart "$k=$new"; else cmd_set "$k=$new"; fi
}

cmd_logs() { # [-f] [-n N]
    local follow=0 n=200
    while [ $# -gt 0 ]; do
        case $1 in -f) follow=1 ;; -n) n=$2; shift ;; esac
        shift
    done
    if [ $follow = 1 ]; then as_root journalctl -u openfsd -o cat -f -n "$n"; else as_root journalctl -u openfsd --no-pager -o short-iso -n "$n"; fi
}

cmd_backup() { # [FILE]
    local f=${1:-}
    if in_cluster; then
        f=${f:-$DATA/backups/openfsd-cluster-$(date +%Y%m%d-%H%M%S).db}
        as_root install -d -m 0700 -o "$SVC_USER" -g "$SVC_USER" "$(dirname "$f")"
        as_svc "$BIN" backup --db "$(cluster_dir)/store.db" "$f"
    else
        f=${f:-$DATA/backups/openfsd-$(date +%Y%m%d-%H%M%S).db}
        as_root install -d -m 0700 -o "$SVC_USER" -g "$SVC_USER" "$(dirname "$f")"
        as_svc "$BIN" backup --db "$(env_or OPENFSD_DB "$DATA/openfsd.db")" "$f"
    fi && log "backup: $f"
}
cmd_backups() { as_root sh -c "ls -1t '$DATA/backups'/*.db 2>/dev/null" | while read -r f; do
    printf '%s\t%s\t%s\n' "$(date -r "$f" '+%Y-%m-%d %H:%M' 2>/dev/null)" "$(du -h "$f" 2>/dev/null | cut -f1)" "$f"
done; }

# restore FILE: replace the database with a backup (single server only).
cmd_restore() {
    local f=$1 db kept rc
    in_cluster && die "a cluster member is restored by seeding a new group (docs/runbook.md)"
    as_root "$BIN" backup --check "$f" || die "$f fails the integrity check"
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
    local left='' data=0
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
    as_root rm -f "$UPD_SERVICE" "$UPD_TIMER" "$CTL"
    [ "$HAS_SYSTEMD" = 1 ] && as_root systemctl daemon-reload
    if [ "${1:-}" != --purge ]; then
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

cmd_status() {
    local k v
    while IFS='=' read -r k v; do printf '%-18s %s\n' "$k" "$v"; done < <(cmd_facts)
}

usage() {
    cat <<USAGE
openfsdctl: install and manage openfsd servers (docs/install.md)

  openfsdctl                     the console (or the installer on a new machine)
  openfsdctl install [--yes] [--name N] [--host H] [--domain D] [--server-name S]
                     [--legacy-fsd | --no-legacy-fsd] [--demo N] [--channel C]
                     [--version V | --bundle F | --source DIR|REF] [--migrate DATABASE | --fresh]
                     [--no-start] [--no-firewall] [--no-auto-update]
                     (--legacy-fsd opens port 6809 to classic clients: OFFICIALLY UNSUPPORTED, unencrypted;
                     docs/v2-server.md. A move from an older server keeps it open until you close it.)
  openfsdctl setup               run the setup questions again
  openfsdctl status | facts | health | version | link | key
  openfsdctl get KEY | set [--no-restart] KEY=VALUE... | unset KEY...
  openfsdctl start | stop | restart | logs [-f] [-n N]
  openfsdctl backup [FILE] | backups | restore FILE
  openfsdctl update [--version V | --bundle F] | rollback | auto-update
  openfsdctl auto-update-config [on|off] [--channel stable|beta|dev] [--window HH-HH] [--soak H] [--stagger MIN]
  openfsdctl migrate-legacy [DATABASE]   bring over an older server's accounts (its openfsd.db, an
                     export or a postgres:// address; without one, the older server on this machine)
  openfsdctl legacy-rollback     stop this server and start the older one it replaced again
  openfsdctl firewall | bundle [FILE] | uninstall [--purge]
  openfsdctl cluster ARGS        openfsd cluster ARGS with this node's settings
  openfsdctl fleet list | status | sync | push
  openfsdctl fleet add SSH --name N --role edge|relay|voter|witness|spare --host H [--region R] [--cluster-addr IP:PORT]
  openfsdctl fleet make-group --id ID --addr IP:PORT SSH2 NAME2 IP2:PORT HOST2 SSH3 NAME3 IP3:PORT HOST3 [voter|witness]
  openfsdctl fleet remove NAME | update [VERSION] | restart | set KEY=VALUE

SSH targets are user@host[:port]; keys only (BatchMode), root or passwordless sudo.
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
    RUN_LOG=${RUN_LOG:-$(mktemp /tmp/openfsdctl.XXXXXX)}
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
            while IFS='|' read -r k grp t label help; do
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
            fleet_set_all "$k" "$REPLY" && ui_msg "Done" "$k is set on every server." ok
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
        rollback) ui_confirm "Roll back?" "To $(cat "$SHARE/openfsd.prev.version" 2>/dev/null)." no "Roll back" "Cancel" && scr_apply "Roll back" rollback_binary ;;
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
    RUN_LOG=${RUN_LOG:-$(mktemp /tmp/openfsdctl.XXXXXX)}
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
    RUN_LOG=${RUN_LOG:-$(mktemp /tmp/openfsdctl.XXXXXX)}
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

cmd_auto_update_config() {
    while [ $# -gt 0 ]; do
        case $1 in
        on | off) as_root_kv set "$CONF" AUTO_UPDATE "$1" ;;
        --channel)
            ch_valid "${2:-}" || die "--channel takes stable, beta or dev"
            as_root_kv set "$CONF" CHANNEL "$2"
            shift
            ;;
        --window) as_root_kv set "$CONF" WINDOW "$2"; shift ;;
        --soak) as_root_kv set "$CONF" SOAK_HOURS "$2"; shift ;;
        --stagger) as_root_kv set "$CONF" STAGGER_MIN "$2"; shift ;;
        esac
        shift
    done
    cmd_auto_update_units
    printf 'auto_update=%s channel=%s window=%s soak_hours=%s stagger_min=%s\n' "$(conf_or AUTO_UPDATE on)" \
        "$(conf_or CHANNEL stable)" "$(conf_or WINDOW any)" "$(conf_or SOAK_HOURS 24)" "$(conf_or STAGGER_MIN 30)"
}

cmd_fleet() {
    local sub=${1:-list}
    shift || true
    run_dir
    case $sub in
    list) fleet_nodes | awk -F'\t' 'BEGIN{printf "%-16s %-26s %-8s %-24s %-6s %s\n","NAME","SSH","ROLE","HOST","EDGE","MEMBER"} {printf "%-16s %-26s %-8s %-24s %-6s %s\n",$1,$2,$3,$4,$5,$7}' ;;
    status)
        fleet_refresh
        local n
        printf '%-16s %-8s %-24s %-8s %s\n' NAME ROLE VERSION CLIENTS HEALTH
        for n in $(fleet_nodes | cut -f1); do
            printf '%-16s %-8s %-24s %-8s %s\n' "$n" "$(fleet_field "$n" 3)" "$(fleet_fact "$n" version)" "$(fleet_fact "$n" fsd_clients)" \
                "$([ "$(fleet_fact "$n" unreachable)" = 1 ] && echo unreachable || { [ "$(fleet_fact "$n" healthy)" = 1 ] && echo healthy || fleet_fact "$n" health; })"
        done
        ;;
    sync) fleet_sync && fleet_push ;;
    push) fleet_push ;;
    init) fleet_ensure_self "${1:-root@$(primary_ip)}" ;;
    add)
        local t=$1 name='' role=edge host='' region='' caddr=''
        shift
        while [ $# -gt 0 ]; do
            case $1 in --name) name=$2 ;; --role) role=$2 ;; --host) host=$2 ;; --region) region=$2 ;; --cluster-addr) caddr=$2 ;; esac
            shift 2
        done
        [ -n "$t" ] || die "fleet add SSH --name N --role R --host H"
        fleet_ensure_self "root@$(primary_ip)"
        name=${name:-$(ssh_to "$t" "hostname -s")}
        host=${host:-${t#*@}}
        fleet_add "$t" "$name" "$role" "$host" "$region" "$caddr"
        ;;
    make-group)
        local id='' addr=''
        while [ $# -gt 0 ]; do
            case $1 in --id) id=$2; shift 2 ;; --addr) addr=$2; shift 2 ;; *) break ;; esac
        done
        [ -n "$id" ] && [ -n "$addr" ] && [ $# -ge 8 ] || die "fleet make-group --id ID --addr IP:PORT SSH2 NAME2 IP2:PORT HOST2 SSH3 NAME3 IP3:PORT HOST3 [voter|witness]"
        fleet_ensure_self "root@$(primary_ip)"
        fleet_make_group "$id" "$addr" "$@"
        ;;
    remove) fleet_remove_node "$1" ;;
    update) fleet_update "${1:-$(fleet_version)}" ;;
    restart) fleet_restart ;;
    set) fleet_set_all "${1%%=*}" "${1#*=}" ;;
    *) usage; return 2 ;;
    esac
}

main() {
    ctl_consts
    sys_detect
    ui_glyphs
    ui_colors
    [ -t 2 ] || { C_0='' C_B='' C_D='' C_ACC='' C_ACC2='' C_OK='' C_WARN='' C_ERR='' C_SEL=''; }
    shopt -s extglob
    W_MOVER=$$
    unset RUN # ours, whatever the environment says: it is deleted at the end
    # a move from an older server that is cut short (Ctrl-C, a lost connection) brings that server back
    trap 'ui_stop; legacy_undo; run_clean' EXIT
    trap 'ui_stop; exit 130' INT TERM HUP
    local cmd=${1:-}
    [ $# -gt 0 ] && shift
    case $cmd in
    -y | --yes) ASSUME_YES=1; cmd_install --yes "$@" ;;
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
    setup) need_root; ui_open || die "the setup needs a terminal"; cmd_setup ;;
    console) need_root; ui_open || die "the console needs a terminal"; console ;;
    status) cmd_status ;;
    facts) cmd_facts ;;
    health) if health; then echo healthy; else echo "$HEALTH"; return 1; fi ;;
    version) bin_version ;;
    link) join_link ;;
    key) v2_pubkey ;;
    cluster-key) cluster_pubkey ;;
    get) env_get "$1"; echo ;;
    set) cmd_set "$@" ;;
    unset) cmd_unset "$@" ;;
    list-add) cmd_list_edit add "$@" ;;
    list-del) cmd_list_edit del "$@" ;;
    start)
        [ "$HAS_SYSTEMD" = 1 ] && as_root systemctl reset-failed openfsd 2>/dev/null # it may have given up
        svc start && wait_healthy 120
        ;;
    stop) svc stop ;;
    stop-disable) as_root systemctl disable --now openfsd ;;
    restart)
        if [ "${1:-}" != --force ] && ! cluster_spare_me; then die "not restarting: $CLUSTER_WHY (--force to restart anyway)"; fi
        cluster_step_down
        svc restart && wait_healthy 120
        ;;
    logs) cmd_logs "$@" ;;
    backup) cmd_backup "$@" ;;
    backups) cmd_backups ;;
    restore) [ -n "${1:-}" ] || die "restore FILE"; cmd_restore "$1" ;;
    update) cmd_update "$@" ;;
    rollback) rollback_binary ;;
    auto-update) cmd_auto_update ;;
    auto-update-config) cmd_auto_update_config "$@" ;;
    firewall) cmd_firewall ;;
    firewall-allow) fw_open "$1" "${2:-}" ;;
    cluster) ocluster "$@" ;;
    cluster-caught-up) if cluster_caught_up; then echo yes; else echo "$CLUSTER_WHY"; return 1; fi ;;
    migrate-legacy) cmd_migrate_legacy "$@" ;;
    legacy-rollback) cmd_legacy_rollback "$@" ;;
    bundle) cmd_bundle "$@" ;;
    fleet-receive) cmd_fleet_receive ;;
    fleet) cmd_fleet "$@" ;;
    uninstall) need_root; cmd_uninstall "$@" ;;
    help | -h | --help) usage ;;
    *) usage; return 2 ;;
    esac
}

# OPENFSDCTL_SOURCE_ONLY=1 loads the functions without running anything
# (tests/ctl/check.sh).
if [ -z "${OPENFSDCTL_SOURCE_ONLY:-}" ]; then main "$@"; fi
