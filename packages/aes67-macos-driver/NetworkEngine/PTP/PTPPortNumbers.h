//
// PTPPortNumbers.h
// AES67 macOS Driver
//
// The portNumber of each PTP port this driver may have on one Mac.
//
// All of them take their clock identity from the same interface, so the number
// is what tells one from another (IEEE 1588-2008 sec 7.5.2.3): a Delay_Resp is
// for one of them, and a slave does not follow what its own port sent. The
// daemon's slave has to follow the driver's master, so they are two.
//
#pragma once

#include <cstdint>

namespace AES67 {

/// The driver's port that can be master, and the slave that takes its place
/// when another clock is better (PTPArbitrator): one port in two roles.
inline constexpr uint16_t kMasterCapablePortNumber = 1;

/// The driver's slave where it cannot be master (PTPDInterface).
inline constexpr uint16_t kSlaveOnlyPortNumber = 2;

/// The slave of aes67ptpd, a process beside the driver.
inline constexpr uint16_t kDaemonPortNumber = 3;

static_assert(kMasterCapablePortNumber != kSlaveOnlyPortNumber &&
              kMasterCapablePortNumber != kDaemonPortNumber &&
              kSlaveOnlyPortNumber != kDaemonPortNumber);

} // namespace AES67
