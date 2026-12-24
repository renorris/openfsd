#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The one change to the vendored GLFW (third_party/glfw/README.md): cuts the
# function that chooses a window's pixel format on Windows out of the file as
# it is and out of the original, and has pixelformat.c compare what they
# choose from made-up lists. Runs anywhere; it needs no Windows.
#
#   tests/gui/pixelformat.sh DIR-FOR-BUILD-FILES
set -euo pipefail
cd "$(dirname "$0")/../.."
out=${1:?usage: tests/gui/pixelformat.sh DIR}
upstream=48c2cad35265f7311146182ec4ad811f551929cb6847ef3a0653abbedec88bf8 # wgl_context.c of GLFW 3.4
src=third_party/glfw/src
mkdir -p "$out"
sed '/openfsd: begin/,/openfsd: end/d' $src/wgl_context.c >"$out/original.c"
python3 -I -c 'import hashlib,sys
sys.exit(hashlib.sha256(open(sys.argv[1],"rb").read()).hexdigest() != sys.argv[2])' "$out/original.c" $upstream ||
    { echo "FAIL wgl_context.c without the marked lines is not GLFW's own file"; exit 1; }
part() { sed -n '/^static int findPixelFormatAttribValueWGL/,/^#undef FIND_ATTRIB_VALUE/p' "$1"; }
part "$out/original.c" >"$out/choose_original.inc"
part $src/wgl_context.c >"$out/choose_openfsd.inc"
sed -n '/^const _GLFWfbconfig\* _glfwChooseFBConfig/,/^}/p' $src/context.c >"$out/closest.inc"
grep -E '^#define WGL_[A-Z_]+ +0x' $src/win32_platform.h >"$out/wgl.inc"
${CC:-cc} -std=c99 -D_DEFAULT_SOURCE -O1 -w -I"$out" -I$src -Ithird_party/glfw/include -o "$out/pixelformat" tests/gui/pixelformat.c
"$out/pixelformat"
