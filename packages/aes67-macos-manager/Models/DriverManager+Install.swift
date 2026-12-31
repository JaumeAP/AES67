//
// DriverManager+Install.swift
// AES67 Manager
// Driver status, install and uninstall, the PTP daemon and launch at login
//

import Foundation
import ServiceManagement

extension DriverManager {
    // MARK: - Driver Status

    /// Called at every refresh. The versions are read when the driver appears,
    /// which it does for the first call too, and when `replaced` says that
    /// there is another in its place.
    func checkDriverStatus(replaced: Bool = false) {
        // Check if AES67Driver.driver exists in HAL plugins
        let wasInstalled = isDriverInstalled
        isDriverInstalled = FileManager.default.fileExists(atPath: Self.driverInstallPath)
        guard replaced || isDriverInstalled != wasInstalled else { return }
        isDriverUpdateAvailable = isDriverInstalled && DriverVersion.isUpdate(
            carried: embeddedDriverURL.flatMap { Self.driverVersion(at: $0.path) },
            installed: Self.driverVersion(at: Self.driverInstallPath))
    }

    /// Read from the file: Bundle keeps what it read first, and this one is
    /// replaced while the app runs.
    private static func driverVersion(at path: String) -> String? {
        let plist = URL(fileURLWithPath: path).appendingPathComponent("Contents/Info.plist")
        return DriverVersion.text(of: NSDictionary(contentsOf: plist) as? [String: Any])
    }

    func checkDriverInstallation() {
        checkDriverStatus()

        if isDriverInstalled {
            showAlert(title: "Driver Installed",
                     message: "AES67 driver is properly installed at /Library/Audio/Plug-Ins/HAL/")
        } else {
            showAlert(title: "Driver Not Found",
                     message: "Please install the AES67 driver package first.")
        }
    }

    func restartCoreAudio() {
        // killall, not `launchctl kickstart`: macOS 14.4 made kickstart-ing a
        // handful of critical system daemons -- coreaudiod among them --
        // refuse even as root ("150: Operation not permitted while System
        // Integrity Protection is engaged"), no matter who asks. coreaudiod
        // is launchd's own, KeepAlive-managed, so killing it is enough --
        // launchd restarts it, which is the whole point of the call.
        let task = Process()
        task.launchPath = "/usr/bin/killall"
        task.arguments = ["coreaudiod"]

        do {
            try task.run()
            task.waitUntilExit()

            if task.terminationStatus == 0 {
                DispatchQueue.main.asyncAfter(deadline: .now() + 1.0) {
                    self.checkDriverStatus()
                }
            } else {
                // Fall back to AppleScript with privilege escalation
                restartCoreAudioWithPrivileges()
            }
        } catch {
            restartCoreAudioWithPrivileges()
        }
    }

    private func restartCoreAudioWithPrivileges() {
        let script = NSAppleScript(source: """
            do shell script "killall coreaudiod" with administrator privileges
            """)
        var error: NSDictionary?
        script?.executeAndReturnError(&error)

        if let error = error {
            DispatchQueue.main.async {
                self.showAlert(title: "Restart Failed",
                             message: "Could not restart Core Audio: \(error[NSAppleScript.errorMessage] ?? "Unknown error")")
            }
        } else {
            DispatchQueue.main.asyncAfter(deadline: .now() + 1.0) {
                self.checkDriverStatus()
            }
        }
    }

    // MARK: - Driver Install / Uninstall (switch-driven, not lifecycle-bound)
    //
    // This app carries its own copy of AES67Driver.driver, embedded at build
    // time into AES67Manager.app/Contents/Resources/ (see build.sh).
    // Nothing here runs automatically on launch or quit: the main window has
    // a switch (ContentView) bound to isDriverInstalled that calls
    // setDriverInstalled() when the user flips it. Launch just reflects
    // whatever's actually installed (checkDriverStatus(), called from
    // init() below); quitting leaves the driver exactly as the last flip
    // left it — no forced install or removal either way.

    private static let driverName = "AES67Driver.driver"
    private static let driverInstallPath = "/Library/Audio/Plug-Ins/HAL/\(driverName)"

    // The PTP daemon travels with the driver: one Install button puts both in
    // place, one Uninstall button takes both away. It is a process of its own
    // so that one engine per host measures the network's clock, and goes on
    // doing so when Core Audio restarts (Daemon/aes67ptpd.cpp).
    //
    // The daemon is not copied anywhere. It ships inside this app --
    // Contents/MacOS/aes67ptpd, with its launchd plist in
    // Contents/Library/LaunchDaemons -- and SMAppService registers it there,
    // which is how macOS 13 and later wants an app to install a daemon.
    // Registering asks the user once, in System Settings > Login Items;
    // unregistering is the uninstall.
    private static let daemonName = "aes67ptpd"
    private static let daemonPlistName = "com.aes67driver.ptpd.plist"

    /// Path to the driver bundle embedded in this app, or nil if this build
    /// of the app doesn't carry one (e.g. AES67Driver wasn't built when
    /// build.sh ran).
    private var embeddedDriverURL: URL? {
        embeddedResourceURL(Self.driverName)
    }

    private func embeddedResourceURL(_ name: String) -> URL? {
        guard let url = Bundle.main.resourceURL?.appendingPathComponent(name),
              FileManager.default.fileExists(atPath: url.path) else {
            return nil
        }
        return url
    }

    /// Whether this build of the app carries the daemon and its plist where
    /// SMAppService looks for them. Absent is not fatal: without the daemon the
    /// driver measures the network's clock itself, inside Core Audio.
    private var carriesDaemon: Bool {
        guard let bundle = Bundle.main.bundleURL as URL? else { return false }
        let program = bundle.appendingPathComponent("Contents/MacOS/\(Self.daemonName)")
        let plist = bundle.appendingPathComponent(
            "Contents/Library/LaunchDaemons/\(Self.daemonPlistName)")
        return FileManager.default.fileExists(atPath: program.path)
            && FileManager.default.fileExists(atPath: plist.path)
    }

    /// Registers the bundled PTP daemon with launchd, or reports why it could
    /// not. Separate from the driver's privileged install: this one needs no
    /// administrator password, it needs the user's approval in Login Items.
    ///
    /// One that is registered already is unregistered first. Registering again
    /// changes nothing for launchd, which keeps running the program it started:
    /// after an update that is the daemon of the version before, and the driver
    /// refuses its status when the protocol between the two has changed.
    ///
    /// `completion` is called on the main thread once that is done, however it
    /// went: the driver runs without the daemon, and picks it up whenever it
    /// comes. What went wrong is said after what `completion` does at once, as
    /// the alerts wait for the main queue.
    private func registerDaemon(completion: @escaping () -> Void) {
        guard carriesDaemon else { return completion() }
        guard #available(macOS 13.0, *) else {
            showAlert(title: "PTP Daemon Not Registered",
                     message: "The driver is installed. Registering a daemon needs macOS 13 or "
                            + "later. \(Self.withoutDaemon)")
            return completion()
        }
        let service = SMAppService.daemon(plistName: Self.daemonPlistName)
        guard service.status == .enabled else {
            register(service)
            return completion()
        }
        // Not the form that returns at once: until the old daemon is out,
        // registering finds it still there.
        service.unregister { error in
            DispatchQueue.main.async {
                self.register(service, notRemoved: error)
                completion()
            }
        }
    }

    /// What the driver does while no daemon answers (PTPDInterface in the
    /// driver): its own measurement, and the clock of this Mac while it cannot
    /// open the PTP ports.
    private static let withoutDaemon =
        "Without a PTP daemon the driver measures the network clock itself, and runs on the "
        + "local clock while it cannot open the PTP ports."

    /// The way back to registerDaemon() once the driver is installed: the main
    /// window's button removes then, and offers an update only to a later one.
    private static let howToTryAgain =
        "To try again, click Uninstall Driver in the main window and then Install Driver."

    /// `notRemoved` is why the daemon that was running is still registered, if
    /// it is. Registering is tried all the same, and both results are said.
    @available(macOS 13.0, *)
    private func register(_ service: SMAppService, notRemoved: Error? = nil) {
        var failure: Error?
        do {
            try service.register()
        } catch {
            failure = error
        }
        if let notRemoved = notRemoved {
            let registered = failure.map { "Registering the new one failed too: \($0.localizedDescription)" }
                ?? "Registering the new one gave no error."
            showAlert(title: "PTP Daemon Not Updated",
                     message: "The driver is installed. The PTP daemon that was running could "
                            + "not be removed: \(notRemoved.localizedDescription) \(registered) "
                            + "The driver goes on using the one that runs, unless that one is of a "
                            + "version it does not understand. \(Self.withoutDaemon) "
                            + "\(Self.howToTryAgain)")
        } else if let failure = failure {
            showAlert(title: "PTP Daemon Not Registered",
                     message: "The driver is installed. Registering the PTP daemon failed: "
                            + "\(failure.localizedDescription) \(Self.withoutDaemon) "
                            + "\(Self.howToTryAgain)")
        }
        if failure != nil { return }

        // Registering it without an error is not the daemon running. Since macOS 13 a
        // registered daemon sits in Login Items awaiting the user's approval,
        // and until they give it launchd will not start it -- with no error
        // anywhere, which is how this looked like it had worked while PTP was
        // never running.
        if service.status == .requiresApproval {
            showAlert(title: "PTP Daemon Needs Your Approval",
                     message: "macOS is holding the PTP daemon in "
                            + "System Settings > General > Login Items & Extensions, under "
                            + "\"Allow in the Background\". Turn it on there and the driver "
                            + "will use it within seconds. \(Self.withoutDaemon)",
                     openLoginItems: true)
        }
    }

    /// Unregisters it. A daemon that was never registered is not an error.
    private func unregisterDaemon() {
        guard #available(macOS 13.0, *), carriesDaemon else { return }
        let service = SMAppService.daemon(plistName: Self.daemonPlistName)
        if service.status == .notRegistered { return }
        do {
            try service.unregister()
        } catch {
            showAlert(title: "PTP Daemon Still Registered",
                     message: "The driver was removed. Unregistering the PTP daemon failed: "
                            + "\(error.localizedDescription)")
        }
    }

    /// Bound to the main window's install switch: true installs, false
    /// uninstalls. isDriverInstalled is the source of truth for the switch's
    /// position — this only triggers the side effect, checkDriverStatus()
    /// afterwards is what actually moves the switch.
    func setDriverInstalled(_ installed: Bool) {
        guard !isInstalling else { return }
        if installed {
            installDriver()
        } else {
            uninstallDriver()
        }
    }

    /// Installs this app's embedded driver into the HAL and restarts Core
    /// Audio, replacing whatever was there before.
    ///
    /// The daemon goes last, once the driver is in its place. The copy is what
    /// asks for a password: when it is cancelled, or fails, the daemon is as it
    /// was. Core Audio restarts in the same step as the copy, so there is one
    /// password to give. It need not wait for the daemon: the driver measures
    /// by itself until one that it understands answers, whenever that is.
    func installDriver() {
        guard !isInstalling else { return }
        guard let source = embeddedDriverURL else {
            showAlert(title: "Driver Not Bundled",
                     message: "This build of AES67 Manager doesn't carry a driver to install — "
                             + "rebuild with AES67Driver.driver present before build.sh runs.")
            return
        }
        isInstalling = true
        guard copyDriver(from: source) else {
            isInstalling = false
            return
        }
        setLaunchAtLogin(true)
        registerDaemon { self.isInstalling = false }
    }

    /// Whether the driver of this app is the installed one now.
    private func copyDriver(from source: URL) -> Bool {
        // ditto, not cp -R: preserves the bundle's resource fork / extended
        // attributes, which cp -R can silently drop.
        let q = PrivilegedScript.shellQuoted
        let commands = [
            "ditto \(q(source.path)) \(q(Self.driverInstallPath))",
            "chown -R root:wheel \(q(Self.driverInstallPath))",
            "chmod -R 755 \(q(Self.driverInstallPath))",
            PrivilegedScript.restartCoreAudio,
        ]

        guard let source = PrivilegedScript.adminShell(commands) else {
            showAlert(title: "Install Failed",
                     message: "The install command could not be built. This is a defect, not "
                            + "something to retry.")
            return false
        }
        let script = NSAppleScript(source: source)
        var error: NSDictionary?
        script?.executeAndReturnError(&error)

        if let error = error {
            showAlert(title: "Install Failed",
                     message: "Could not install the AES67 driver: \(error[NSAppleScript.errorMessage] ?? "Unknown error")")
        }

        // Refresh either way: the switch should reflect what's actually
        // there, not what we asked for.
        DispatchQueue.main.asyncAfter(deadline: .now() + 1.0) {
            self.checkDriverStatus(replaced: true)
        }
        return error == nil
    }

    /// Removes the driver and unregisters the PTP daemon, and restarts Core
    /// Audio.
    func uninstallDriver() {
        // The daemon goes first, while the app that owns it is still the one
        // asking: unregistering is launchd's business and needs no password.
        unregisterDaemon()
        setLaunchAtLogin(false)

        let q = PrivilegedScript.shellQuoted
        guard let source = PrivilegedScript.adminShell([
            "rm -rf \(q(Self.driverInstallPath))",
            "killall coreaudiod",
        ]) else {
            showAlert(title: "Uninstall Failed",
                     message: "The uninstall command could not be built. This is a defect, not "
                            + "something to retry.")
            return
        }
        let script = NSAppleScript(source: source)
        var error: NSDictionary?
        script?.executeAndReturnError(&error)

        if let error = error {
            showAlert(title: "Uninstall Failed",
                     message: "Could not remove the AES67 driver: \(error[NSAppleScript.errorMessage] ?? "Unknown error")")
        }
        DispatchQueue.main.asyncAfter(deadline: .now() + 1.0) {
            self.checkDriverStatus()
        }
    }

    // MARK: - Launch at Login
    //
    // The app is a menu bar resident: with the driver installed it has to be
    // running to show the icon, so installing the driver registers it as a
    // login item and uninstalling takes it out again. The menu's "Launch at
    // Login" is the manual override of the same registration.

    var isLaunchAtLoginEnabled: Bool {
        SMAppService.mainApp.status == .enabled
    }

    /// Registers or unregisters this app as a login item. Unregistering one
    /// that was never registered is not an error.
    func setLaunchAtLogin(_ enabled: Bool) {
        let service = SMAppService.mainApp
        do {
            if enabled {
                try service.register()
            } else if service.status != .notRegistered {
                try service.unregister()
            }
        } catch {
            print("Failed to \(enabled ? "enable" : "disable") launch at login: \(error)")
        }
    }
}
