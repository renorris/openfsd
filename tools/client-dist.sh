#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Package the GUI client for a release (docs/client.md, "Install"). Run by
# .github/workflows/release.yml (and macos.yml for macOS) after `make client`
# (or `make client-windows`) built it with VERSION set:
#
#   tools/client-dist.sh PLATFORM VERSION BINARY OUTDIR [ADAPTERS]
#
# ADAPTERS (Windows): a directory with one directory of built files per client
# adapter (src/gui/adapters.h), e.g. ADAPTERS/vpilot from adapters/vpilot/build.ps1.
# Each becomes openfsd-adapter-ID-PLATFORM.zip (stored, not compressed: the
# client unpacks it itself), a component of the installer, and an adapter line
# of the manifest.
#
# PLATFORM is macos, windows-x86_64, linux-x86_64 or linux-aarch64. OUTDIR gets:
#   macos           openfsd-client-macos.zip (the .app; what updates download)
#                   openfsd-client-macos.dmg (the installer: drag to Applications)
#   windows-x86_64  openfsd-client-windows-x86_64.exe (what updates download)
#                   openfsd-client-setup-windows-x86_64.exe (the installer, with makensis)
#                   openfsd-adapter-ID-windows-x86_64.zip for each adapter
#   linux-*         openfsd-client-linux-ARCH (what updates download)
#                   openfsd-client-linux-ARCH.tar.gz (the binary, install.sh, a .desktop file)
# and, with build/release-sign and OPENFSD_RELEASE_SIGNING_KEY set, the signed
# manifest updates check: openfsd-client-PLATFORM.manifest and .manifest.sig.
set -euo pipefail

plat=$1 version=$2 bin=$3 out=$4 adapters=${5:-}
here=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$out"
out=$(cd "$out" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
update_file=
adapter_args=() # ID=ZIP for release-sign manifest

# a directory as a zip of stored entries, sorted, with fixed times (reproducible)
stored_zip() {
    python3 - "$1" "$2" <<'PY'
import os, sys, zipfile
src, dst = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(dst, "w", compression=zipfile.ZIP_STORED) as z:
    for root, dirs, files in os.walk(src):
        dirs.sort()
        for f in sorted(files):
            p = os.path.join(root, f)
            info = zipfile.ZipInfo(os.path.relpath(p, src).replace(os.sep, "/"), (2026, 1, 1, 0, 0, 0))
            info.external_attr = 0o644 << 16
            with open(p, "rb") as fh:
                z.writestr(info, fh.read())
PY
}

if [ -n "$adapters" ]; then
    for d in "$adapters"/*/; do
        [ -d "$d" ] || continue
        id=$(basename "$d")
        z="$out/openfsd-adapter-$id-$plat.zip"
        stored_zip "$d" "$z"
        adapter_args+=("$id=$z")
        echo "client-dist: adapter $id: $(basename "$z")"
    done
fi

case $plat in
macos)
    app="$work/openfsd-client.app"
    mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources"
    cp "$bin" "$app/Contents/MacOS/openfsd-client"
    chmod 0755 "$app/Contents/MacOS/openfsd-client"
    short=${version#v}
    short=${short%%-*}
    cat >"$app/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleDisplayName</key>
	<string>openfsd client</string>
	<key>CFBundleExecutable</key>
	<string>openfsd-client</string>
	<key>CFBundleIdentifier</key>
	<string>org.openfsd.client</string>
	<key>CFBundleName</key>
	<string>openfsd client</string>
	<key>CFBundlePackageType</key>
	<string>APPL</string>
	<key>CFBundleShortVersionString</key>
	<string>$short</string>
	<key>CFBundleVersion</key>
	<string>$version</string>
	<key>LSMinimumSystemVersion</key>
	<string>11.0</string>
	<key>NSHighResolutionCapable</key>
	<true/>
</dict>
</plist>
PLIST
    # ad hoc signature: Apple silicon runs only signed code (no Developer ID:
    # the first start needs right-click > Open, docs/client.md)
    codesign --force --sign - "$app/Contents/MacOS/openfsd-client"
    codesign --force --sign - "$app"
    update_file=openfsd-client-macos.zip
    (cd "$work" && ditto -c -k --keepParent openfsd-client.app "$out/$update_file")
    mkdir "$work/dmg"
    cp -R "$app" "$work/dmg/"
    ln -s /Applications "$work/dmg/Applications"
    hdiutil create -quiet -volname "openfsd client" -srcfolder "$work/dmg" -format UDZO -ov \
        "$out/openfsd-client-macos.dmg"
    ;;
windows-x86_64)
    update_file=openfsd-client-windows-x86_64.exe
    cp "$bin" "$out/$update_file"
    if command -v makensis >/dev/null; then
        cp "$bin" "$work/openfsd-client.exe"
        cp "$here/LICENSE" "$work/LICENSE.txt"
        nsis_adapters=()
        [ -d "$adapters/vpilot" ] && nsis_adapters+=("-DADAPTER_VPILOT=$(cd "$adapters/vpilot" && pwd)")
        makensis -V2 -DVERSION="$version" -DSRC="$work" -DOUT="$out/openfsd-client-setup-windows-x86_64.exe" \
            ${nsis_adapters[@]+"${nsis_adapters[@]}"} "$here/tools/client-setup.nsi"
    else
        echo "client-dist: makensis not found: no installer" >&2
    fi
    ;;
linux-*)
    update_file=openfsd-client-$plat
    cp "$bin" "$out/$update_file"
    chmod 0755 "$out/$update_file"
    d="$work/openfsd-client-$plat"
    mkdir -p "$d"
    cp "$bin" "$d/openfsd-client"
    chmod 0755 "$d/openfsd-client"
    cp "$here/LICENSE" "$d/"
    cat >"$d/install.sh" <<'SH'
#!/bin/sh
# Install openfsd client for this user: ~/.local/lib/openfsd-client, a
# command in ~/.local/bin and an entry in the applications menu. It updates
# itself there (docs/client.md). Remove with: sh install.sh --remove
set -e
lib="$HOME/.local/lib/openfsd-client" bin="$HOME/.local/bin" apps="${XDG_DATA_HOME:-$HOME/.local/share}/applications"
if [ "${1:-}" = --remove ]; then
    rm -rf "$lib" "$bin/openfsd-client" "$apps/openfsd-client.desktop"
    echo "removed openfsd client (settings stay in ~/.openfsd-client)"
    exit 0
fi
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$lib" "$bin" "$apps"
cp "$here/openfsd-client" "$lib/openfsd-client.new" && chmod 0755 "$lib/openfsd-client.new"
mv -f "$lib/openfsd-client.new" "$lib/openfsd-client"
ln -sf "$lib/openfsd-client" "$bin/openfsd-client"
cat >"$apps/openfsd-client.desktop" <<DESKTOP
[Desktop Entry]
Type=Application
Name=openfsd client
Comment=Watch an openfsd network
Exec=$lib/openfsd-client
Terminal=false
Categories=Game;Simulation;
DESKTOP
echo "installed openfsd client: run openfsd-client, or find it in your applications menu"
SH
    chmod 0755 "$d/install.sh"
    tar -C "$work" -czf "$out/openfsd-client-$plat.tar.gz" "openfsd-client-$plat"
    ;;
*)
    echo "client-dist: unknown platform $plat" >&2
    exit 2
    ;;
esac

if [ -n "${OPENFSD_RELEASE_SIGNING_KEY:-}" ]; then
    rs=${RELEASE_SIGN:-$here/build/release-sign}
    m="$out/openfsd-client-$plat.manifest"
    "$rs" manifest "$version" "$plat" "$out/$update_file" ${adapter_args[@]+"${adapter_args[@]}"} >"$m"
    "$rs" sign "$m" >"$m.sig"
    echo "client-dist: signed $m"
else
    echo "client-dist: OPENFSD_RELEASE_SIGNING_KEY not set: no manifest (clients will not update to this build)" >&2
fi
ls -l "$out"
