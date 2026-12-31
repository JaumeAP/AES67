//
// PTPSlaveCounters.h
// AES67 macOS Driver
//
// What PTPSlave counts, for its diagnostics. Written by its receive and request
// threads and read by anyone.
//
#pragma once

#include <atomic>
#include <initializer_list>

namespace AES67 {

struct PTPSlaveCounters {
    std::atomic<int> sync{0};
    std::atomic<int> followUp{0};
    std::atomic<int> delayReqSent{0};
    std::atomic<int> delayResp{0};
    std::atomic<int> announce{0};
    std::atomic<int> domainMismatch{0};
    std::atomic<int> oneStepRejected{0};
    std::atomic<int> sdoIdMismatch{0};
    std::atomic<int> malformed{0};
    std::atomic<int> pdelayReqSent{0};
    std::atomic<int> pdelayResp{0};
    std::atomic<int> pdelayRespFollowUp{0};
    std::atomic<int> pdelayReqAnswered{0};

    /// What start() sets to zero: all of them.
    void resetForStart() {
        for (std::atomic<int>* count : {&sync, &followUp, &delayReqSent, &delayResp, &announce,
                                        &domainMismatch, &oneStepRejected, &sdoIdMismatch,
                                        &malformed, &pdelayReqSent, &pdelayResp,
                                        &pdelayRespFollowUp, &pdelayReqAnswered}) {
            count->store(0, std::memory_order_relaxed);
        }
    }
};

}  // namespace AES67
