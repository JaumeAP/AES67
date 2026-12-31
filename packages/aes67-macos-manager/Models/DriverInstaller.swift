//
// DriverInstaller.swift
// AES67 Manager
// The order in which the driver is put in its place and taken out of it.
//
// The steps are handed in, so that the order can be tested without a password:
// Tests/DriverInstallerTests.swift does.
//

import Foundation

struct DriverInstaller {
    /// Runs an AppleScript as root; what went wrong, or nil.
    var runAsRoot: (String) -> String?
    var setLaunchAtLogin: (Bool) -> Void
    var registerDaemon: (@escaping () -> Void) -> Void
    var unregisterDaemon: () -> Void
    var say: (_ title: String, _ message: String) -> Void
    /// Reads the driver's state again; true when there may be another one.
    var refresh: (_ replaced: Bool) -> Void

    /// The new bundle is copied beside the old one and takes its place whole:
    /// copying over it would leave the files that the new version no longer
    /// has. A name that does not end in .driver is not loaded by Core Audio.
    static func installCommands(from source: String, to destination: String) -> [String] {
        let q = PrivilegedScript.shellQuoted
        let staged = destination + ".new"
        // ditto, not cp -R: preserves the bundle's resource fork / extended
        // attributes, which cp -R can silently drop.
        return [
            "rm -rf \(q(staged))",
            "ditto \(q(source)) \(q(staged))",
            "chown -R root:wheel \(q(staged))",
            "chmod -R 755 \(q(staged))",
            "rm -rf \(q(destination))",
            "mv \(q(staged)) \(q(destination))",
            PrivilegedScript.restartCoreAudio,
        ]
    }

    static func uninstallCommands(of destination: String) -> [String] {
        ["rm -rf \(PrivilegedScript.shellQuoted(destination))", PrivilegedScript.restartCoreAudio]
    }

    /// The daemon goes last, once the driver is in its place. The copy is what
    /// asks for a password: when it is cancelled, or fails, the daemon is as it
    /// was. Core Audio restarts in the same step as the copy, so there is one
    /// password to give. It need not wait for the daemon: the driver measures
    /// by itself until one that it understands answers, whenever that is.
    func install(from source: String, to destination: String, completion: @escaping () -> Void) {
        let copied = runPrivileged(Self.installCommands(from: source, to: destination),
                                   title: "Install Failed", failed: "Could not install the AES67 driver",
                                   unbuilt: "The install command could not be built.")
        // Either way: the switch should reflect what's actually there, not
        // what we asked for.
        refresh(true)
        guard copied else { return completion() }
        setLaunchAtLogin(true)
        registerDaemon(completion)
    }

    /// The daemon and the login item go only once the driver has: a password
    /// that is not given leaves all three.
    func uninstall(at destination: String) {
        let removed = runPrivileged(Self.uninstallCommands(of: destination),
                                    title: "Uninstall Failed", failed: "Could not remove the AES67 driver",
                                    unbuilt: "The uninstall command could not be built.")
        if removed {
            unregisterDaemon()
            setLaunchAtLogin(false)
        }
        refresh(false)
    }

    private func runPrivileged(_ commands: [String], title: String, failed: String,
                               unbuilt: String) -> Bool {
        guard let script = PrivilegedScript.adminShell(commands) else {
            say(title, "\(unbuilt) This is a defect, not something to retry.")
            return false
        }
        guard let why = runAsRoot(script) else { return true }
        say(title, "\(failed): \(why)")
        return false
    }
}
