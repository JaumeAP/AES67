//
// DriverInstallerTests.swift
// AES67 Manager
//
// The order in which the driver is installed and removed, with steps that only
// note that they were called, and the install commands in a real shell over a
// temporary folder.
//

import Foundation

/// What was done, in order, with the privileged step failing with `failure`.
private final class Steps {
    var done: [String] = []
    var scripts: [String] = []
    var failure: String?

    var installer: DriverInstaller {
        DriverInstaller(
            runAsRoot: {
                self.done.append("root")
                self.scripts.append($0)
                return self.failure
            },
            setLaunchAtLogin: { self.done.append($0 ? "login on" : "login off") },
            registerDaemon: { completion in
                self.done.append("daemon")
                completion()
            },
            unregisterDaemon: { self.done.append("daemon off") },
            say: { title, message in self.done.append("\(title): \(message)") },
            refresh: { self.done.append($0 ? "replaced" : "status") })
    }
}

func runDriverInstallerTests() {
    let installed = Steps()
    installed.installer.install(from: "/a", to: "/b") { installed.done.append("end") }
    check(installed.done == ["root", "replaced", "login on", "daemon", "end"], "the order of an install")

    let cancelled = Steps()
    cancelled.failure = "User canceled."
    cancelled.installer.install(from: "/a", to: "/b") { cancelled.done.append("end") }
    check(
        cancelled.done
            == ["root", "Install Failed: Could not install the AES67 driver: User canceled.", "replaced", "end"],
        "a cancelled install leaves the login item and the daemon")

    let removed = Steps()
    removed.installer.uninstall(at: "/b")
    check(removed.done == ["root", "daemon off", "login off", "status"], "the order of an uninstall")

    let kept = Steps()
    kept.failure = "User canceled."
    kept.installer.uninstall(at: "/b")
    check(
        kept.done == ["root", "Uninstall Failed: Could not remove the AES67 driver: User canceled.", "status"],
        "a cancelled uninstall leaves the daemon and the login item")

    let unbuildable = Steps()
    unbuildable.installer.install(from: "/a\nb", to: "/b") { unbuildable.done.append("end") }
    check(unbuildable.scripts.isEmpty && unbuildable.done.last == "end", "a path that no script carries")

    check(
        DriverInstaller.uninstallCommands(of: "/b").last == PrivilegedScript.restartCoreAudio,
        "no Core Audio running is not a failed uninstall")
    check(
        DriverInstaller.installCommands(from: "/a", to: "/b").last == PrivilegedScript.restartCoreAudio,
        "nor a failed install")

    checkReplacedBundle()
}

/// The new version has no file that the old one had and it does not.
private func checkReplacedBundle() {
    let manager = FileManager.default
    let root = manager.temporaryDirectory.appendingPathComponent("aes67-install-\(UUID().uuidString)")
    defer { try? manager.removeItem(at: root) }
    let new = root.appendingPathComponent("new.driver")
    let old = root.appendingPathComponent("HAL/AES67Driver.driver")
    for (folder, file) in [(new, "kept"), (old, "stale")] {
        try? manager.createDirectory(at: folder, withIntermediateDirectories: true)
        manager.createFile(atPath: folder.appendingPathComponent(file).path, contents: Data())
    }

    // Without the two that need root or reach outside the folder.
    let commands = DriverInstaller.installCommands(from: new.path, to: old.path)
        .filter { !$0.hasPrefix("chown") && $0 != PrivilegedScript.restartCoreAudio }
    let shell = Process()
    shell.executableURL = URL(fileURLWithPath: "/bin/sh")
    shell.arguments = ["-c", commands.joined(separator: " && ")]
    try? shell.run()
    shell.waitUntilExit()

    check(shell.terminationStatus == 0, "the install commands run")
    check((try? manager.contentsOfDirectory(atPath: old.path)) == ["kept"], "only what the new version has")
    check(
        (try? manager.contentsOfDirectory(atPath: old.deletingLastPathComponent().path))
            == ["AES67Driver.driver"], "and nothing left beside it")
}
