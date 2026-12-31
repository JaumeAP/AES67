#!/bin/bash
# Build script for AES67 Manager App

set -e

cd "$(dirname "$0")"

FORCE=0
if [ "$1" = "--force" ]; then
    FORCE=1
fi

# What the app carries, from the driver's build. The directory comes from CMake
# (AES67_BUILD_DIR); the fallback is the driver package's own build/, next door,
# which is where those artifacts land when that package is built on its own.
BUILD_DIR="${AES67_BUILD_DIR:-../aes67-macos-driver/build}"
DRIVER_BUNDLE="$BUILD_DIR/AES67Driver.driver"
PTPD_BINARY="$BUILD_DIR/aes67ptpd"
PTPD_PLIST="Resources/com.aes67driver.ptpd.plist"

# Incremental build: only the compilation is skipped, when neither a Swift source
# nor this script, with its flags and list of sources, is newer than the start of
# the last one that ended well. That start is the date
# of a file of its own: the binary's is that of its signature, later than a
# source that was saved while it was being compiled. What the app carries is
# put in it every time. The app is in the source tree, where every build folder
# shares it, so a date cannot tell whose driver it has. One that is not there
# is reported further down.
BINARY="AES67Manager.app/Contents/MacOS/AES67Manager"
STAMP=".AES67Manager.stamp"
COMPILE=1
if [ "$FORCE" -eq 0 ] && [ -f "$BINARY" ] && [ -f "$STAMP" ] &&
   [ -z "$(find . \( -name '*.swift' -o -name build.sh \) -newer "$STAMP" 2>/dev/null)" ]; then
    COMPILE=0
    echo "AES67 Manager: Up to date, not compiled again"
fi

# Create app bundle structure
mkdir -p AES67Manager.app/Contents/MacOS
mkdir -p AES67Manager.app/Contents/Resources

if [ "$COMPILE" -eq 1 ]; then
    echo "Building AES67 Manager..."
    touch "$STAMP.new"

    # Compile Swift files - include all Views and Models
    swiftc -o AES67Manager \
      -target arm64-apple-macos13.0 \
      `# A warning here is a warning nobody sees: this is the build that ships,` \
      `# and four CFString pointer warnings lived in it unread until 2026-09-10.` \
      -warnings-as-errors \
      -sdk "$(xcrun --show-sdk-path --sdk macosx)" \
      -framework SwiftUI \
      -framework Foundation \
      -framework AppKit \
      -framework CoreAudio \
      -framework UniformTypeIdentifiers \
      Models/StreamInfo.swift \
      Models/DriverManager.swift \
      Models/DriverManager+ActivationAndDiscovery.swift \
      Models/DriverManager+AmplifierUnit.swift \
      Models/DriverManager+CompatibilityProfile.swift \
      Models/DriverManager+DetectedLayout.swift \
      Models/DriverManager+DeviceChannels.swift \
      Models/DriverManager+Gateways.swift \
      Models/DriverManager+Install.swift \
      Models/DriverManager+PTP.swift \
      Models/DriverManager+SampleRate.swift \
      Models/DriverManager+Streams.swift \
      Models/PTPDiagnostics.swift \
      Models/PrivilegedScript.swift \
      Models/DolbyModelCatalog.swift \
      Models/MenuBarManager.swift \
      Models/NmosResources.swift \
      Models/SessionList.swift \
      Models/DriverVersion.swift \
      Models/DriverInstaller.swift \
      Models/SDPLines.swift \
      Models/SDPClock.swift \
      Models/SDPImport.swift \
      Models/NmosController.swift \
      Models/NetworkInterfaces.swift \
      Views/NoticeView.swift \
      Views/ContentView.swift \
      Views/StreamListView.swift \
      Views/StreamDetailView.swift \
      Views/AddStreamView.swift \
      Views/SettingsView.swift \
      Views/ChannelMappingView.swift \
      Views/ChannelMapDiagnosticView.swift \
      Views/QuickStartView.swift \
      Views/PTPDiagnosticView.swift \
      Views/ProfileParametersView.swift \
      Views/DiscoveredSessionsView.swift \
      Views/AudioStatusView.swift \
      Views/RoutingMatrixView.swift \
      AES67ManagerApp.swift

    # Move executable. The old date goes first, so that a build interrupted
    # here is never taken for one that ended.
    rm -f "$STAMP"
    mv AES67Manager AES67Manager.app/Contents/MacOS/
    mv "$STAMP.new" "$STAMP"
fi

# Copy Info.plist
cp Resources/Info.plist AES67Manager.app/Contents/

# The icon the plist names. Drawn by scripts/make-app-icons.swift at the
# root of the monorepo and committed beside the plist, so a build needs no
# drawing step -- re-run that script after changing it.
cp Resources/AES67Manager.icns AES67Manager.app/Contents/Resources/

# Embed what the app installs: the driver bundle, the PTP daemon and the
# daemon's LaunchDaemon plist. This app is how they reach the system — see
# DriverManager.installDriver/uninstallDriver — so anything missing here is
# something the Install button cannot install.
#
# Missing artifacts are a warning, not an error: the app still builds, and says
# what it could not embed. The one of an earlier build does not stay in its
# place. build-dmg.sh makes no image without them.
rm -rf "AES67Manager.app/Contents/Resources/AES67Driver.driver"
if [ -d "$DRIVER_BUNDLE" ]; then
    echo "Embedding AES67Driver.driver..."
    ditto "$DRIVER_BUNDLE" "AES67Manager.app/Contents/Resources/AES67Driver.driver"
else
    echo "WARNING: $DRIVER_BUNDLE not found — building without an embedded driver."
    echo "         Build AES67Driver first (needs libASPL), then rebuild this app, so the Install button has something to install."
fi

# The daemon measures the network's clock for every process of the Mac, and goes
# on when Core Audio restarts; without it the driver measures it itself.
#
# It goes where SMAppService expects a daemon the app registers: the launchd
# plist in Contents/Library/LaunchDaemons and the executable inside the bundle,
# named by BundleProgram. Nothing is copied to /Library or /usr/local -- launchd
# runs it from in here, and unregistering is what removes it.
rm -f "AES67Manager.app/Contents/MacOS/aes67ptpd" \
      "AES67Manager.app/Contents/Library/LaunchDaemons/com.aes67driver.ptpd.plist"
if [ -f "$PTPD_BINARY" ]; then
    echo "Embedding aes67ptpd..."
    mkdir -p "AES67Manager.app/Contents/Library/LaunchDaemons"
    ditto "$PTPD_BINARY" "AES67Manager.app/Contents/MacOS/aes67ptpd"
    ditto "$PTPD_PLIST" \
          "AES67Manager.app/Contents/Library/LaunchDaemons/com.aes67driver.ptpd.plist"
else
    echo "WARNING: $PTPD_BINARY not found — building without the PTP daemon."
    echo "         The driver will measure the network's clock itself."
fi

# Sign inside out, one component at a time.
#
# Not `codesign --deep`: Apple documents it as unsuitable for anything but
# emergency repair, it signs nested code with the outer target's options rather
# than each component's own, and it is on its way out. The order matters --
# every nested piece has to carry its own signature before the enclosing bundle
# is sealed over it, or the outer seal covers an unsigned payload.

# The languages, the way macOS reads them: one .lproj per language holding
# Localizable.strings, which is what SwiftUI resolves every Text("...") key
# against. A language macOS has none of falls back to the English the sources
# are written in, which is why the keys are that English.
for lproj in Localization/Manager/*.lproj; do
    [ -d "$lproj" ] || continue
    ditto "$lproj" "AES67Manager.app/Contents/Resources/$(basename "$lproj")"
done

echo "Signing app..."
for nested in \
    "AES67Manager.app/Contents/MacOS/aes67ptpd" \
    "AES67Manager.app/Contents/Resources/AES67Driver.driver"
do
    [ -e "$nested" ] && codesign --force --sign - --options runtime --timestamp=none "$nested"
done
codesign --force --sign - --options runtime --timestamp=none AES67Manager.app

echo "Build complete: AES67Manager.app"
