#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Downloads what tools/macos/build.sh and tools/client-dist.sh need to make the
# macOS client on Linux, each checked against the checksum here, and prints the
# settings they read:
#
#   eval "$(tools/macos/tools.sh DIR)"
#
#   zig 0.17.1             compiler and linker, from PyPI (as a Python package)
#   apple-codesign 0.29.0  joins the two programs and signs, from its GitHub releases
set -euo pipefail
dir=${1:?usage: tools/macos/tools.sh DIR}
mkdir -p "$dir"
dir=$(cd "$dir" && pwd)
case $(uname -sm) in
"Linux x86_64")
    zig=59/e3/2a34676370a11c36b7cd04ffb2439c1089c0530cf4b01408c77cf7f8d9c3/ziglang-0.17.1-py3-none-manylinux_2_12_x86_64.manylinux2010_x86_64.musllinux_1_1_x86_64.whl
    zig_sum=ea6cc5d87b033cf0aedfbc8f9549a908cae6c50ac31f1698188fa48a74524b54
    sign=apple-codesign-0.29.0-x86_64-unknown-linux-musl
    sign_sum=dbe85cedd8ee4217b64e9a0e4c2aef92ab8bcaaa41f20bde99781ff02e600002
    ;;
"Linux aarch64")
    zig=91/72/bb7c4f098ba3e535fa2ebefd9f26327ba63fb0672562959255cb5dd37aff/ziglang-0.17.1-py3-none-manylinux_2_17_aarch64.manylinux2014_aarch64.musllinux_1_1_aarch64.whl
    zig_sum=b7c5f02fccd40f89b999ee16a1f5ddced56e6182370f8affe494bcf8a28cf07e
    sign=apple-codesign-0.29.0-aarch64-unknown-linux-musl
    sign_sum=4af92c87ddf52f5f2d1258a3b4e56c7dcb8f1b2468df744976c5f139e031961f
    ;;
*)
    echo "macos tools: for Linux on x86_64 and aarch64; on a Mac, make client and tools/client-dist.sh need only Xcode's tools" >&2
    exit 1
    ;;
esac
# get FILE URL SHA256
get() {
    [ -f "$dir/$1" ] && echo "$3  $dir/$1" | sha256sum -c --status && return
    curl -fsSL --retry 5 --retry-all-errors -o "$dir/$1.part" "$2"
    echo "$3  $dir/$1.part" | sha256sum -c --quiet >&2 || { echo "macos tools: $1 is not the file we know" >&2; exit 1; }
    mv "$dir/$1.part" "$dir/$1"
}
get ziglang.whl "https://files.pythonhosted.org/packages/$zig" "$zig_sum" &
get apple-codesign.tar.gz "https://github.com/indygreg/apple-platform-rs/releases/download/apple-codesign%2F0.29.0/$sign.tar.gz" "$sign_sum" &
wait -n
wait -n
rm -rf "$dir/zig" "$dir/$sign"
mkdir "$dir/zig"
python3 -I -m zipfile -e "$dir/ziglang.whl" "$dir/zig"
chmod 0755 "$dir/zig/ziglang/zig"
tar -xzf "$dir/apple-codesign.tar.gz" -C "$dir"
printf 'export ZIG=%q RCODESIGN=%q\n' "$dir/zig/ziglang/zig" "$dir/$sign/rcodesign"
