//
// CustomProperties.h
// AES67 macOS Driver
// The gateway: custom AudioObject properties AES67Device exposes on its own
// AudioObjectID, so ManagerApp — a separate process, no other channel to
// the driver running inside coreaudiod — can query live state instead of
// showing PTPDiagnosticView's old placeholder data.
//
// CoreAudio's AudioObjectGetPropertyData is already cross-process (that's
// its whole point: a plugin inside coreaudiod, queried by any client) —
// this needed no XPC, no shared files, no extra entitlements, just
// aspl::Object::RegisterCustomProperty (Driver/AES67Device.cpp) on the
// write side and the plain AudioObjectGetPropertyData Swift already uses
// elsewhere (DriverManager.swift's findAES67DeviceID) on the read side.
//
// Swift has no equivalent header to include, so the selector value and the
// dictionary key strings are declared identically in
// packages/aes67-macos-manager's Models/DriverManager.swift, PTP diagnostics —
// keep the two in sync by hand if either changes.
//
#pragma once

#include <CoreAudio/CoreAudio.h>

namespace AES67 {

// FourCharCode 'a67d' ("AES67 Diagnostics"). Custom property selectors just
// need to not collide with any kAudio*PropertySelector constant — this one
// won't, none of Apple's own selectors spell an ASCII word starting 'a67'.
inline constexpr AudioObjectPropertySelector kPTPDiagnosticsPropertySelector = 0x61363764;

// Keys in the CFPropertyListRef (a CFDictionary) this property returns.
// Values: masterClockID/role are CFString; everything else is CFNumber
// (Boolean as 0/1, matching how CFPropertyList already represents bools).
inline constexpr const char* kPTPDiagKeyIsConnected = "isConnected";
inline constexpr const char* kPTPDiagKeyIsLocked = "isLocked";
inline constexpr const char* kPTPDiagKeyMasterClockID = "masterClockID";
inline constexpr const char* kPTPDiagKeyClockClass = "clockClass";
inline constexpr const char* kPTPDiagKeyClockAccuracy = "clockAccuracy";
inline constexpr const char* kPTPDiagKeyOffsetNs = "offsetNs";
inline constexpr const char* kPTPDiagKeyOffsetDeviationNs = "offsetDeviationNs";
inline constexpr const char* kPTPDiagKeyCurrentDomain = "currentDomain";
inline constexpr const char* kPTPDiagKeyRole = "role";                 // "master" or "slave"
inline constexpr const char* kPTPDiagKeyEverWasMaster = "everWasMaster";
inline constexpr const char* kPTPDiagKeyHasCompetitor = "hasCompetitor";
inline constexpr const char* kPTPDiagKeyCompetitorPriority1 = "competitorPriority1";
inline constexpr const char* kPTPDiagKeyCompetitorPriority2 = "competitorPriority2";
inline constexpr const char* kPTPDiagKeySyncMessagesReceived = "syncMessagesReceived";
inline constexpr const char* kPTPDiagKeyAnnounceMessagesReceived = "announceMessagesReceived";
// A CFArray of CFStrings: the names of the streams that are silent until the
// clock of their domain locks, whatever the domain. Empty unless the
// installation requires the lock.
inline constexpr const char* kPTPDiagKeyWaitingStreams = "waitingStreams";

// FourCharCode 'a67s' ("AES67 Sessions") — the discovery gateway, same
// mechanism as the diagnostics one above. Returns a CFArray of
// CFDictionaries, one per session currently on the network, so ManagerApp
// can offer them instead of making the user type a multicast address by
// hand. Sessions that stop being refreshed drop out of the array on their
// own (SessionDirectory::kSessionTimeout).
//
// Every discoverer feeds one list: SAP announcements and sessions found as
// `_rtsp._tcp` services and described over RTSP. A session heard both ways
// is one element that says so in `sources` -- it used to be SAP only, so
// RAVENNA gear that registers a service and announces nothing reached the
// driver and never reached the app.
inline constexpr AudioObjectPropertySelector kDiscoveredSessionsPropertySelector = 0x61363773;

// Keys in each element of that array. sessionName/sourceAddress/
// multicastAddress/sdp are CFString; port/ptpDomain are CFNumber.
inline constexpr const char* kSessionKeyName = "sessionName";
inline constexpr const char* kSessionKeySourceAddress = "sourceAddress";
inline constexpr const char* kSessionKeyMulticastAddress = "multicastAddress";
inline constexpr const char* kSessionKeyPort = "port";
inline constexpr const char* kSessionKeyPtpDomain = "ptpDomain";
inline constexpr const char* kSessionKeySDP = "sdp";
// How this session was found: a CFArray of CFStrings, "sap" and/or "rtsp"
// (SessionDirectory::discoverySourceName). More than one when the same
// session was heard more than one way.
inline constexpr const char* kSessionKeySources = "sources";

// FourCharCode 'a67e' ("AES67 Elements") - the passive-PTP peer gateway.
// Returns a CFArray of CFDictionaries, one per distinct PTP clock identity
// currently seen on the network (PTPPeerObserver / PTPPeerTable), so
// ManagerApp can list which Dolby elements are present: a "master" peer is a
// source we would follow (an input, e.g. CP850/CP950), a "slave" peer is a
// sink we feed (an output, e.g. DAC3202/DMA), and distinct slaves are the
// count of chained DMA units. Peers that go silent drop out on their own
// (PTPPeerTable::kPeerTimeout).
inline constexpr AudioObjectPropertySelector kPtpPeersPropertySelector = 0x61363765;

// Keys in each element. clockId/oui/role/sourceIp are CFString; domain and
// messageCount are CFNumber. role is "master" | "slave" | "mixed" | "unknown".
inline constexpr const char* kPeerKeyClockId = "clockId";
inline constexpr const char* kPeerKeyOui = "oui";
inline constexpr const char* kPeerKeyRole = "role";
inline constexpr const char* kPeerKeySourceIp = "sourceIp";
inline constexpr const char* kPeerKeyDomain = "domain";
inline constexpr const char* kPeerKeyMessageCount = "messageCount";

// FourCharCode 'a67r' ("AES67 Receivers") - the RTCP receiver-report gateway.
// Returns a CFArray of CFDictionaries, one per distinct receiver that has sent
// an RTCP Sender/Receiver Report on one of this driver's transmit streams
// (RTCPMonitor / RTCPReceiverTable) - the second detection vector for a
// downstream amplifier beside the PTP one, for gear that emits RTCP.
inline constexpr AudioObjectPropertySelector kRtcpReceiversPropertySelector = 0x61363772;

// Keys per element. ssrc/packetCount are CFNumber; sourceIp/cname are CFString.
inline constexpr const char* kRcvrKeySSRC = "ssrc";
inline constexpr const char* kRcvrKeySourceIp = "sourceIp";
inline constexpr const char* kRcvrKeyCname = "cname";
inline constexpr const char* kRcvrKeyPacketCount = "packetCount";

} // namespace AES67
