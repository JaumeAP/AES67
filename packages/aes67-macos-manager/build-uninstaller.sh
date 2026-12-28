#!/bin/bash
# Build script for AES67 Uninstall.
#
# The third application in the image. It removes what the Manager installs,
# and it exists so that removing does not require opening the thing being
# removed -- or having it still there at all.
#
# Raw swiftc, like the other two. It carries no resources: everything it
# knows is three paths and a launchd label.

set -e

cd "$(dirname "$0")"

echo "Building AES67 Uninstall..."

swiftc -o AES67Uninstall \
  -target arm64-apple-macos13.0 \
  -warnings-as-errors \
  -sdk "$(xcrun --show-sdk-path --sdk macosx)" \
  -framework SwiftUI \
  -framework Foundation \
  -framework AppKit \
  Models/PrivilegedScript.swift \
  Uninstaller/UninstallPlan.swift \
  Uninstaller/UninstallView.swift \
  Uninstaller/AES67UninstallApp.swift

echo "Creating app bundle..."
mkdir -p AES67Uninstall.app/Contents/MacOS
mkdir -p AES67Uninstall.app/Contents/Resources
mv AES67Uninstall AES67Uninstall.app/Contents/MacOS/
cp Resources/UninstallInfo.plist AES67Uninstall.app/Contents/Info.plist
cp Resources/AES67Uninstall.icns AES67Uninstall.app/Contents/Resources/


# The languages, the way macOS reads them: one .lproj per language holding
# Localizable.strings, which is what SwiftUI resolves every Text("...") key
# against. Shared with the installer.
for lproj in Localization/Installer/*.lproj; do
    [ -d "$lproj" ] || continue
    ditto "$lproj" "AES67Uninstall.app/Contents/Resources/$(basename "$lproj")"
done

echo "Signing app..."
codesign --force --sign - AES67Uninstall.app

echo "Build complete: AES67Uninstall.app"
