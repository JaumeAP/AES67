//
// DriverManager+ActivationAndDiscovery.swift
// AES67 Manager
// Whether the device is active, and which discovery routes it runs
//

import Foundation

extension DriverManager {
    // MARK: - Device Activation
    //
    // Installed and active are two different states, and this is the second
    // one. The flag goes to /Library/Application Support/AES67Driver, not to
    // the home directory the other settings use: the driver reads it from
    // inside coreaudiod, whose HOME is not the logged-in user's, so a copy
    // under ~/Library would never be seen. Writing there needs privileges,
    // which the same script already needs to restart Core Audio.

    private static let activationPath =
        "/Library/Application Support/AES67Driver/device_active.json"

    /// Reads the flag the driver reads. Absent means active, which is what a
    /// driver installed before this setting existed does.
    func loadDeviceActivation() {
        guard let data = FileManager.default.contents(atPath: Self.activationPath),
            let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
            let active = obj["active"] as? Bool
        else {
            isDeviceActive = true
            return
        }
        isDeviceActive = active
    }

    /// Writes the flag and restarts Core Audio so the plug-in is constructed
    /// again and reads it. There is no live channel into a running driver —
    /// every other startup-read setting works the same way.
    func setDeviceActive(_ active: Bool) {
        let directory = (Self.activationPath as NSString).deletingLastPathComponent
        let json = "{\n  \"active\": \(active ? "true" : "false")\n}\n"

        // The JSON is written unprivileged to a temporary file and copied into
        // place by the privileged script, rather than being echoed from inside
        // it. A shell command is an AppleScript string literal, and JSON is
        // double quotes and newlines: putting it there ends the literal.
        let staged = URL(fileURLWithPath: NSTemporaryDirectory())
            .appendingPathComponent("aes67-device_active-\(UUID().uuidString).json")
        do {
            try json.write(to: staged, atomically: true, encoding: .utf8)
        } catch {
            showAlert(
                title: active ? "Activate Failed" : "Deactivate Failed",
                message: "Could not write the setting: \(error.localizedDescription)")
            return
        }
        defer { try? FileManager.default.removeItem(at: staged) }

        let q = PrivilegedScript.shellQuoted
        guard
            let source = PrivilegedScript.adminShell([
                "mkdir -p \(q(directory))",
                "/bin/cp \(q(staged.path)) \(q(Self.activationPath))",
                "chown root:wheel \(q(Self.activationPath))",
                "chmod 644 \(q(Self.activationPath))",
                PrivilegedScript.restartCoreAudio,
            ])
        else {
            showAlert(
                title: active ? "Activate Failed" : "Deactivate Failed",
                message: "The command could not be built. This is a defect, not something "
                    + "to retry.")
            return
        }
        let script = NSAppleScript(source: source)
        var error: NSDictionary?
        script?.executeAndReturnError(&error)

        if let error = error {
            showAlert(
                title: active ? "Activate Failed" : "Deactivate Failed",
                message: "Could not change the device's state: \(error[NSAppleScript.errorMessage] ?? "Unknown error")")
        }
        // Read back rather than trusting the write: the switch shows what the
        // driver will actually see.
        DispatchQueue.main.asyncAfter(deadline: .now() + 1.0) {
            self.loadDeviceActivation()
        }
    }

    // MARK: - Discovery Routes
    //
    // Whether discovery follows the active profile or runs every route
    // regardless of it (NetworkEngine/DiscoverySettings.h). Same file
    // convention and same privileged path as the activation flag above, and
    // for the same reason: the driver reads it from inside coreaudiod, whose
    // HOME is not the logged-in user's, so a copy under ~/Library would never
    // be seen.

    private static let discoveryPath =
        "/Library/Application Support/AES67Driver/discovery.json"

    func loadDiscoverySettings() {
        guard let data = FileManager.default.contents(atPath: Self.discoveryPath),
            let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
            let every = obj["runEveryRoute"] as? Bool
        else {
            discoveryRunsEveryRoute = false
            return
        }
        discoveryRunsEveryRoute = every
    }

    /// Writes the flag and restarts Core Audio so the plug-in is constructed
    /// again and reads it. Like every other startup-read setting here, there
    /// is no live channel into a running driver.
    func setDiscoveryRunsEveryRoute(_ every: Bool) {
        let directory = (Self.discoveryPath as NSString).deletingLastPathComponent
        let json = "{\n  \"runEveryRoute\": \(every ? "true" : "false")\n}\n"

        // Staged unprivileged and copied into place by the privileged script,
        // never echoed from inside it: a shell command is an AppleScript
        // string literal, and JSON is double quotes and newlines.
        let staged = URL(fileURLWithPath: NSTemporaryDirectory())
            .appendingPathComponent("aes67-discovery-\(UUID().uuidString).json")
        do {
            try json.write(to: staged, atomically: true, encoding: .utf8)
        } catch {
            showAlert(
                title: "Discovery Setting Failed",
                message: "Could not write the setting: \(error.localizedDescription)")
            return
        }
        defer { try? FileManager.default.removeItem(at: staged) }

        let q = PrivilegedScript.shellQuoted
        guard
            let source = PrivilegedScript.adminShell([
                "mkdir -p \(q(directory))",
                "/bin/cp \(q(staged.path)) \(q(Self.discoveryPath))",
                "chown root:wheel \(q(Self.discoveryPath))",
                "chmod 644 \(q(Self.discoveryPath))",
                PrivilegedScript.restartCoreAudio,
            ])
        else {
            showAlert(
                title: "Discovery Setting Failed",
                message: "The command could not be built. This is a defect, not something "
                    + "to retry.")
            return
        }
        let script = NSAppleScript(source: source)
        var error: NSDictionary?
        script?.executeAndReturnError(&error)

        if let error = error {
            showAlert(
                title: "Discovery Setting Failed",
                message: "Could not change the setting: "
                    + "\(error[NSAppleScript.errorMessage] ?? "Unknown error")")
        }
        // Read back rather than trusting the write: the switch shows what the
        // driver will actually see.
        DispatchQueue.main.asyncAfter(deadline: .now() + 1.0) {
            self.loadDiscoverySettings()
        }
    }
}
