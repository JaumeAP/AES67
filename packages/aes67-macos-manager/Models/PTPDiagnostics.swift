//
// PTPDiagnostics.swift
// AES67 Manager
// What the app knows about the driver's PTP clock
//

import Foundation

// MARK: - PTP Diagnostics

/// Swift representation of PTP diagnostic information
/// Mirrors the C++ PTPDiagnostics struct in NetworkEngine/PTP/PTPDiagnostics.h
struct PTPDiagnostics {
    // Connection status
    var isConnected: Bool = false
    var isLocked: Bool = false
    var masterClockID: String? = nil
    var clockClass: Int = 248
    var clockAccuracy: Int = 254
    var offsetNs: Int64 = 0

    // Network diagnostics
    var firewallBlockingPTP: Bool = false
    var firewallBlockingRTP: Bool = false
    var lastMessageReceived: Int = -1
    var lastMessageTime: Date = Date()

    // Quality metrics
    var offsetStdDev: Double? = nil  // nil: not known
    var frequencyOffset: Double = 0.0

    // Timing quality
    var syncMessagesReceived: Int = 0
    var followUpMessagesReceived: Int = 0
    var delayReqMessagesSent: Int = 0
    var delayRespMessagesReceived: Int = 0
    var announceMessagesReceived: Int = 0

    // Error counters
    var stateTransitions: Int = 0
    var ignoredAnnounce: Int = 0
    var domainMismatchErrors: Int = 0

    // PTP domain info
    var currentDomain: Int = 0
    var preferredDomain: Int = 0

    // Role — mirrors PTPDiagnostics::Role (NetworkEngine/PTP/PTPDiagnostics.h).
    // Only meaningful when the driver was built with master capability
    // (PTPArbitrator); a plain slave-only driver always reports .slave.
    enum Role { case slave, master }
    var role: Role = .slave
    var everWasMaster: Bool = false

    // BMCA competitor — who we're losing to (or still listening for) while
    // role == .slave. hasCompetitor is false both before anything's been
    // heard yet and once role == .master (nothing to compete with then).
    var hasCompetitor: Bool = false
    var competitorPriority1: Int = 0
    var competitorPriority2: Int = 0
}
