//
// TestRTCPReceiverTable.cpp
// AES67 macOS Driver
// Pins the RTCP receiver-detection core: parsing SR/RR sender SSRCs and SDES
// CNAMEs from known bytes, malformed-packet robustness (no OOB), and the
// reporter aggregation + timeout. Header-only, no sockets.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <algorithm>
#include "doctest.h"

#include "NetworkEngine/Discovery/RTCPReceiverTable.h"

#include <cstdint>
#include <iostream>
#include <random>
#include <vector>

using namespace AES67;
using Clock = std::chrono::steady_clock;

static void put32(std::vector<uint8_t>& v, uint32_t x){ v.push_back(x>>24); v.push_back(x>>16); v.push_back(x>>8); v.push_back(x); }

// A minimal RR: V=2,RC=0,PT=201,len=1 (2 words) + sender SSRC. len field = words-1 = 1.
static std::vector<uint8_t> makeRR(uint32_t ssrc){
    std::vector<uint8_t> v; v.push_back(0x80); v.push_back(kRTCP_RR); v.push_back(0); v.push_back(1);
    put32(v, ssrc); return v;
}

TEST_CASE("Parse RR") {
    std::cout << "Test: parse a Receiver Report's sender SSRC... ";
    auto p = makeRR(0xDEADBEEF);
    auto r = RTCPReceiverTable::parse(p.data(), p.size());
    CHECK(r.valid);
    CHECK((r.reporterSSRCs.size()==1 && r.reporterSSRCs[0]==0xDEADBEEF));
    std::cout << "PASS" << std::endl;
}

TEST_CASE("Parse Compound S Rplus SDES") {
    std::cout << "Test: compound SR + SDES yields SSRC and CNAME... ";
    // SR: V=2,PT=200,len=1,SSRC.
    std::vector<uint8_t> v; v.push_back(0x80); v.push_back(kRTCP_SR); v.push_back(0); v.push_back(1);
    put32(v, 0x11223344);
    // SDES: header V=2,PT=202,RC=1; then chunk SSRC + CNAME item + end.
    std::vector<uint8_t> sdes; sdes.push_back(0x81); sdes.push_back(kRTCP_SDES); // len filled later
    std::vector<uint8_t> chunk; put32(chunk, 0x11223344);
    const char* cn = "amp-1"; chunk.push_back(1); chunk.push_back((uint8_t)5);
    for(int i=0;i<5;i++) chunk.push_back(cn[i]);
    chunk.push_back(0); // end of items
    while(chunk.size()%4) chunk.push_back(0); // pad chunk
    // total SDES bytes = 4 header + chunk; length in words - 1
    size_t total = 4 + chunk.size(); uint16_t words = (uint16_t)(total/4 - 1);
    sdes.push_back(words>>8); sdes.push_back(words&0xFF);
    sdes.insert(sdes.end(), chunk.begin(), chunk.end());
    v.insert(v.end(), sdes.begin(), sdes.end());

    auto r = RTCPReceiverTable::parse(v.data(), v.size());
    CHECK(r.valid);
    CHECK((r.reporterSSRCs.size()==1 && r.reporterSSRCs[0]==0x11223344));
    const bool found = std::any_of(r.cnames.begin(), r.cnames.end(), [](const auto& c) {
        return c.first == 0x11223344 && c.second == "amp-1";
    });
    CHECK(found);
    std::cout << "PASS" << std::endl;
}

TEST_CASE("Malformed No Crash") {
    std::cout << "Test: malformed/truncated RTCP never reads out of bounds... ";
    std::mt19937 rng(99);
    for(int i=0;i<200000;i++){
        size_t len = rng()%40;
        std::vector<uint8_t> v(len);
        std::generate(v.begin(), v.end(), [&rng] { return static_cast<uint8_t>(rng()); });
        auto r = RTCPReceiverTable::parse(v.empty()?nullptr:v.data(), len); (void)r;
    }
    // A version!=2 packet is rejected.
    std::vector<uint8_t> bad = {0x00,201,0,1,0,0,0,1};
    CHECK(!RTCPReceiverTable::parse(bad.data(),bad.size()).valid);
    // Length field overrunning the buffer -> not fully valid, no crash.
    std::vector<uint8_t> over = {0x80,201,0,99, 1,2,3,4};
    auto ro = RTCPReceiverTable::parse(over.data(), over.size());
    CHECK(ro.reporterSSRCs.empty());
    std::cout << "PASS" << std::endl;
}

TEST_CASE("Aggregate And Timeout") {
    std::cout << "Test: distinct reporters counted, stale ones evicted... ";
    RTCPReceiverTable t; auto now=Clock::now();
    t.record(1,"10.0.0.1","",now);
    t.record(1,"10.0.0.1","",now); // same reporter twice -> one row
    t.record(2,"10.0.0.2","amp-2",now);
    t.record(3,"10.0.0.3","",now);
    CHECK(t.size()==3);
    // Let #1 go stale, refresh #2/#3.
    auto later = now + RTCPReceiverTable::kReporterTimeout + std::chrono::seconds(1);
    t.record(2,"10.0.0.2","",later); t.record(3,"10.0.0.3","",later);
    t.sweep(later);
    CHECK(t.size()==2);
    std::cout << "PASS" << std::endl;
}

TEST_CASE("Size Cap Evicts Least Recently Seen") {
    std::cout << "Test: an SSRC spoof flood cannot grow the table past kMaxReporters... ";
    RTCPReceiverTable t; auto now=Clock::now();
    for (uint32_t i = 0; i < RTCPReceiverTable::kMaxReporters; ++i) {
        t.record(i, "10.0.0.9", "", now + std::chrono::milliseconds(i));
    }
    CHECK(t.size() == RTCPReceiverTable::kMaxReporters);
    // One more distinct SSRC: stays at the cap, oldest row (ssrc 0) gone.
    t.record(0xFFFFFFFF, "10.0.0.10", "flood", now + std::chrono::seconds(5));
    CHECK(t.size() == RTCPReceiverTable::kMaxReporters);
    bool sawNew=false, sawEvicted=false;
    for (const auto& r : t.reporters()) {
        if (r.ssrc == 0xFFFFFFFF) sawNew = true;
        if (r.ssrc == 0) sawEvicted = true;
    }
    CHECK(sawNew);
    CHECK(!sawEvicted);
    std::cout << "PASS" << std::endl;
}

// One SDES chunk: SSRC, a CNAME, the terminating null and its padding.
static void putChunk(std::vector<uint8_t>& v, uint32_t ssrc, const std::string& cname){
    put32(v, ssrc); v.push_back(1); v.push_back(static_cast<uint8_t>(cname.size()));
    v.insert(v.end(), cname.begin(), cname.end());
    v.push_back(0);
    while(v.size()%4) v.push_back(0);
}

// Fills in the length field, which counts the 32-bit words after the first.
static void closePacket(std::vector<uint8_t>& v){
    const size_t words = v.size()/4 - 1;
    v[2] = static_cast<uint8_t>(words>>8); v[3] = static_cast<uint8_t>(words);
}

TEST_CASE("SDES holds as many chunks as its header counts") {
    // RFC 3550 sec 6.5: SC is the number of chunks, and zero is legal. What
    // follows the last one is not a chunk because it looks like one.
    std::vector<uint8_t> v = {0x81, kRTCP_SDES, 0, 0};
    putChunk(v, 0x11, "one");
    putChunk(v, 0x22, "two");
    closePacket(v);

    const auto counted = RTCPReceiverTable::parse(v.data(), v.size());
    REQUIRE(counted.cnames.size() == 1);
    CHECK(counted.cnames[0].first == 0x11);

    v[0] = 0x82;
    CHECK(RTCPReceiverTable::parse(v.data(), v.size()).cnames.size() == 2);
    v[0] = 0x80;
    CHECK(RTCPReceiverTable::parse(v.data(), v.size()).cnames.empty());
}

TEST_CASE("Padding is taken off before the packet is read") {
    // RFC 3550 sec 6.4.1: with P set, the last octet counts the padding,
    // itself included, and the padding "should be ignored". Here it holds a
    // second chunk's worth of bytes that the header's SC would admit.
    std::vector<uint8_t> v = {0xA2, kRTCP_SDES, 0, 0};
    putChunk(v, 0x11, "one");
    const size_t content = v.size();
    putChunk(v, 0x22, "two");
    put32(v, 0);
    v.back() = static_cast<uint8_t>(v.size() - content);
    closePacket(v);

    const auto padded = RTCPReceiverTable::parse(v.data(), v.size());
    CHECK(padded.valid);
    REQUIRE(padded.cnames.size() == 1);
    CHECK(padded.cnames[0].first == 0x11);

    // A report padded with one more word is still that report.
    std::vector<uint8_t> rr = {0xA0, kRTCP_RR, 0, 2, 0, 0, 0, 7, 0, 0, 0, 4};
    const auto report = RTCPReceiverTable::parse(rr.data(), rr.size());
    CHECK(report.valid);
    CHECK((report.reporterSSRCs.size() == 1 && report.reporterSSRCs[0] == 7));

    // Counts that cannot be: none, not a multiple of four, more than there is.
    for (const uint8_t count : {0, 3, 12, 255}) {
        CAPTURE(static_cast<int>(count));
        rr.back() = count;
        const auto bad = RTCPReceiverTable::parse(rr.data(), rr.size());
        CHECK_FALSE(bad.valid);
        CHECK(bad.reporterSSRCs.empty());
    }
}

TEST_CASE("A reporter is removed only on the word of its own address") {
    RTCPReceiverTable t;
    t.record(1, "10.0.0.1", "", Clock::now());
    t.remove(1, "10.0.0.9");
    t.remove(1, "");
    t.remove(2, "10.0.0.1");
    CHECK(t.size() == 1);
    t.remove(1, "10.0.0.1");
    CHECK(t.size() == 0);
}
