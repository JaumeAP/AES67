#!/bin/bash
#
# build-dmg.sh
# AES67 macOS Driver
# Wraps the installer in a disk image.
#
# One thing to open, not two to drag: AES67Install.app carries the Manager and
# the Controller inside it, shows a tick per application, and makes the machine
# match the ticks -- installing what is ticked, removing what is not, and, from
# its own button, taking everything off including the driver and the PTP
# daemon. AES67Uninstall.app rides along for whoever wants the removal alone.
#
# That is the whole of the delivery. There is no package that writes to
# /Library or /usr/local. The Manager carries the driver, the PTP daemon and
# the daemon's LaunchDaemon plist. Its Install button copies the driver into
# /Library, asking for privileges once, and registers the daemon with macOS,
# which runs it from inside the app.
#
# Two applications in the installer, because they are one delivery and two jobs:
# the Manager is about this machine and the Controller about the network. The
# Controller needs no driver to be useful, and whoever only routes a plant ticks
# that one alone. The Uninstaller is separate on purpose: removing should not
# require opening the thing being removed, or having it still there at all.
#
set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
DRIVER_PACKAGE="$(cd "$SCRIPT_DIR/../aes67-macos-driver" && pwd)"

# Same convention as build.sh: CMake passes the driver's binary directory, and
# a standalone run falls back to that package's own build/. The version is the
# driver's too -- this image ships the driver, so it carries its number.
BUILD_DIR="${AES67_BUILD_DIR:-$DRIVER_PACKAGE/build}"

APP="$SCRIPT_DIR/AES67Install.app"
UNINSTALL_APP="$SCRIPT_DIR/AES67Uninstall.app"
VERSION="$(sed -n 's/^\([0-9][0-9.]*\)-build.*/\1/p' "$DRIVER_PACKAGE/VERSION.txt")"
OUTPUT_DIR="$BUILD_DIR/dmg"
STAGING_DIR="$OUTPUT_DIR/staging"
DMG="$OUTPUT_DIR/AES67Manager-${VERSION}.dmg"

if [ ! -d "$APP" ]; then
    echo "ERROR: $APP not found. Build it first (build-installer.sh, which needs" >&2
    echo "       build.sh and the controller's build.sh to have run)." >&2
    exit 1
fi

# What the app carries decides what the Install button can install. This image
# is the delivery, so when the installer lacks a piece, or has the driver of
# another version or build than VERSION.txt says, it is not made. The
# uninstaller beside it is only warned of below: the installer removes too.
MANAGER="$APP/Contents/Resources/AES67Manager.app"
CONTROLLER="$APP/Contents/Resources/AES67Controller.app"
DRIVER="$MANAGER/Contents/Resources/AES67Driver.driver"
MISSING=0
for carried in "$MANAGER" "$CONTROLLER" "$DRIVER" \
               "$MANAGER/Contents/MacOS/aes67ptpd" \
               "$MANAGER/Contents/Library/LaunchDaemons/com.aes67driver.ptpd.plist"; do
    if [ ! -e "$carried" ]; then
        echo "ERROR: the installer does not carry ${carried#"$APP/Contents/Resources/"}" >&2
        MISSING=1
    fi
done
[ "$MISSING" -eq 0 ] || exit 1

# The installer carries copies: an app that was built again after it is not the
# one that would be packed.
for built in "$SCRIPT_DIR/AES67Manager.app" "$SCRIPT_DIR/../aes67-macos-controller/AES67Controller.app"; do
    name="$(basename "$built")"
    if [ -d "$built" ] && ! diff -rq "$built" "$APP/Contents/Resources/$name" > /dev/null; then
        echo "ERROR: the installer does not carry the $name that is built now. Run build-installer.sh again." >&2
        exit 1
    fi
done

WANTED="$(< "$DRIVER_PACKAGE/VERSION.txt")"
CARRIED_VERSION="$(plutil -extract CFBundleShortVersionString raw "$DRIVER/Contents/Info.plist")"
CARRIED_VERSION="$CARRIED_VERSION-build.$(plutil -extract CFBundleVersion raw "$DRIVER/Contents/Info.plist")"
if [ -z "$VERSION" ] || [ "$CARRIED_VERSION" != "$WANTED" ]; then
    echo "ERROR: the driver inside is $CARRIED_VERSION and VERSION.txt says '$WANTED'." >&2
    exit 1
fi

rm -rf "$OUTPUT_DIR"
mkdir -p "$STAGING_DIR"

ditto "$APP" "$STAGING_DIR/AES67Install.app"

if [ -d "$UNINSTALL_APP" ]; then
    ditto "$UNINSTALL_APP" "$STAGING_DIR/AES67Uninstall.app"
else
    echo "WARNING: $UNINSTALL_APP not found — the image will carry no uninstaller."
    echo "         Build it with ./build-uninstaller.sh"
fi

ln -s /Applications "$STAGING_DIR/Applications"

hdiutil create \
    -volname "AES67 Manager" \
    -srcfolder "$STAGING_DIR" \
    -ov -format UDZO \
    "$DMG"

rm -rf "$STAGING_DIR"

echo ""
echo "Disk image: $DMG"
echo ""
echo "Open AES67Install.app: it has a tick per application and one button."
echo ""
echo "AES67Manager.app is this machine's: once installed, its own Install button"
echo "asks for an administrator password once and installs:"
echo "  /Library/Audio/Plug-Ins/HAL/AES67Driver.driver"
echo "The PTP daemon stays inside the app, and macOS runs it from there once it is"
echo "allowed in System Settings > General > Login Items & Extensions."
echo ""
echo ""
echo "AES67Controller.app is the network's: sessions and NMOS crosspoints, for"
echo "routing a plant. It installs nothing and needs nothing installed."
echo ""
echo "Both are inside the installer, and so is removal: its own button takes"
echo "everything off, driver and PTP daemon included. AES67Uninstall.app rides"
echo "along for whoever wants the removal on its own."
echo ""
echo "The apps are signed ad hoc, with no identity. To sign them with yours, do it"
echo "from the inside out, as build.sh does and not with --deep, and run this script"
echo "again:"
for signed in "$DRIVER" "$MANAGER/Contents/MacOS/aes67ptpd" "$MANAGER" "$CONTROLLER" \
              "$APP" "$UNINSTALL_APP"; do
    echo "  codesign --force --options runtime --timestamp --sign \"Developer ID Application: Your Name\" \"$signed\""
done
