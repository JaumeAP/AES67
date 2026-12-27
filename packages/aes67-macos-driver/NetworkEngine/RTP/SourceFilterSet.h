//
// SourceFilterSet.h
// AES67 macOS Driver
//
// The source filters of a session (RFC 4570), as a receiver applies them to
// the address each packet came from.
//
// Built from SDPSession::sourceFilters and nothing else: sourceAddress is set
// in other ways too, and never makes a receiver drop a packet.
//
// takes() does not allocate or lock. One thread calls it.
//
#pragma once

#include "Driver/SDPParser.h"

#include <arpa/inet.h>
#include <netinet/in.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace AES67 {
namespace RTP {

class SourceFilterSet {
public:
    /// Takes everybody.
    SourceFilterSet() = default;

    /// The filters that are about packets sent to `destination`.
    SourceFilterSet(const std::vector<SDPSourceFilter>& filters, const std::string& destination) {
        for (const SDPSourceFilter& filter : filters) {
            if (!filter.appliesTo(destination)) continue;
            for (const std::string& source : filter.sources) {
                struct in_addr address{};
                if (inet_pton(AF_INET, source.c_str(), &address) == 1) {
                    // What a sender wrote that did not know its own address.
                    // No packet comes from it: held to, it refuses them all.
                    if (!filter.exclude && address.s_addr == INADDR_ANY) continue;
                    (filter.exclude ? excluded_ : included_).push_back(address.s_addr);
                } else {
                    unreadable_.push_back(source);
                    includeReadable_ = includeReadable_ && filter.exclude;
                }
            }
        }
        // RFC 4570 also allows host names, which nothing here looks up.
        // Holding to a list that can only be read in part would silence a
        // sender the description does name.
        if (!includeReadable_) included_.clear();
    }

    /// Whether to take a packet from this address, in network byte order.
    /// Counts the ones it refuses.
    bool takes(in_addr_t source) {
        const auto lists = [source](const std::vector<in_addr_t>& addresses) {
            return std::find(addresses.begin(), addresses.end(), source) != addresses.end();
        };
        if (!lists(excluded_) && (included_.empty() || lists(included_))) return true;
        ++refused_;
        return false;
    }

    uint64_t refused() const { return refused_; }

    /// The entries that are not IPv4 addresses, incl and excl alike.
    const std::vector<std::string>& unreadable() const { return unreadable_; }

    /// False when an unreadable incl entry has switched the incl lists off.
    bool includeReadable() const { return includeReadable_; }

private:
    std::vector<in_addr_t> included_;
    std::vector<in_addr_t> excluded_;
    std::vector<std::string> unreadable_;
    bool includeReadable_{true};
    uint64_t refused_{0};
};

}  // namespace RTP
}  // namespace AES67
