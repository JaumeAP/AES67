#!/bin/bash
# Build script for AES67 Controller.
#
# A second application, not a second copy: the parts that are about the
# network rather than about this machine are compiled from the Manager package
# next door (the NMOS client, the session merge, the crosspoint matrix), and
# the parts that are about a driver are absent. What it adds is its own
# discovery, through the C bridge over aes67_net.
#
# Raw swiftc, like the Manager's build.sh and for the same reasons: the app is
# not a SwiftPM target, and a second build system for two windows would be the
# larger decision.

set -e

cd "$(dirname "$0")"

FORCE=0
if [ "$1" = "--force" ]; then
    FORCE=1
fi

MANAGER=../aes67-macos-manager
DRIVER=../aes67-macos-driver
# Where the driver package's libraries are. CMake passes its own binary
# directory; the fallback is that package's build/, which is what its own gate
# fills.
DRIVER_BUILD="${AES67_DRIVER_BUILD_DIR:-$DRIVER/build}"

LIBS=(
  "$DRIVER_BUILD/libaes67_net.a"
  "$DRIVER_BUILD/aes67-ravenna/libaes67_ravenna.a"
  "$DRIVER_BUILD/aes67-core/libaes67_core.a"
  "$DRIVER_BUILD/aes67-core/aes67-profiles/libaes67_profiles.a"
)
for lib in "${LIBS[@]}"; do
  if [ ! -f "$lib" ]; then
    echo "FAIL: $lib is missing — build the driver package first (its libraries carry the" >&2
    echo "      discovery this application runs: cd $DRIVER && cmake -S . -B build && cmake --build build)" >&2
    exit 1
  fi
done

# Skipped when no Swift source and none of those libraries is newer than the
# start of the last build that ended well, and that build linked the libraries
# of this same folder: a date does not tell those of one from those of another.
# The start and the folder are in a file of their own, since the binary's date
# is that of its signature, later than a source saved while it was compiled.
BINARY="AES67Controller.app/Contents/MacOS/AES67Controller"
STAMP=".AES67Controller.stamp"
LINKED="$(cd "$DRIVER_BUILD" && pwd)"
if [ "$FORCE" -eq 0 ] && [ -f "$BINARY" ] && [ -f "$STAMP" ] && [ "$(< "$STAMP")" = "$LINKED" ]; then
    CHANGED=$(find . "$MANAGER/Models" "$MANAGER/Views" "${LIBS[@]}" \
                   \( -name '*.swift' -o -name '*.a' \) -newer "$STAMP" 2>/dev/null)
    if [ -z "$CHANGED" ]; then
        echo "AES67 Controller: Up to date"
        exit 0
    fi
fi

echo "Building AES67 Controller..."
echo "$LINKED" > "$STAMP.new"

swiftc -o AES67Controller \
  -target arm64-apple-macos13.0 \
  -warnings-as-errors \
  -sdk "$(xcrun --show-sdk-path --sdk macosx)" \
  -import-objc-header Bridging/Controller-Bridging-Header.h \
  -Xcc -I"$DRIVER" -Xcc -I"$DRIVER/../aes67-core" -Xcc -I"$DRIVER/../aes67-profiles" \
  -framework SwiftUI \
  -framework Foundation \
  -framework AppKit \
  -framework Network \
  -framework CoreFoundation \
  -lc++ \
  "${LIBS[@]}" \
  "$MANAGER/Models/NmosResources.swift" \
  "$MANAGER/Models/NmosController.swift" \
  "$MANAGER/Models/SessionList.swift" \
  "$MANAGER/Models/SDPLines.swift" \
  "$MANAGER/Views/RoutingMatrixView.swift" \
  "$MANAGER/Views/NoticeView.swift" \
  Models/DiscoveryService.swift \
  Views/DeviceListView.swift \
  Views/LinkView.swift \
  Views/ChannelGridView.swift \
  Views/ControllerWindow.swift \
  AES67ControllerApp.swift

echo "Creating app bundle..."
mkdir -p AES67Controller.app/Contents/MacOS
mkdir -p AES67Controller.app/Contents/Resources
mv AES67Controller AES67Controller.app/Contents/MacOS/
cp Resources/Info.plist AES67Controller.app/Contents/
# The icon the plist names; see scripts/make-app-icons.swift at the root.
cp Resources/AES67Controller.icns AES67Controller.app/Contents/Resources/


# The languages, the way macOS reads them: one .lproj per language holding
# Localizable.strings, which is what SwiftUI resolves every Text("...") key
# against. The controller's own.
for lproj in Localization/*.lproj; do
    [ -d "$lproj" ] || continue
    ditto "$lproj" "AES67Controller.app/Contents/Resources/$(basename "$lproj")"
done

echo "Signing app..."
codesign --force --sign - AES67Controller.app
mv "$STAMP.new" "$STAMP"

echo "Build complete: AES67Controller.app"
