//
// StillClocks.h
// AES67 macOS Driver - test support
//
// PTP clocks that start nothing and are all locked, or all not.
//
#pragma once

#include "NetworkEngine/PTP/StreamClocks.h"

namespace AES67::TestSupport {

class StillClocks : public DomainClocks {
public:
    explicit StillClocks(bool locked) : locked_(locked) {}
    void start(int, PTPRoleConstraint) override {}
    void stop(int) override {}
    PTPDiagnostics diagnostics(int) const override {
        PTPDiagnostics all;
        all.isLocked = locked_;
        return all;
    }

private:
    const bool locked_;
};

} // namespace AES67::TestSupport
