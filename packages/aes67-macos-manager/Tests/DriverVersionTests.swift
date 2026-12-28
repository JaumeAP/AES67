//
// DriverVersionTests.swift
// AES67 Manager
//

import Foundation

/// Every check in this file. Called from main.swift.
func runDriverVersionTests() {
    let version = { (short: String, build: String) in
        DriverVersion.text(of: ["CFBundleShortVersionString": short, "CFBundleVersion": build])
    }
    checkEqual(version("0.1.3", "2"), "0.1.3 2", "the version and the build")
    checkEqual(DriverVersion.text(of: ["CFBundleShortVersionString": "0.1.3"]), nil, "no build")
    checkEqual(DriverVersion.text(of: ["CFBundleVersion": "2"]), nil, "no version")
    checkEqual(DriverVersion.text(of: nil), nil, "no Info.plist")

    let later: [(String, String)] = [
        ("0.1.3 2", "0.1.3 1"),    // only the build
        ("0.1.3 10", "0.1.3 9"),   // as a number, not as text
        ("0.1.10 1", "0.1.9 5"),
        ("0.2.0 1", "0.1.9 212"),
        ("1.0.0 1", "0.9.9 1"),
    ]
    for (new, old) in later {
        check(DriverVersion.isUpdate(carried: new, installed: old), "\(new) is later than \(old)")
        check(!DriverVersion.isUpdate(carried: old, installed: new), "\(old) is not later than \(new)")
    }
    check(!DriverVersion.isUpdate(carried: "0.1.3 2", installed: "0.1.3 2"), "the same is no update")
    check(DriverVersion.isUpdate(carried: "0.1.3 2", installed: nil), "one that cannot be read is replaced")
    check(!DriverVersion.isUpdate(carried: nil, installed: "0.1.3 1"), "nothing to install")
    check(!DriverVersion.isUpdate(carried: nil, installed: nil), "nothing to install over nothing")
}
