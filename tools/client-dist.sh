#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Package the GUI client for a release (docs/client.md, "Install"). Run by
# .github/workflows/release.yml after `make client` (or `make client-windows`)
# built it with VERSION set:
#
#   tools/client-dist.sh PLATFORM VERSION BINARY OUTDIR
#
# Client adapters are not in it: they are files of the same release
# (tools/adapters-build.sh), and the client gets them when they are wanted.
#
# PLATFORM is macos, windows-x86_64, linux-x86_64 or linux-aarch64. OUTDIR gets:
#   macos           openfsd-client-macos.zip (the .app; what updates download)
#                   openfsd-client-macos.dmg (the installer: drag to Applications)
#   windows-x86_64  openfsd-client-windows-x86_64.exe (what updates download)
#                   openfsd-client-setup-windows-x86_64.exe (the installer, with makensis)
#   linux-*         openfsd-client-linux-ARCH (what updates download)
#                   openfsd-client-linux-ARCH.tar.gz (the binary, install.sh, a .desktop file)
# and, with build/release-sign and OPENFSD_RELEASE_SIGNING_KEY set, the signed
# manifest updates check: openfsd-client-PLATFORM.manifest and .manifest.sig.
set -euo pipefail

plat=$1 version=$2 bin=$3 out=$4
here=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$out"
out=$(cd "$out" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
update_file=
# icon ico|icns: draws it (tools/icon.c) and says where it is
icon() { "${MAKE:-make}" -s -C "$here" BUILD=build "build/gen/openfsd.$1" >&2 && echo "$here/build/gen/openfsd.$1"; }

# The licences of what is built into the client have to come with every copy: they are in the program
# itself (--licenses), which is all that an update or the bare program is, and a file in each package.
"${MAKE:-make}" -s -C "$here" BUILD=build build/gen/third-party-licenses.txt >&2
notices=$here/build/gen/third-party-licenses.txt
python3 -I -c 'import sys
sys.exit(open(sys.argv[2], "rb").read() not in open(sys.argv[1], "rb").read())' "$bin" "$notices" ||
    { echo "client-dist: $bin does not have the licences in $notices" >&2; exit 1; }

case $plat in
macos)
    app="$work/openfsd-client.app"
    mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources"
    cp "$bin" "$app/Contents/MacOS/openfsd-client"
    chmod 0755 "$app/Contents/MacOS/openfsd-client"
    icns=$(icon icns)
    cp "$icns" "$app/Contents/Resources/openfsd.icns"
    cp "$notices" "$app/Contents/Resources/"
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
	<key>CFBundleIconFile</key>
	<string>openfsd</string>
	<key>CFBundleIdentifier</key>
	<string>org.openfsd.client</string>
	<key>CFBundleName</key>
	<string>openfsd client</string>
	<key>CFBundlePackageType</key>
	<string>APPL</string>
	<key>CFBundleShortVersionString</key>
	<string>$short</string>
	<key>CFBundleURLTypes</key>
	<array>
		<dict>
			<key>CFBundleURLName</key>
			<string>openfsd join link</string>
			<key>CFBundleTypeRole</key>
			<string>Viewer</string>
			<key>CFBundleURLSchemes</key>
			<array>
				<string>openfsd</string>
			</array>
		</dict>
	</array>
	<key>CFBundleVersion</key>
	<string>$version</string>
	<key>LSMinimumSystemVersion</key>
	<string>11.0</string>
	<key>NSHighResolutionCapable</key>
	<true/>
	<key>NSMicrophoneUsageDescription</key>
	<string>openfsd uses the microphone for voice on the radio.</string>
</dict>
</plist>
PLIST
    # ad hoc signature: Apple silicon runs only signed code (no Developer ID:
    # the first start needs Privacy & Security > Open Anyway, docs/client.md)
    update_file=openfsd-client-macos.zip
    rm -f "$out/$update_file" "$out/openfsd-client-macos.dmg"
    mkdir "$work/dmg"
    ln -s /Applications "$work/dmg/Applications"
    if [ "$(uname -s)" = Darwin ]; then
        codesign --force --sign - "$app/Contents/MacOS/openfsd-client"
        codesign --force --sign - "$app"
        (cd "$work" && ditto -c -k --keepParent openfsd-client.app "$out/$update_file")
        cp -R "$app" "$work/dmg/"
        hdiutil create -quiet -volname "openfsd client" -srcfolder "$work/dmg" -format UDZO -ov \
            "$out/openfsd-client-macos.dmg"
    else # without Apple's tools: tools/macos/tools.sh, zip and xorriso
        "${RCODESIGN:-rcodesign}" sign "$app"
        (cd "$work" && zip -qrX "$out/$update_file" openfsd-client.app)
        cp -R "$app" "$work/dmg/"
        xorriso -as mkisofs -quiet -R -D -dir-mode 0755 -V "openfsd client" -o "$work/raw.iso" "$work/dmg"
        python3 -I "$here/tools/macos/dmg.py" "$work/raw.iso" "$out/openfsd-client-macos.dmg"
    fi
    ;;
windows-x86_64)
    update_file=openfsd-client-windows-x86_64.exe
    cp "$bin" "$out/$update_file"
    if command -v makensis >/dev/null; then
        cp "$bin" "$work/openfsd-client.exe"
        cp "$here/LICENSE" "$work/LICENSE.txt"
        cp "$notices" "$work/"
        ico=$(icon ico)
        makensis -V2 -DVERSION="$version" -DSRC="$work" -DICON="$ico" -DOUT="$out/openfsd-client-setup-windows-x86_64.exe" \
            "$here/tools/client-setup.nsi"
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
    cp "$here/LICENSE" "$notices" "$d/"
    cat >"$d/install.sh" <<'SH'
#!/bin/sh
# Install openfsd client for this user: ~/.local/lib/openfsd-client, a
# command in ~/.local/bin and an entry in the applications menu. It updates
# itself there (docs/client.md). Remove with: sh install.sh --remove
set -e
lib="$HOME/.local/lib/openfsd-client" bin="$HOME/.local/bin" apps="${XDG_DATA_HOME:-$HOME/.local/share}/applications"
if [ "${1:-}" = --remove ]; then
    rm -rf "$lib" "$bin/openfsd-client" "$apps/openfsd-client.desktop"
    update-desktop-database "$apps" 2>/dev/null || true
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
Comment=Fly and control on an openfsd network
Exec=$lib/openfsd-client %u
Terminal=false
Categories=Game;Simulation;
StartupWMClass=openfsd-client
MimeType=x-scheme-handler/openfsd;
DESKTOP
# join links (openfsd://) in a browser open it
xdg-mime default openfsd-client.desktop x-scheme-handler/openfsd 2>/dev/null || true
update-desktop-database "$apps" 2>/dev/null || true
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
    "$rs" manifest "$version" "$plat" "$out/$update_file" >"$m"
    "$rs" sign "$m" >"$m.sig"
    echo "client-dist: signed $m"
else
    echo "client-dist: OPENFSD_RELEASE_SIGNING_KEY not set: no manifest (clients will not update to this build)" >&2
fi
ls -l "$out"
