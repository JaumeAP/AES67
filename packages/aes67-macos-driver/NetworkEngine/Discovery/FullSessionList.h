//
// FullSessionList.h
// AES67 macOS Driver
//
// Which session goes when a list is full and another one is heard. The one
// rule for the listener's list and for the directory.
//
#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace AES67 {

/// What a full list is divided by for the most that one host may have of it.
/// More than any sender announces, so whoever has more is a flood or a fault:
/// 250 of 1000.
constexpr size_t kHostShareDivisor = 4;

/// The one to go. Of the host with the most sessions, when that is more than
/// one host may have: made-up sessions that are repeated look alive, and would
/// push out every real one that is heard for the first time. Sessions spread
/// over four or more source addresses avoid this rule, and the source address
/// of a UDP packet can be forged.
///
/// Of those, or of all when no host has too many, one heard only once, and of
/// those the LEAST-recently-seen, not the earliest-inserted: a live session
/// that keeps refreshing must never be evicted ahead of a stale one. `isRepeat`
/// tells whether a session was heard more than once.
///
/// To be asked before the new one is in the list, or among sessions that all
/// repeat it would be the one to go, every time.
template <typename Session, typename IsRepeat>
typename std::vector<Session>::iterator firstToGo(std::vector<Session>& all, IsRepeat isRepeat) {
    std::unordered_map<std::string, size_t> had;
    for (const Session& one : all) ++had[one.sourceAddress];
    const auto worst = std::max_element(
        had.begin(), had.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
    const bool isFlood = worst != had.end() && worst->second > all.size() / kHostShareDivisor;
    const auto keptFor = [&](const Session& one) {
        return std::make_tuple(isFlood && one.sourceAddress != worst->first, isRepeat(one),
                               one.lastSeen);
    };
    return std::min_element(all.begin(), all.end(), [&](const Session& a, const Session& b) {
        return keptFor(a) < keptFor(b);
    });
}

} // namespace AES67
