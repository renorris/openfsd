#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Compilers for macOS on any system, and what there is to link with: tools/macos/cc.sh DIR
# leaves in DIR
#   cc-aarch64, cc-x86_64   zig's clang for macOS 11 and newer, with our own declarations of Apple's frameworks (include/)
#   ar                      its archiver: another system's does not know these object files
#   sdk/                    stubs of the frameworks (stubs.txt): link with -FDIR/sdk/Frameworks -LDIR/sdk/usr/lib
# ZIG is how to call zig (default: python3 -m ziglang); tools.sh gets it.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
dir=$(cd "$1" && pwd)
python3 -I "$here/stubs.py" "$dir/sdk"
printf '#!/bin/sh\nexec %s ar "$@"\n' "${ZIG:-python3 -m ziglang}" >"$dir/ar"
chmod +x "$dir/ar"
for arch in aarch64 x86_64; do
    cat >"$dir/cc-$arch" <<CC
#!/bin/sh
exec ${ZIG:-python3 -m ziglang} cc -target $arch-macos.11.0 -UNDEBUG -fstack-protector-strong -isystem "$here/include" "\$@"
CC
    chmod +x "$dir/cc-$arch"
done
