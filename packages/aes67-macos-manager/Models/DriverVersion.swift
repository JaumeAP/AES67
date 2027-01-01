//
// DriverVersion.swift
// AES67 Manager
// Whether the driver this app carries is a later one than the installed one.
//
// Free of the file system and of the app, so that it can be tested:
// Tests/DriverVersionTests.swift does. An update that is not offered leaves an
// old driver beside a new daemon, and nothing says so.
//

import Foundation

enum DriverVersion {
    /// The version and the build of a bundle, as in "0.1.3 2", from its
    /// Info.plist; nil when either is missing.
    static func text(of info: [String: Any]?) -> String? {
        guard let version = info?["CFBundleShortVersionString"] as? String,
            let build = info?["CFBundleVersion"] as? String
        else { return nil }
        return "\(version) \(build)"
    }

    /// An installed one whose version cannot be read is taken for an earlier
    /// one. Nothing is offered when it is this app's that cannot be.
    static func isUpdate(carried: String?, installed: String?) -> Bool {
        guard let carried = carried else { return false }
        guard let installed = installed else { return true }
        return installed.compare(carried, options: .numeric) == .orderedAscending
    }
}
