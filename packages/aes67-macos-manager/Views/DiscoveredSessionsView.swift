//
// DiscoveredSessionsView.swift
// AES67 Manager
// Every session on the network, ready to add without typing a multicast
// address by hand — whichever way it was found.
//
// Three discoveries end up in this one list. The driver merges the two it
// makes itself (SessionDirectory): SAP announcements, and `_rtsp._tcp`
// services it describes over RTSP, which is how RAVENNA gear publishes and
// what used never to reach this window. NMOS is the app's own, over IS-04,
// and joins them here (SessionList.merge). A session found more than one way
// is one row that says so, not three rows to pick between.
//
// What is shown is what is on the network now: the driver sweeps sessions
// that stop being refreshed. Nothing here announces anything.
//

import SwiftUI

struct DiscoveredSessionsView: View {
    @EnvironmentObject var driverManager: DriverManager
    @Environment(\.dismiss) var dismiss

    /// The NMOS half of the list. Its own controller, refreshed while this
    /// window is open, exactly like the driver's half.
    @StateObject private var nmos = NmosController()

    /// The session whose Add found the device at another sample rate, and its
    /// own rate, while the user is asked what to do.
    @State private var mismatched: (session: UnifiedSession, sampleRate: UInt32)?

    /// The one list: what the driver heard, plus what NMOS offered, merged on
    /// the destination the audio is on.
    private var sessions: [UnifiedSession] {
        SessionList.merge(driverSessions: driverManager.discoveredSessions,
                          nmosCandidates: nmos.sessionCandidates)
    }

    /// Sessions already added as streams, so the list can say so instead of
    /// letting the user add the same thing twice and get a rejection.
    private func isAlreadyAdded(_ session: UnifiedSession) -> Bool {
        // Written out with explicit types rather than as a one-line `contains`
        // closure: the compact form mixed `Int(_:)` — which has a large
        // overload set — with `==` and `&&` inside a closure whose parameter
        // type had to be inferred, and swiftc gave up type-checking it in
        // reasonable time (the error that failed every CI run before the build
        // moved to this machine). Splitting it also surfaced what the timeout was
        // hiding: the closure read `$0.multicast.ip` and `$0.multicast.port`,
        // and `StreamInfo` has no `multicast` member at all — the fields are
        // `multicastIP` and `port`. The comparison never worked; it only ever
        // failed slowly enough to look like a compiler limit.
        let sessionAddress: String = session.multicastAddress
        let sessionPort: Int = session.port
        for stream in driverManager.streams {
            let streamAddress: String = stream.multicastIP
            let streamPort: Int = Int(stream.port)
            if streamAddress == sessionAddress && streamPort == sessionPort {
                return true
            }
        }
        return false
    }

    private var canReceive: Bool {
        driverManager.activeCompatibilityProfile.direction != .transmitOnly
    }

    var body: some View {
        ZStack {
            VStack(alignment: .leading, spacing: 0) {
                header
                Divider()
                content
                Divider()
                footer
            }

            if let mismatched {
                Color.black.opacity(0.3)
                    .ignoresSafeArea()

                SampleRateMismatchAlert(
                    streamRate: mismatched.sampleRate,
                    deviceRate: driverManager.currentDeviceSampleRate,
                    onChangeDevice: { changeDeviceAndAdd(mismatched.session, at: mismatched.sampleRate) },
                    onCancel: { self.mismatched = nil }
                )
                .shadow(radius: 20)
            }
        }
        .frame(minWidth: 560, minHeight: 420)
        .onAppear {
            driverManager.refreshDiscoveredSessions()
            nmos.start()
        }
        .onDisappear { nmos.stop() }
        // While this window is open, keep it current. SAP announcers repeat
        // roughly every 30 s, so anything faster than this just burns
        // queries for the same answer.
        .onReceive(Timer.publish(every: 5, on: .main, in: .common).autoconnect()) { _ in
            driverManager.refreshDiscoveredSessions()
        }
    }

    private var header: some View {
        HStack {
            VStack(alignment: .leading, spacing: 2) {
                Text("Discovered Sessions")
                    .font(.title3)
                    .fontWeight(.semibold)
                Text("Found over SAP, RTSP and NMOS on this network")
                    .font(.caption)
                    .foregroundColor(.secondary)
            }
            Spacer()
            Button("Done") { dismiss() }
        }
        .padding()
    }

    @ViewBuilder
    private var content: some View {
        if !driverManager.isDriverInstalled {
            NoticeView(text: "The driver isn't installed, so nothing is listening for announcements. Turn it on from the main window.",
                   icon: "power")
        } else if !canReceive {
            NoticeView(text: "\(driverManager.activeCompatibilityProfile.name) is transmit-only — this driver can't receive, so discovered sessions can't be added under it.",
                   icon: "lock.fill")
        } else if sessions.isEmpty {
            NoticeView(text: "Nothing found yet. Devices repeat their announcements every 30 seconds or so, registered services are asked again periodically, and a session disappears here once it stops being either.",
                   icon: "antenna.radiowaves.left.and.right")
        } else {
            List(sessions) { session in
                row(for: session)
            }
        }
    }

    private func row(for session: UnifiedSession) -> some View {
        let added = isAlreadyAdded(session)
        let where_: String = session.canSubscribe
            ? "\(session.multicastAddress):\(session.port)"
            : "no transport file"
        return HStack(alignment: .top) {
            VStack(alignment: .leading, spacing: 3) {
                Text(session.name.isEmpty ? "(unnamed session)" : session.name)
                    .font(.body)
                Text("\(where_)  ·  from \(session.sourceAddress)  ·  PTP domain \(session.ptpDomain)  ·  \(session.routeLabel)")
                    .font(.caption)
                    .foregroundColor(.secondary)
            }
            Spacer()
            if added {
                Label("Added", systemImage: "checkmark.circle.fill")
                    .font(.caption)
                    .foregroundColor(.secondary)
            } else {
                Button("Add") { add(session) }
                    .disabled(!session.canSubscribe)
            }
        }
        .padding(.vertical, 4)
    }


    private var footer: some View {
        HStack {
            Text(sessions.isEmpty
                 ? ""
                 : "\(sessions.count) session" + (sessions.count == 1 ? "" : "s"))
                .font(.caption)
                .foregroundColor(.secondary)
            Spacer()
            Button("Refresh") {
                driverManager.refreshDiscoveredSessions()
                nmos.refresh()
            }
        }
        .padding()
    }

    /// Adds the session as a receive stream. Parameters come from the
    /// announcer's own SDP where it gave them, and fall back to this
    /// driver's own defaults where it didn't. addStream refuses what the
    /// device has no channels or no sample rate for, and the user is told.
    /// Nothing asks the driver or the active profile: the stream stays in the
    /// Manager (docs/deferred-findings.md).
    private func add(_ session: UnifiedSession) {
        let sdp = session.sdp
        let format = SDPAudioFormat(sdp: sdp)
        let channels = format?.channels ?? 8
        let rate = format.map { UInt32(clamping: $0.sampleRate) } ?? UInt32(driverManager.currentDeviceSampleRate)
        let encoding = format?.encoding == "L16" ? "L16" : "L24"

        // A transport file can say anything, including m=audio 70000: an
        // unchecked UInt16() on that traps and takes the app with it.
        guard let port = UInt16(exactly: session.port) else {
            driverManager.showAlert(title: "Cannot add that session",
                                    message: "Its description names port \(session.port), which "
                                           + "is not a UDP port.")
            return
        }

        let name = session.name.isEmpty ? "Discovered session" : session.name
        let result = driverManager.addStream(
            name: name,
            multicastIP: session.multicastAddress,
            port: port,
            numChannels: UInt16(clamping: channels),
            sampleRate: rate,
            encoding: encoding,
            ptpDomain: session.ptpDomain,
            description: "Discovered over \(session.routeLabel) from \(session.sourceAddress)"
        )
        if case .sampleRateMismatch(let streamRate, _) = result {
            mismatched = (session, streamRate)
        } else {
            driverManager.explainRefusal(result, of: name)
        }
    }

    private func changeDeviceAndAdd(_ session: UnifiedSession, at sampleRate: UInt32) {
        mismatched = nil
        let name = session.name.isEmpty ? "that session" : session.name
        if driverManager.changeSampleRate(to: sampleRate, for: name) { add(session) }
    }
}
