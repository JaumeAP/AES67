// Copyright © 2026 Jaume Puig. All rights reserved. See LICENSE.
//
// OwnClockIdentity.cpp
//

#include "NetworkEngine/PTP/OwnClockIdentity.h"

#include "Ravenna/NetworkInterfaces.h"

#include <array>
#include <cstdint>
#include <random>

#ifdef __APPLE__
#include <ctime>
#include <unistd.h>
#endif

namespace AES67 {

namespace {

std::array<uint8_t, 16> hostId() {
    std::array<uint8_t, 16> id{};
#ifdef __APPLE__
    const struct timespec wait = {1, 0};
    if (gethostuuid(id.data(), &wait) == 0 && id != std::array<uint8_t, 16>{}) return id;
#endif
    std::random_device random;
    for (uint8_t& octet : id) octet = static_cast<uint8_t>(random());
    return id;
}

} // namespace

std::optional<PTPClockIdentity> clockIdentityOfInterface(const std::string& interfaceName) {
    const auto address = Ravenna::hardwareAddressOf(interfaceName);
    if (!address) return std::nullopt;
    return PTPClockIdentity::fromMAC(address->data());
}

PTPClockIdentity clockIdentityOfHost() {
    // Asked for once: when it is random, every port still has to get the same.
    static const PTPClockIdentity identity = PTPClockIdentity::fromHostId(hostId());
    return identity;
}

} // namespace AES67
