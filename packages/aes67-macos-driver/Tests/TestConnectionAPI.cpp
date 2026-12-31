//
// TestConnectionAPI.cpp
// AES67 macOS Driver
//
// The IS-05 Connection API: what a controller sees, and what happens when
// it patches.
//
// The routing is exercised directly and the server over a real loopback
// socket, because the two can disagree: a route that answers correctly
// and a server that never reaches it is a control that does not control.
//
// The refusals matter as much as the answers. A sender that accepted a
// patch and did nothing, or an `active` endpoint that let itself be
// written, would each look like a working connection to a controller and
// leave the audio where it was.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "Driver/SDPParser.h"
#include "NetworkEngine/Discovery/ConnectionAPIServer.h"
#include "NetworkEngine/JsonEscape.h"
#include "Ravenna/HTTPClient.h"
#include "support/RudeClient.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace AES67;

namespace {

const std::string kSenderId = "11111111-2222-4333-8444-555555555555";
const std::string kReceiverId = "66666666-7777-4888-8999-aaaaaaaaaaaa";

const std::string kSDP =
    "v=0\r\n"
    "o=- 1 1 IN IP4 192.168.0.16\r\n"
    "s=Studio Mic 1\r\n"
    "c=IN IP4 239.69.0.1/32\r\n"
    "t=0 0\r\n"
    "m=audio 5004 RTP/AVP 96\r\n"
    "a=rtpmap:96 L24/48000/2\r\n";

ConnectionSender testSender() {
    ConnectionSender sender;
    sender.id = kSenderId;
    sender.label = "Studio Mic 1";
    sender.multicastAddress = "239.69.0.1";
    sender.port = 5004;
    sender.sourceAddress = "192.168.0.16";
    sender.sdp = kSDP;
    return sender;
}

ConnectionReceiver testReceiver() {
    ConnectionReceiver receiver;
    receiver.id = kReceiverId;
    receiver.label = "Desk Return";
    receiver.multicastAddress = "239.69.0.9";
    receiver.port = 5004;
    return receiver;
}

/// A server wired to the two lists and a patcher that records what it was
/// asked for.
struct Fixture {
    ConnectionAPIServer server{0};
    std::vector<std::pair<std::string, ConnectionPatch>> patches;
    std::vector<std::pair<std::string, ConnectionPatch>> senderPatches;
    bool patchAnswer{true};
    bool senderPatchAnswer{true};
    /// Whether the driver gave the server a way to re-address a sender. False
    /// is what a driver that keeps its senders to itself looks like, and the
    /// server answers 501 for it.
    bool senderPatchable{false};

    bool start() {
        ConnectionSenderPatcher senderPatcher;
        if (senderPatchable) {
            senderPatcher = [this](const std::string& id, const ConnectionPatch& patch) {
                senderPatches.emplace_back(id, patch);
                return senderPatchAnswer;
            };
        }
        return server.start([] { return std::vector<ConnectionSender>{testSender()}; },
                            [] { return std::vector<ConnectionReceiver>{testReceiver()}; },
                            [this](const std::string& id, const ConnectionPatch& patch) {
                                patches.emplace_back(id, patch);
                                return patchAnswer;
                            },
                            std::move(senderPatcher));
    }
};

std::string base() { return std::string("/x-nmos/connection/v1.1"); }

} // namespace

TEST_CASE("The tree a controller walks") {
    Fixture fixture;
    REQUIRE(fixture.start());
    const ConnectionAPIServer& api = fixture.server;

    CHECK(api.route("GET", base(), "").body.find("single/") != std::string::npos);
    CHECK(api.route("GET", base() + "/single", "").body.find("receivers/") != std::string::npos);
    CHECK(api.route("GET", base() + "/single/senders", "").body.find(kSenderId) !=
          std::string::npos);
    CHECK(api.route("GET", base() + "/single/receivers", "").body.find(kReceiverId) !=
          std::string::npos);

    const auto leaves = api.route("GET", base() + "/single/senders/" + kSenderId, "");
    CHECK(leaves.body.find("constraints/") != std::string::npos);
    CHECK(leaves.body.find("transportfile/") != std::string::npos);

    // A receiver has no transport file: it is not the one describing a
    // stream.
    const auto receiverLeaves = api.route("GET", base() + "/single/receivers/" + kReceiverId, "");
    CHECK(receiverLeaves.body.find("transportfile/") == std::string::npos);
}

TEST_CASE("What is not there answers, rather than hanging or guessing") {
    Fixture fixture;
    REQUIRE(fixture.start());
    const ConnectionAPIServer& api = fixture.server;

    CHECK(api.route("GET", "/x-nmos/connection/v1.0/single/senders", "").status == 404);
    CHECK(api.route("GET", base() + "/single/senders/nope", "").status == 404);
    CHECK(api.route("GET", base() + "/single/nonsense", "").status == 404);
    CHECK(api.route("GET", "/x-nmos/node/v1.3/self", "").status == 404);
    // Bulk staging takes a POST and nothing else, so a PATCH to it is a 405
    // on a resource that is plainly there rather than a 404.
    CHECK(api.route("PATCH", base() + "/bulk/receivers", "{}").status == 405);
    CHECK(api.route("GET", base() + "/bulk/receivers", "").status == 405);
}

TEST_CASE("A sender describes itself and refuses to be told what to do") {
    Fixture fixture;
    REQUIRE(fixture.start());
    const ConnectionAPIServer& api = fixture.server;

    const auto file = api.route("GET", base() + "/single/senders/" + kSenderId + "/transportfile", "");
    CHECK(file.status == 200);
    CHECK(file.contentType == "application/sdp");
    CHECK(file.body == kSDP);

    const auto type = api.route("GET", base() + "/single/senders/" + kSenderId + "/transporttype", "");
    // The base URN: this endpoint's schema is an enum of the four bases and
    // rtp.mcast is not one of them. IS-04 publishes the multicast half.
    CHECK(type.body == "\"urn:x-nmos:transport:rtp\"");

    const auto active = api.route("GET", base() + "/single/senders/" + kSenderId + "/active", "");
    CHECK(active.status == 200);
    CHECK(active.body.find("\"destination_port\":5004") != std::string::npos);
    CHECK(active.body.find("239.69.0.1") != std::string::npos);

    // A driver that gave no way to re-address its senders keeps saying so:
    // accepting the patch and doing nothing would look like a connection.
    CHECK(api.route("PATCH", base() + "/single/senders/" + kSenderId + "/staged", "{}").status ==
          501);
    CHECK(fixture.patches.empty());
    CHECK(fixture.senderPatches.empty());
}

TEST_CASE("A sender is re-addressed when the driver can do it") {
    // Which is the only way to route into gear with no control protocol: a
    // Dolby Atmos Connect unit listens where its manual says and answers
    // nothing, so what a crosspoint configures is the source.
    Fixture fixture;
    fixture.senderPatchable = true;
    REQUIRE(fixture.start());

    const std::string body =
        R"({"master_enable":true,)"
        R"("transport_params":[{"destination_ip":"239.81.83.67","destination_port":6517}],)"
        R"("activation":{"mode":"activate_immediate"}})";
    const auto reply =
        fixture.server.route("PATCH", base() + "/single/senders/" + kSenderId + "/staged", body);

    CHECK(reply.status == 200);
    REQUIRE(fixture.senderPatches.size() == 1);
    CHECK(fixture.senderPatches.front().first == kSenderId);

    const ConnectionPatch& patch = fixture.senderPatches.front().second;
    // destination_ip is the sender's name for it; the receiver's is
    // multicast_ip, and one parser reads both.
    CHECK(patch.multicastAddress.value_or("") == "239.81.83.67");
    CHECK(patch.port.value_or(0) == 6517);
    CHECK(patch.masterEnable);

    // And what it answers is where it was told to go, which is what a
    // controller reads back.
    CHECK(reply.body.find("239.81.83.67") != std::string::npos);
    CHECK(reply.body.find("6517") != std::string::npos);

    // The receivers' patcher is untouched: these are different resources.
    CHECK(fixture.patches.empty());
}

TEST_CASE("A driver that refuses to re-address a sender is a 500") {
    Fixture fixture;
    fixture.senderPatchable = true;
    fixture.senderPatchAnswer = false;
    REQUIRE(fixture.start());

    const auto reply = fixture.server.route(
        "PATCH", base() + "/single/senders/" + kSenderId + "/staged",
        R"({"transport_params":[{"destination_ip":"239.81.83.67"}],)"
        R"("activation":{"mode":"activate_immediate"}})");
    CHECK(reply.status == 500);
    CHECK(fixture.senderPatches.size() == 1);
}

TEST_CASE("Patching a receiver reaches the driver") {
    Fixture fixture;
    REQUIRE(fixture.start());
    ConnectionAPIServer& api = fixture.server;

    const std::string patchBody =
        "{\n"
        "  \"master_enable\": true,\n"
        "  \"sender_id\": \"" + kSenderId + "\",\n"
        "  \"transport_params\": [{ \"multicast_ip\": \"239.69.0.1\", "
        "\"destination_port\": 5004, \"interface_ip\": \"192.168.0.20\" }],\n"
        "  \"transport_file\": { \"data\": \"v=0\\r\\n\", \"type\": \"application/sdp\" },\n"
        "  \"activation\": { \"mode\": \"activate_immediate\" }\n"
        "}\n";

    const auto reply = api.route("PATCH", base() + "/single/receivers/" + kReceiverId + "/staged",
                                 patchBody);
    CHECK(reply.status == 200);

    REQUIRE(fixture.patches.size() == 1);
    const auto& [id, patch] = fixture.patches[0];
    CHECK(id == kReceiverId);
    CHECK(patch.masterEnable);
    CHECK(patch.senderId.value_or("") == kSenderId);
    CHECK(patch.multicastAddress.value_or("") == "239.69.0.1");
    CHECK(patch.port.value_or(0) == 5004);
    CHECK(patch.interfaceAddress.value_or("") == "192.168.0.20");
    CHECK(patch.transportFile.has_value());

    // What comes back is what was asked for, which is what a controller
    // reads to confirm the staging.
    CHECK(reply.body.find("\"sender_id\":\"" + kSenderId + "\"") != std::string::npos);
    CHECK(reply.body.find("\"destination_port\":5004") != std::string::npos);
}

TEST_CASE("A driver that refuses the patch is a 500, not a silent success") {
    Fixture fixture;
    fixture.patchAnswer = false;
    REQUIRE(fixture.start());

    const auto reply = fixture.server.route(
        "PATCH", base() + "/single/receivers/" + kReceiverId + "/staged",
        R"({"master_enable":false,"activation":{"mode":"activate_immediate"}})");
    CHECK(reply.status == 500);
}

TEST_CASE("active names the sender a receiver is connected to") {
    // The Manager's matrix reads this field and nothing else to decide
    // whether a cell is on, so a receiver that is connected but reports a
    // null sender_id can never be shown connected -- and never
    // disconnected, since the button that would do it hangs off that cell.
    // The device's own map of receiver id to sender id is wiring inside
    // coreaudiod; both of its branches reach the wire as this lister's two
    // answers, which is what these two cases stand in for.
    SUBCASE("a connected receiver names it") {
        ConnectionAPIServer api{0};
        REQUIRE(api.start([] { return std::vector<ConnectionSender>{testSender()}; },
                          [] {
                              ConnectionReceiver receiver = testReceiver();
                              receiver.senderId = kSenderId;
                              receiver.enabled = true;
                              // A receiver that is taking something is taking
                              // a described stream, and the file is what
                              // describes it.
                              receiver.sdp = kSDP;
                              return std::vector<ConnectionReceiver>{receiver};
                          },
                          [](const std::string&, const ConnectionPatch&) { return true; }));
        const auto active = api.route("GET", base() + "/single/receivers/" + kReceiverId + "/active", "");
        CHECK(active.status == 200);
        CHECK(active.body.find("\"sender_id\":\"" + kSenderId + "\"") != std::string::npos);
        CHECK(active.body.find("\"master_enable\":true") != std::string::npos);
        // staged reads the same, this driver staging nothing for later.
        const auto staged = api.route("GET", base() + "/single/receivers/" + kReceiverId + "/staged", "");
        CHECK(staged.body.find("\"sender_id\":\"" + kSenderId + "\"") != std::string::npos);
    }

    SUBCASE("a receiver connected to nothing says null") {
        Fixture fixture;
        REQUIRE(fixture.start());
        const auto active = fixture.server.route(
            "GET", base() + "/single/receivers/" + kReceiverId + "/active", "");
        CHECK(active.status == 200);
        CHECK(active.body.find("\"sender_id\":null") != std::string::npos);
    }
}

TEST_CASE("active reports and is never written") {
    Fixture fixture;
    REQUIRE(fixture.start());
    CHECK(fixture.server.route("PATCH", base() + "/single/receivers/" + kReceiverId + "/active",
                               "{}").status == 405);
    CHECK(fixture.patches.empty());
}

TEST_CASE("A partial patch changes what it names and nothing else") {
    // IS-05 patches are partial by design: a controller turning a receiver
    // off sends master_enable and nothing else, and reading absent fields
    // as zeroes would silently re-address the stream. The driver is handed
    // the whole resulting state, so what was not named is what it had.
    Fixture fixture;
    REQUIRE(fixture.start());
    const std::string staged = base() + "/single/receivers/" + kReceiverId + "/staged";

    // Without an activation it is stored, and nothing reaches the driver.
    CHECK(fixture.server.route("PATCH", staged, R"({"master_enable":false})").status == 200);
    CHECK(fixture.patches.empty());

    CHECK(fixture.server
              .route("PATCH", staged, R"({"activation":{"mode":"activate_immediate"}})")
              .status == 200);
    REQUIRE(fixture.patches.size() == 1);
    const ConnectionPatch& patch = fixture.patches[0].second;
    CHECK_FALSE(patch.masterEnable);
    CHECK_FALSE(patch.senderId.has_value());
    CHECK(patch.multicastAddress.value_or("") == "239.69.0.9");
    CHECK(patch.port.value_or(0) == 5004);
    CHECK_FALSE(patch.sourceAddress.has_value());
    CHECK_FALSE(patch.interfaceAddress.has_value());
    CHECK_FALSE(patch.transportFile.has_value());
}

TEST_CASE("A scheduled activation takes what it promised, not what is staged by then") {
    Fixture fixture;
    fixture.senderPatchable = true;
    REQUIRE(fixture.start());
    const std::string receiver = base() + "/single/receivers/" + kReceiverId + "/staged";
    const std::string sender = base() + "/single/senders/" + kSenderId + "/staged";
    const std::string later =
        R"("activation":{"mode":"activate_scheduled_relative","requested_time":"0:100000000"}})";

    CHECK(fixture.server
              .route("PATCH", receiver,
                     R"({"sender_id":")" + kSenderId +
                         R"(","transport_params":[{"multicast_ip":"239.69.0.20"}],)" + later)
              .status == 202);
    CHECK(fixture.server
              .route("PATCH", sender,
                     R"({"transport_params":[{"destination_ip":"239.69.0.21"}],)" + later)
              .status == 202);
    // Staged and not activated, while both wait.
    CHECK(fixture.server
              .route("PATCH", receiver,
                     R"({"sender_id":null,"transport_params":[{"multicast_ip":"239.69.0.30"}]})")
              .status == 200);
    CHECK(fixture.server
              .route("PATCH", sender, R"({"transport_params":[{"destination_ip":"239.69.0.31"}]})")
              .status == 200);
    CHECK(fixture.patches.empty());
    CHECK(fixture.senderPatches.empty());

    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(fixture.server.route("GET", receiver, "").status == 200);

    REQUIRE(fixture.patches.size() == 1);
    CHECK(fixture.patches[0].second.multicastAddress.value_or("") == "239.69.0.20");
    CHECK(fixture.patches[0].second.senderId.value_or("") == kSenderId);
    REQUIRE(fixture.senderPatches.size() == 1);
    CHECK(fixture.senderPatches[0].second.multicastAddress.value_or("") == "239.69.0.21");
}

TEST_CASE("An immediate activation takes what is staged, while a scheduled one waits") {
    Fixture fixture;
    REQUIRE(fixture.start());
    const std::string staged = base() + "/single/receivers/" + kReceiverId + "/staged";

    CHECK(fixture.server
              .route("PATCH", staged,
                     R"({"transport_params":[{"multicast_ip":"239.69.0.20"}],)"
                     R"("activation":{"mode":"activate_scheduled_relative","requested_time":"60:0"}})")
              .status == 202);
    CHECK(fixture.server
              .route("PATCH", staged,
                     R"({"transport_params":[{"multicast_ip":"239.69.0.30"}],)"
                     R"("activation":{"mode":"activate_immediate"}})")
              .status == 200);

    REQUIRE(fixture.patches.size() == 1);
    CHECK(fixture.patches[0].second.multicastAddress.value_or("") == "239.69.0.30");
}

TEST_CASE("A null sender_id is not the same as not mentioning it") {
    // Null is a controller disconnecting the receiver.
    std::vector<ConnectionPatch> patches;
    ConnectionAPIServer api{0};
    REQUIRE(api.start([] { return std::vector<ConnectionSender>{}; },
                      [] {
                          ConnectionReceiver receiver = testReceiver();
                          receiver.senderId = kSenderId;
                          return std::vector<ConnectionReceiver>{receiver};
                      },
                      [&patches](const std::string&, const ConnectionPatch& patch) {
                          patches.push_back(patch);
                          return true;
                      }));
    const std::string staged = base() + "/single/receivers/" + kReceiverId + "/staged";

    CHECK(api.route("PATCH", staged, R"({"activation":{"mode":"activate_immediate"}})").status ==
          200);
    CHECK(api.route("PATCH", staged,
                    R"({"sender_id":null,"activation":{"mode":"activate_immediate"}})")
              .status == 200);
    REQUIRE(patches.size() == 2);
    CHECK(patches[0].senderId == std::optional<std::string>(kSenderId));
    CHECK_FALSE(patches[1].senderId.has_value());
}

TEST_CASE("Garbage where a port goes is refused") {
    // Rather than a zero taken from it, or the rest of the patch applied.
    Fixture fixture;
    REQUIRE(fixture.start());
    const std::string staged = base() + "/single/receivers/" + kReceiverId + "/staged";
    const auto patchPort = [&](const std::string& port) {
        return fixture.server
            .route("PATCH", staged,
                   R"({"transport_params":[{"destination_port":)" + port +
                       R"(}],"activation":{"mode":"activate_immediate"}})")
            .status;
    };

    CHECK(patchPort("\"soon\"") == 400);
    CHECK(fixture.patches.empty());
    CHECK(patchPort("5006") == 200);
    REQUIRE(fixture.patches.size() == 1);
    CHECK(fixture.patches[0].second.port.value_or(0) == 5006);
}

TEST_CASE("A transport file cannot forge the fields around it") {
    // `data` is an entire SDP chosen by the caller. While the fields were
    // located with a plain find() over the whole body, an SDP carrying the
    // text of another field had it read as the request's — so a controller
    // staging a transport file could flip master_enable, or a session name
    // could decide the activation mode (2026-09-04 audit).
    Fixture fixture;
    REQUIRE(fixture.start());
    const std::string staged = base() + "/single/receivers/" + kReceiverId + "/staged";
    const std::string data =
        "v=0\r\ns=\"master_enable\": false, \"mode\": \"activate_immediate\", "
        "\"destination_port\": 9999\r\n";
    const std::string file = R"("transport_file":{"type":"application/sdp","data":")" +
                             jsonEscape(data) + "\"}";

    CHECK(fixture.server.route("PATCH", staged, "{" + file + "}").status == 200);
    CHECK(fixture.patches.empty());

    CHECK(fixture.server
              .route("PATCH", staged,
                     "{" + file + R"(,"activation":{"mode":"activate_immediate"}})")
              .status == 200);
    REQUIRE(fixture.patches.size() == 1);
    const ConnectionPatch& patch = fixture.patches[0].second;
    CHECK(patch.transportFile == std::optional<std::string>(data));
    // What the receiver had, not what the data says; the port is the file's
    // to say, and this file has none.
    CHECK(patch.masterEnable);
    CHECK_FALSE(patch.port.has_value());
}

TEST_CASE("Transport parameters are read from their own object") {
    // multicast_ip and friends belong to transport_params, not to the body:
    // a same-named field elsewhere is not the one that addresses the stream.
    Fixture fixture;
    REQUIRE(fixture.start());
    const std::string staged = base() + "/single/receivers/" + kReceiverId + "/staged";

    CHECK(fixture.server
              .route("PATCH", staged,
                     R"({"multicast_ip":"239.69.0.8",)"
                     R"("activation":{"mode":"activate_immediate"}})")
              .status == 400);
    CHECK(fixture.patches.empty());

    CHECK(fixture.server
              .route("PATCH", staged,
                     R"({"transport_file":{"data":"v=0\r\n","type":"application/sdp"},)"
                     R"("transport_params":[{"multicast_ip":"239.69.0.7",)"
                     R"("destination_port":5006}],)"
                     R"("activation":{"mode":"activate_immediate"}})")
              .status == 200);
    REQUIRE(fixture.patches.size() == 1);
    CHECK(fixture.patches[0].second.multicastAddress.value_or("") == "239.69.0.7");
    CHECK(fixture.patches[0].second.port.value_or(0) == 5006);
}

TEST_CASE("A receiver patched onto another group listens to who sends there") {
    const auto filtersAfter = [](const ConnectionPatch& patch) {
        SDPSession session = *SDPParser::parseString(
            kSDP + "a=source-filter: incl IN IP4 239.69.0.1 192.168.0.16\r\n");
        patchAddresses(session, patch);
        std::string filters;
        for (const SDPSourceFilter& filter : session.sourceFilters) filters += filter.toString() + ";";
        return session.connectionAddress + " " + filters;
    };

    ConnectionPatch patch;
    CHECK(filtersAfter(patch) == "239.69.0.1 incl IN IP4 239.69.0.1 192.168.0.16;");
    patch.multicastAddress = "239.69.0.1";   // where it is already
    CHECK(filtersAfter(patch) == "239.69.0.1 incl IN IP4 239.69.0.1 192.168.0.16;");
    patch.multicastAddress = "239.69.0.7";
    CHECK(filtersAfter(patch) == "239.69.0.7 ");
    patch.sourceAddress = "10.0.0.35";
    CHECK(filtersAfter(patch) == "239.69.0.7 incl IN IP4 239.69.0.7 10.0.0.35;");
    patch.sourceAddress = "";
    CHECK(filtersAfter(patch) == "239.69.0.7 ");
}

TEST_CASE("The source a controller names reaches the driver") {
    const auto patchFor = [](const std::string& leg) {
        ConnectionPatch taken;
        ConnectionAPIServer api{0};
        REQUIRE(api.start([] { return std::vector<ConnectionSender>{}; },
                          [] {
                              ConnectionReceiver receiver = testReceiver();
                              receiver.sdp = kSDP +
                                  "a=source-filter: incl IN IP4 239.69.0.1 192.168.0.16\r\n";
                              return std::vector<ConnectionReceiver>{receiver};
                          },
                          [&taken](const std::string&, const ConnectionPatch& patch) {
                              taken = patch;
                              return true;
                          }));
        REQUIRE(api.route("PATCH", base() + "/single/receivers/" + kReceiverId + "/staged",
                          R"({"transport_params":[)" + leg +
                              R"(],"activation":{"mode":"activate_immediate"}})")
                    .status == 200);
        return taken;
    };

    const ConnectionPatch moved = patchFor(R"({"multicast_ip":"239.69.0.7"})");
    CHECK(moved.multicastAddress.value_or("") == "239.69.0.7");
    CHECK(moved.transportFile.value_or("a=source-filter").find("a=source-filter") ==
          std::string::npos);
    // Not said is neither a source nor "any".
    CHECK_FALSE(moved.sourceAddress.has_value());
    CHECK_FALSE(moved.sourceAuto);

    const ConnectionPatch named =
        patchFor(R"({"multicast_ip":"239.69.0.7","source_ip":"10.0.0.35"})");
    CHECK(named.sourceAddress == std::optional<std::string>("10.0.0.35"));
    CHECK_FALSE(named.sourceAuto);
    CHECK(patchFor(R"({"source_ip":null})").sourceAddress == std::optional<std::string>(""));

    const ConnectionPatch released = patchFor(R"({"source_ip":"auto"})");
    CHECK(released.sourceAuto);
    CHECK_FALSE(released.sourceAddress.has_value());
}

TEST_CASE("The answer to \"auto\" does not name the source it let go of") {
    // The driver as it is: what it lists is what the last patch left.
    SDPSession taking = *SDPParser::parseString(
        kSDP + "a=source-filter: incl IN IP4 239.69.0.1 192.168.0.16\r\n");
    ConnectionAPIServer api{0};
    REQUIRE(api.start([] { return std::vector<ConnectionSender>{}; },
                      [&taking] {
                          ConnectionReceiver receiver = testReceiver();
                          receiver.multicastAddress = taking.connectionAddress;
                          receiver.sdp = SDPParser::generateReceived(taking);
                          receiver.sourceChosen = taking.sourceChosen;
                          return std::vector<ConnectionReceiver>{receiver};
                      },
                      [&taking](const std::string&, const ConnectionPatch& patch) {
                          taking = *patchedReceiver(taking, patch);
                          return true;
                      }));
    const auto answerTo = [&api](const std::string& source, const std::string& file = "") {
        const std::string given =
            file.empty() ? "" : R"("transport_file":{"type":"application/sdp","data":")" +
                                    jsonEscape(file) + "\"},";
        const auto reply = api.route(
            "PATCH", base() + "/single/receivers/" + kReceiverId + "/staged",
            "{" + given + R"("transport_params":[{"source_ip":)" + source +
                R"(}],"activation":{"mode":"activate_immediate"}})");
        CHECK(reply.status == 200);
        CHECK(reply.body.find("\"mode\":\"activate_immediate\"") != std::string::npos);
        const auto active =
            api.route("GET", base() + "/single/receivers/" + kReceiverId + "/active", "").body;
        const auto sourceIn = [](const std::string& body) {
            const size_t at = body.find("\"source_ip\":");
            return body.substr(at + 12, body.find_first_of(",}", at) - at - 12);
        };
        CHECK(sourceIn(active) == sourceIn(reply.body));
        return sourceIn(reply.body);
    };

    // Named by the sender, it is what the device chooses.
    CHECK(answerTo("\"auto\"") == "\"192.168.0.16\"");
    CHECK(answerTo("\"10.0.0.35\"") == "\"10.0.0.35\"");
    CHECK(taking.sourceChosen);
    CHECK(answerTo("\"auto\"") == "null");
    CHECK_FALSE(taking.sourceChosen);
    CHECK(taking.sourceFilters.empty());

    // Any source is a choice too, and to let go of it changes no file.
    CHECK(answerTo("null") == "null");
    CHECK(taking.sourceChosen);
    CHECK(answerTo("\"auto\"") == "null");
    CHECK_FALSE(taking.sourceChosen);

    // The listed file handed back with "auto", another version of it, or with
    // other line ends: the source in it is still the choice.
    for (const bool otherVersion : {true, false}) {
        CAPTURE(otherVersion);
        REQUIRE(answerTo("\"10.0.0.35\"") == "\"10.0.0.35\"");
        SDPSession listed = taking;
        if (otherVersion) ++listed.sessionVersion;
        std::string file = SDPParser::generateReceived(listed);
        if (!otherVersion) file.erase(std::remove(file.begin(), file.end(), '\r'), file.end());
        CHECK(answerTo("\"auto\"", file) == "null");
        CHECK_FALSE(taking.sourceChosen);
        CHECK(taking.sourceFilters.empty());
    }

    // The sender's own file: the choice goes and the source it names stays.
    REQUIRE(answerTo("\"10.0.0.35\"") == "\"10.0.0.35\"");
    CHECK(answerTo("\"auto\"",
                   kSDP + "a=source-filter: incl IN IP4 239.69.0.1 192.168.0.16\r\n") ==
          "\"192.168.0.16\"");
    CHECK_FALSE(taking.sourceChosen);
    REQUIRE(taking.sourceFilters.size() == 1);
    CHECK(taking.sourceFilters.front().toString() == "incl IN IP4 239.69.0.1 192.168.0.16");
}

TEST_CASE("A source a controller chose lasts until it is let go of") {
    const std::string filter = "a=source-filter: incl IN IP4 239.69.0.1 ";
    SDPSession chosen = *SDPParser::parseString(kSDP);
    ConnectionPatch choice;
    choice.sourceAddress = "10.0.0.35";
    patchAddresses(chosen, choice);
    REQUIRE(chosen.sourceChosen);

    // The file the receiver listed, handed back with nothing said of a source.
    ConnectionPatch patch;
    patch.transportFile = SDPParser::generateReceived(chosen);
    auto taken = patchedReceiver(chosen, patch);
    REQUIRE(taken);
    CHECK(taken->sourceChosen);
    CHECK(taken->sourceAddress == "10.0.0.35");

    // With "auto" the choice is gone, with that file and without one.
    patch.sourceAuto = true;
    for (int withFile = 1; withFile >= 0; --withFile) {
        CAPTURE(withFile);
        if (withFile == 0) patch.transportFile.reset();
        taken = patchedReceiver(chosen, patch);
        REQUIRE(taken);
        CHECK_FALSE(taken->sourceChosen);
        CHECK(taken->sourceAddress.empty());
        CHECK(taken->sourceFilters.empty());
    }
    // Who the sender itself names is nobody's choice, and stays.
    patch.transportFile = kSDP + filter + "192.168.0.16\r\n";
    CHECK(patchedReceiver(chosen, patch)->sourceAddress == "192.168.0.16");
    CHECK_FALSE(patchedReceiver(chosen, patch)->sourceChosen);

    CHECK_FALSE(patchedReceiver(chosen, ConnectionPatch{.transportFile = "v=0\r\n"}).has_value());
}

TEST_CASE("Any source, chosen for one sender, is not chosen for another") {
    SDPSession any = *SDPParser::parseString(kSDP);
    any.sourceChosen = true;
    ConnectionPatch patch;
    patch.transportFile = kSDP;
    CHECK(patchedReceiver(any, patch)->sourceChosen);

    std::string other = kSDP;
    other.replace(other.find("192.168.0.16"), 12, "192.168.0.17");
    patch.transportFile = other;
    CHECK_FALSE(patchedReceiver(any, patch)->sourceChosen);
}

TEST_CASE("A header name is matched whatever its case") {
    // HTTP header names are case-insensitive (RFC 9110 5.1). Matching only
    // "Content-Length:" meant a body from a client that lowercases its
    // headers was never waited for, so a PATCH could be served with a
    // truncated body.
    Fixture fixture;
    REQUIRE(fixture.start());

    // With an activation: a PATCH that only stages is stored and not applied,
    // so nothing would reach the driver and this case would prove nothing
    // about the header it is here to test.
    const std::string body =
        "{ \"master_enable\": false, \"activation\": { \"mode\": \"activate_immediate\" } }";
    std::ostringstream request;
    request << "PATCH " << base() << "/single/receivers/" << kReceiverId << "/staged HTTP/1.1\r\n"
            << "host: 127.0.0.1\r\n"
            << "content-type: application/json\r\n"
            << "content-length: " << body.size() << "\r\n\r\n"
            << body;

    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(fd >= 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(fixture.server.boundPort());
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    REQUIRE(::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    const std::string text = request.str();
    REQUIRE(::send(fd, text.data(), text.size(), 0) == static_cast<ssize_t>(text.size()));

    char answer[1024];
    const ssize_t got = ::recv(fd, answer, sizeof(answer) - 1, 0);
    ::close(fd);
    REQUIRE(got > 0);
    answer[got] = '\0';
    CHECK(std::string(answer).find("200 OK") != std::string::npos);

    REQUIRE(fixture.patches.size() == 1);
    CHECK_FALSE(fixture.patches[0].second.masterEnable);
}

TEST_CASE("The same answers come back over a real socket") {
    Fixture fixture;
    REQUIRE(fixture.start());
    REQUIRE(fixture.server.isRunning());
    REQUIRE(fixture.server.boundPort() != 0);

    HTTPClient client("127.0.0.1", fixture.server.boundPort());

    const HTTPResponse senders = client.get(base() + "/single/senders/");
    CHECK(senders.status == 200);
    CHECK(senders.body.find(kSenderId) != std::string::npos);

    const HTTPResponse file =
        client.get(base() + "/single/senders/" + kSenderId + "/transportfile/");
    CHECK(file.status == 200);
    CHECK(file.body == kSDP);

    const HTTPResponse patched =
        client.perform("PATCH", base() + "/single/receivers/" + kReceiverId + "/staged/",
                       R"({"master_enable":false,"activation":{"mode":"activate_immediate"}})",
                       "application/json");
    CHECK(patched.status == 200);
    REQUIRE(fixture.patches.size() == 1);
    CHECK_FALSE(fixture.patches[0].second.masterEnable);

    const HTTPResponse missing = client.get(base() + "/single/receivers/nope/staged/");
    CHECK(missing.status == 404);

    // The control href is what the IS-04 device advertises, and it has to
    // name the port that was actually bound.
    CHECK(fixture.server.controlHref("studio.local") ==
          "http://studio.local:" + std::to_string(fixture.server.boundPort()) +
              "/x-nmos/connection/v1.1/");

    fixture.server.stop();
    CHECK_FALSE(fixture.server.isRunning());
}

TEST_CASE("A patch that does not come whole changes nothing") {
    std::atomic<int> patched{0};
    ConnectionAPIServer server(0);
    REQUIRE(server.start([] { return std::vector<ConnectionSender>{}; },
                         [] { return std::vector<ConnectionReceiver>{testReceiver()}; },
                         [&patched](const std::string&, const ConnectionPatch&) {
                             ++patched;
                             return true;
                         }));
    // What is there of the body is a whole patch already.
    const std::string body = R"({"master_enable":false,)"
                             R"("activation":{"mode":"activate_immediate"}})";
    const std::string patch = "PATCH " + base() + "/single/receivers/" + kReceiverId +
                              "/staged HTTP/1.1\r\nContent-Length: ";
    const auto answered = [&](const std::string& length, const std::string& sent,
                              const std::string& end = "\r\n") {
        const std::string answer =
            TestSupport::askOnce(server.boundPort(), patch + length + end + end + sent);
        return answer.substr(0, answer.find("\r\n"));
    };
    CHECK(answered(std::to_string(body.size() + 1), body) == "HTTP/1.1 408 Request Timeout");
    CHECK(answered("70000", body) == "HTTP/1.1 413 Content Too Large");
    CHECK(answered("-1", body) == "HTTP/1.1 400 Bad Request");
    CHECK(answered("soon", body) == "HTTP/1.1 400 Bad Request");
    // More than any socket holds: the answer gets there all the same.
    constexpr size_t kLong = 8 * 1024 * 1024;
    CHECK(answered(std::to_string(kLong), std::string(kLong, 'x')) ==
          "HTTP/1.1 413 Content Too Large");
    CHECK(patched.load() == 0);
    CHECK(answered(std::to_string(body.size()), body) == "HTTP/1.1 200 OK");
    CHECK(answered(std::to_string(body.size()), body, "\n") == "HTTP/1.1 200 OK");
    CHECK(patched.load() == 2);
}

TEST_CASE("An escaped path is the same path, and reaches nothing else") {
    Fixture fixture;  // whose senders are not to be patched
    REQUIRE(fixture.start());
    const auto status = [&](const std::string& method, const std::string& path) {
        return HTTPClient("127.0.0.1", fixture.server.boundPort()).perform(method, path).status;
    };
    // RFC 3986 sec 2.1: "%36" is "6", and "%73" is "s".
    const std::string receivers = base() + "/single/receivers/";
    CHECK(status("GET", receivers + "%36" + kReceiverId.substr(1) + "/staged") == 200);
    const std::string sender = base() + "/single/senders/" + kSenderId;
    CHECK(status("PATCH", sender + "/staged") == 501);
    CHECK(status("PATCH", sender + "/%73taged") == 501);
    // An escaped slash separates nothing, and dots lead nowhere.
    CHECK(status("GET", base() + "/single%2Freceivers/" + kReceiverId + "/staged") == 404);
    CHECK(status("GET", receivers + "%2E%2E/receivers/" + kReceiverId + "/staged") == 404);
    CHECK(status("GET", receivers + "../receivers/" + kReceiverId + "/staged") == 404);
}

TEST_CASE("A client that leaves or does not read ends nothing") {
    const auto after = [](bool (*client)(uint16_t, const std::string&)) {
        return TestSupport::inOwnProcess([client] {
            ConnectionAPIServer server(0);
            const bool started = server.start(
                [] {
                    ConnectionSender sender = testSender();
                    sender.sdp.assign(TestSupport::kLongAnswer, 'a');
                    return std::vector<ConnectionSender>{sender};
                },
                [] { return std::vector<ConnectionReceiver>{}; },
                [](const std::string&, const ConnectionPatch&) { return true; });
            return started && client(server.boundPort(), "GET " + base() + "/single/senders/" +
                                                             kSenderId +
                                                             "/transportfile HTTP/1.1\r\n\r\n");
        });
    };
    CHECK(after(TestSupport::outlivesAClientThatLeaves) == "");
    CHECK(after(TestSupport::servesBesideAClientThatNeverReads) == "");
}

TEST_CASE("paths outside the connection API go to the fallback router") {
    ConnectionAPIServer server(0);
    CHECK(server.route("GET", "/x-nmos/node/v1.3/self", "").status == 404);
    CHECK(server.route("GET", "/x-nmos/", "").body == "[\"connection/\"]");

    server.setFallbackRouter([](const std::string& method, const std::string& path,
                                const std::string&) {
        return ConnectionAPIServer::Reply{200, "text/plain", method + " " + path};
    });
    const auto reply = server.route("GET", "/x-nmos/node/v1.3/self", "");
    CHECK(reply.status == 200);
    CHECK(reply.body == "GET /x-nmos/node/v1.3/self");
    CHECK(server.route("GET", "/x-nmos/", "").body == "[\"connection/\", \"node/\"]");
    CHECK(server.route("GET", "/x-nmos", "").body == "[\"connection/\", \"node/\"]");
    // The Connection API itself is untouched.
    CHECK(server.route("GET", "/x-nmos/connection/v1.1/", "").body ==
          "[\"bulk/\",\"single/\"]");
}
