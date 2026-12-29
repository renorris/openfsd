#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# On a Mac with the Xcode command line tools: our own declarations of macOS'
# frameworks (include/) against Apple's. Each file that uses them is compiled
# with either, by the same compiler with the same options, for both processors.
# The instructions, constants, strings, selectors and method types have to be
# the same, and stubs.txt has to name the library that has each symbol.
#
#   tools/macos/check.sh        (make macos-check)
set -euo pipefail
cd "$(dirname "$0")/../.."
[ "$(uname -s)" = Darwin ] || { echo "macos-check: NOT RUN: it needs a Mac"; exit 0; }
sdk=$(xcrun --show-sdk-path)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fails=0
files="third_party/glfw/src/cocoa_init.m third_party/glfw/src/cocoa_joystick.m third_party/glfw/src/cocoa_monitor.m
    third_party/glfw/src/cocoa_window.m third_party/glfw/src/cocoa_time.c third_party/glfw/src/nsgl_context.m
    third_party/glfw/src/vulkan.c third_party/glfw/src/window.c src/gui/platform.c src/gui/backend_glfw.c src/audio/ma_impl.c adapters/coreclr/launch.c"
# What a file came to: its instructions, what they refer to and in which order, its data, the
# selectors it sends, and its own methods with their types. The descriptions of protocols are left
# out: ours have only the methods in use, and macOS has the real ones. They also shift addresses and
# the numbers the compiler gives to names, so those are left out too.
shape() {
    xcrun objdump -d -r --no-show-raw-insn --no-leading-addr "$1" | sed -E '1,2d; s/^[[:space:]]*[0-9a-f]{16}:/@/
        s/(OBJC_SELECTOR_REFERENCES_|OBJC_METH_VAR_NAME_|OBJC_CLASSLIST_REFERENCES_\$_|OBJC_CLASSLIST_SUP_REFS_\$_|OBJC_CLASS_NAME_|l_\.str|l__unnamed_cfstring_|l_switch\.table\.[A-Za-z_]+)\.[0-9]+/\1/
        s/0x[0-9a-f]+\(%rip\)(.*)## 0x.*/N(%rip)\1/'
    otool -tvV "$1" | grep -oE '(Objc [a-z ]+ref|Objc message|literal pool for): .*' || true
    for s in __TEXT:__const __TEXT:__cstring __TEXT:__ustring __TEXT:__literal4 __TEXT:__literal8 __TEXT:__literal16; do
        otool -v -s "${s%:*}" "${s#*:}" "$1" | sed -E '1d; s/^[0-9a-f]+//; s/^ +external reloc/external reloc/'
    done
    # on Intel the addresses in it are part of the bytes
    if [ "$arch" = arm64 ]; then otool -v -s __DATA __data "$1" | sed -E '1d; s/^[0-9a-f]+//'; fi
    otool -v -s __DATA __objc_selrefs "$1" | grep -oE '__objc_methname:.*' | sort || true
    otool -oV "$1" | awk '$1 == "name" { n = $NF } $1 == "types" { t = $NF } $1 == "imp" && $NF != "0x0" && $2 != "0x0" { print n, t }' | sort
    nm -um "$1" | sort
}
for arch in arm64 x86_64; do
    for f in $files; do
        o=$work/$arch-$(basename "$f")
        flags=(-target "$arch-apple-macos11" -isysroot "$sdk" -O2 -w -DOPENFSD_VERSION='"x"' -Isrc -Ibuild/gen
            -Ithird_party/nuklear -Ithird_party/glfw/include -Ithird_party/miniaudio)
        case $f in third_party/*) flags+=(-D_GLFW_COCOA) ;; src/audio/*) flags+=(-std=gnu99) ;; adapters/*) flags+=(-std=c99 -D_DARWIN_C_SOURCE -I.) ;; *) flags+=(-std=c99 -D_POSIX_C_SOURCE=200809L) ;; esac
        clang "${flags[@]}" -c -o "$o.apple.o" "$f"
        clang "${flags[@]}" -Werror=implicit-function-declaration -Werror=objc-method-access -Werror=undeclared-selector \
            -Itools/macos/include -c -o "$o.ours.o" "$f"
        shape "$o.apple.o" >"$o.apple"
        shape "$o.ours.o" >"$o.ours"
        if cmp -s "$o.apple" "$o.ours"; then
            echo "same     $arch $f ($(wc -l <"$o.apple" | tr -d ' ') lines)"
        else
            echo "DIFFERS  $arch $f"
            { diff "$o.apple" "$o.ours" || true; } | sed -n "1,${DIFF_LINES:-12}s/^/    /p"
            fails=$((fails + 1))
        fi
    done
done
python3 -I tools/macos/stubs.py --check "$sdk" || fails=$((fails + 1))
echo "macos-check: $fails differences"
[ "$fails" = 0 ]
