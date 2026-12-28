// Copyright © 2026 Jaume Puig. All rights reserved. See LICENSE.
//
// OwnClockIdentity.h
// The clock identity this host gives its own PTP ports.
//
// IEEE 1588 has one identity for a clock, whatever the number of its ports,
// and no two clocks may share it: a master that hears its own identity takes
// the message for its own and ignores it, so two hosts with the same one would
// both send.
//

#pragma once

#include "NetworkEngine/PTP/PTPProtocolTypes.h"

#include <optional>
#include <string>

namespace AES67 {

/// The identity made from the MAC of this interface, or nothing when it has
/// no address of its own (Ravenna::hardwareAddressOf says when that is).
std::optional<PTPClockIdentity> clockIdentityOfInterface(const std::string& interfaceName);

/// The identity of this host when the interface gives none. On macOS it comes
/// from the host's UUID, which the system keeps: the driver and aes67ptpd are
/// two users that share no file they can both write, and this way they need
/// none to agree, today and after a restart. Elsewhere, and if the UUID cannot
/// be read, it is random and lasts as long as the process.
PTPClockIdentity clockIdentityOfHost();

} // namespace AES67
