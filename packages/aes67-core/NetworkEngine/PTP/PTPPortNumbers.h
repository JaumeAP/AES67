//
// PTPPortNumbers.h
// AES67 core
//
// The portNumber of each PTP port that the programs of this repository may have
// on one host.
//
// All of them take their clock identity from the same interface, so the number
// is what tells one from another (IEEE 1588-2008 sec 7.5.2.3): a Delay_Resp is
// for one of them, and a slave does not follow what its own port sent. On macOS
// a slave beside a master of this host has to follow it, so they are two. On
// Linux it does not: aes67-ptpd and aes67-audiod on one interface do not hear
// each other (README.md of aes67-linux-ptpd, "Running it").
//
#pragma once

#include <cstdint>

namespace AES67 {

/// The port that can be master. On macOS the driver's, and also the slave that
/// takes its place when another clock is better (PTPArbitrator): one port in
/// two roles. On Linux that of aes67-ptpd.
inline constexpr uint16_t kMasterCapablePortNumber = 1;

/// A slave that never is a master: the driver's where it cannot be one
/// (PTPDInterface), and that of aes67-audiod on Linux.
inline constexpr uint16_t kSlaveOnlyPortNumber = 2;

/// The slave of aes67ptpd, a process beside the driver. macOS only.
inline constexpr uint16_t kDaemonPortNumber = 3;

static_assert(kMasterCapablePortNumber != kSlaveOnlyPortNumber &&
              kMasterCapablePortNumber != kDaemonPortNumber &&
              kSlaveOnlyPortNumber != kDaemonPortNumber);

} // namespace AES67
