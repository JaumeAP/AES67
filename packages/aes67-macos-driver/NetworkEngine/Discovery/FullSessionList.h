//
// FullSessionList.h
// AES67 macOS Driver
//
// Which session goes when a list is full and another one is heard. The one
// rule for the listener's list and for the directory.
//
#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <map>
#include <string_view>
#include <tuple>
#include <vector>

namespace AES67 {

/// What a full list is divided by for the most that one host may have of it.
/// More than any sender announces, so whoever has more is a flood or a fault:
/// 250 of 1000.
constexpr size_t kHostShareDivisor = 4;

/// What firstToGo() goes by.
struct ListedSession {
    std::string_view host;
    bool isRepeated;  ///< heard more than once
    std::chrono::steady_clock::time_point lastSeen;
};

/// The one to go. While the sessions heard only once are more than one host may
/// have, it is one of them, whoever announces the others: a gateway with
/// hundreds of live ones keeps them all while made-up ones pour in.
///
/// Otherwise it is one of the host with the most, when that is more than one
/// host may have: made-up sessions that are repeated look alive, and would push
/// out every real one that is heard for the first time. Sessions spread over
/// four or more source addresses avoid this rule, and the source address of a
/// UDP packet can be forged. A real host with more than its share loses what is
/// over it, when the list is full of sessions that are repeated.
///
/// Of those, or of all when no host has too many, one heard only once, and of
/// those the LEAST-recently-seen, not the earliest-inserted: a live session
/// that keeps refreshing must never be evicted ahead of a stale one.
///
/// `describe` gives the ListedSession of one. To be asked before the new one is
/// in the list, or among sessions that all repeat it would be the one to go,
/// every time.
template <typename Session, typename Describe>
typename std::vector<Session>::iterator firstToGo(std::vector<Session>& all, Describe describe) {
    const size_t share = all.size() / kHostShareDivisor;
    const auto heardOnce = static_cast<size_t>(std::count_if(
        all.begin(), all.end(), [&](const Session& one) { return !describe(one).isRepeated; }));
    const bool isOfThose = heardOnce > share;

    std::map<std::string_view, size_t> had;  // in order, so that a tie has one answer
    for (const Session& one : all) {
        const ListedSession listed = describe(one);
        if (!isOfThose || !listed.isRepeated) ++had[listed.host];
    }
    const auto worst = std::max_element(
        had.begin(), had.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
    const bool isFlood = worst != had.end() && worst->second > share;

    const auto keptFor = [&](const Session& one) {
        const ListedSession listed = describe(one);
        return std::make_tuple(isOfThose && listed.isRepeated,
                               isFlood && listed.host != worst->first, listed.isRepeated,
                               listed.lastSeen);
    };
    return std::min_element(all.begin(), all.end(), [&](const Session& a, const Session& b) {
        return keptFor(a) < keptFor(b);
    });
}

} // namespace AES67
