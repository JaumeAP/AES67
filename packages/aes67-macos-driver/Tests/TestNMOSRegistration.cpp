//
// TestNMOSRegistration.cpp
// AES67 macOS Driver
//
// Registering with an NMOS registry, against a registry that is a socket
// in this test rather than a broadcast plant.
//
// The point of a registry is that a controller reads it instead of
// probing the network, so what matters is what this driver actually PUTS
// there: the right endpoint, a body a registry will accept, and a
// heartbeat that keeps the entry alive. Each of those is checked by
// reading the requests off the wire.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "Driver/DebugLog.h"
#include "NetworkEngine/Discovery/NMOSRegistrationClient.h"
#include "support/FakeRegistry.h"

#include <fstream>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace AES67;
using AES67::Testing::answer;
using AES67::Testing::FakeRegistry;

namespace {

NMOSNodeInfo testNode() {
    NMOSNodeInfo node;
    node.id = "8c4a5f2e-0000-4000-8000-000000000001";
    node.label = "Studio Mac";
    node.hostname = "studio.local";
    return node;
}

} // namespace

TEST_CASE("The Endpoints Are The Ones IS-04 Names") {
    CHECK(NMOSRegistrationClient::registrationPath("v1.3") ==
          "/x-nmos/registration/v1.3/resource");
    CHECK(NMOSRegistrationClient::healthPath("v1.3", "abc") ==
          "/x-nmos/registration/v1.3/health/nodes/abc");
}

TEST_CASE("The Body Is A Node Resource") {
    const std::string body =
        NMOSRegistrationClient::buildRegistrationBody(testNode(), 1756000000, 250);

    CHECK(body.find("\"type\": \"node\"") != std::string::npos);
    CHECK(body.find("\"id\": \"8c4a5f2e-0000-4000-8000-000000000001\"") != std::string::npos);
    CHECK(body.find("\"label\": \"Studio Mac\"") != std::string::npos);
    CHECK(body.find("\"hostname\": \"studio.local\"") != std::string::npos);
    // The version orders updates to a resource, and its shape is
    // "<seconds>:<nanoseconds>".
    CHECK(body.find("\"version\": \"1756000000:250\"") != std::string::npos);
    // A clock this node really has, not one it wishes it had.
    CHECK(body.find("\"ref_type\": \"internal\"") != std::string::npos);
}

TEST_CASE("A Label With A Quote In It Does Not Break The Body") {
    NMOSNodeInfo node = testNode();
    node.label = "Studio \"B\"";
    const std::string body = NMOSRegistrationClient::buildRegistrationBody(node, 1, 0);
    CHECK(body.find("\"label\": \"Studio \\\"B\\\"\"") != std::string::npos);
}

namespace {

/// How many lines of the driver's log end with `text`.
size_t logged(const std::string& text) {
    std::ifstream log(AES67::Debug::GetLogPath());
    size_t count = 0;
    for (std::string line; std::getline(log, line);) {
        if (line.size() >= text.size() &&
            line.compare(line.size() - text.size(), text.size(), text) == 0) {
            ++count;
        }
    }
    return count;
}

} // namespace

TEST_CASE("Why A Registry Refused The Node Is Logged When It Changes") {
    FakeRegistry registry(answer("500 Internal Server Error"));
    REQUIRE(registry.start());
    const std::string line = "registry at 127.0.0.1:" + std::to_string(registry.port()) +
                             " did not take the node: HTTP 500";
    const size_t before = logged(line);

    NMOSRegistrationClient client(testNode());
    NMOSRegistry where;
    where.host = "127.0.0.1";
    where.port = registry.port();
    CHECK_FALSE(client.registerWith(where));
    CHECK(logged(line) == before + 1);
    CHECK_FALSE(client.registerWith(where));
    CHECK(logged(line) == before + 1);

    // With no registry to ask, the reason of the last one does not stay.
    CHECK_FALSE(client.registerWith(NMOSRegistry{}));
    CHECK(client.lastRefusal() == "there is no registry to register with");
    registry.stop();
}

TEST_CASE("Registration Posts The Node And Reads The Answer") {
    SUBCASE("201 is a new registration") {
        FakeRegistry registry(answer("201 Created"));
        REQUIRE(registry.start());

        NMOSRegistrationClient client(testNode());
        NMOSRegistry where{"127.0.0.1", registry.port(), "v1.3"};
        CHECK(client.registerWith(where));
        CHECK(client.isRegistered());

        const auto requests = registry.requests();
        REQUIRE(requests.size() == 1);
        CHECK(requests[0].find("POST /x-nmos/registration/v1.3/resource") == 0);
        CHECK(requests[0].find("Content-Type: application/json") != std::string::npos);
        CHECK(requests[0].find("\"type\": \"node\"") != std::string::npos);
    }

    SUBCASE("200 is a stale copy the registry still holds, and it goes") {
        // IS-04 sec 4.2: a 200 says the registry already knows this id, and
        // what it knows may be the remains of a node that never went away
        // cleanly. The node deletes that and registers again from nothing.
        // Simply accepting the 200 left the registry serving whatever it had.
        FakeRegistry registry({answer("200 OK"), answer("204 No Content"), answer("201 Created")},
                              answer("201 Created"));
        REQUIRE(registry.start());

        NMOSRegistrationClient client(testNode());
        CHECK(client.registerWith({"127.0.0.1", registry.port(), "v1.3"}));

        const auto requests = registry.requests();
        REQUIRE(requests.size() == 3);
        CHECK(requests[0].find("POST /x-nmos/registration/v1.3/resource") == 0);
        CHECK(requests[1].find("DELETE /x-nmos/registration/v1.3/resource/nodes/") == 0);
        CHECK(requests[2].find("POST /x-nmos/registration/v1.3/resource") == 0);
    }

    SUBCASE("a 200 whose re-registration does not take leaves us unregistered") {
        FakeRegistry registry(answer("200 OK"));
        REQUIRE(registry.start());

        NMOSRegistrationClient client(testNode());
        CHECK_FALSE(client.registerWith({"127.0.0.1", registry.port(), "v1.3"}));
        CHECK_FALSE(client.isRegistered());
    }

    SUBCASE("a registry that refuses leaves us unregistered") {
        FakeRegistry registry({answer("426 Upgrade Required")}, answer("201 Created"));
        REQUIRE(registry.start());

        NMOSRegistrationClient client(testNode());
        const NMOSRegistry where{"127.0.0.1", registry.port(), "v1.3"};
        CHECK_FALSE(client.registerWith(where));
        CHECK_FALSE(client.isRegistered());
        CHECK(client.lastRefusal() == "HTTP 426");
        CHECK(client.registerWith(where));
        CHECK(client.lastRefusal() == "");
    }

    SUBCASE("a registry that answers in chunks has taken it") {
        FakeRegistry registry("HTTP/1.1 201 Created\r\nTransfer-Encoding: chunked\r\n\r\n"
                              "2\r\n{}\r\n0\r\n\r\n");
        REQUIRE(registry.start());

        NMOSRegistrationClient client(testNode());
        CHECK(client.registerWith({"127.0.0.1", registry.port(), "v1.3"}));
    }

    SUBCASE("no registry there at all is a false, not a wait") {
        NMOSRegistrationClient client(testNode());
        CHECK_FALSE(client.registerWith({"127.0.0.1", 1, "v1.3"}));
        CHECK(client.lastRefusal().find("cannot connect") != std::string::npos);
    }

    SUBCASE("a registry that was never given is refused before any socket") {
        NMOSRegistrationClient client(testNode());
        CHECK_FALSE(client.heartbeat());
        CHECK_FALSE(client.unregister());
    }
}

TEST_CASE("The Heartbeat Goes To The Node's Own Health Endpoint") {
    // 201 for the registration: a 200 would send the node off deleting itself
    // and registering again, which is a different exchange.
    FakeRegistry registry({answer("201 Created")}, answer("200 OK"));
    REQUIRE(registry.start());

    NMOSRegistrationClient client(testNode());
    REQUIRE(client.registerWith({"127.0.0.1", registry.port(), "v1.3"}));
    CHECK(client.heartbeat());

    const auto requests = registry.requests();
    REQUIRE(requests.size() == 2);
    CHECK(requests[1].find(
              "POST /x-nmos/registration/v1.3/health/nodes/"
              "8c4a5f2e-0000-4000-8000-000000000001") == 0);
}

TEST_CASE("A 404 On The Heartbeat Registers Again") {
    // What a registry answers once it has garbage-collected a node that
    // went quiet. Registering again is the documented way back in, and
    // the alternative — treating it as a failure — leaves this driver
    // invisible to every controller until it is restarted.
    FakeRegistry registry(answer("404 Not Found"));
    REQUIRE(registry.start());

    NMOSRegistrationClient client(testNode());
    client.registerWith({"127.0.0.1", registry.port(), "v1.3"});
    client.heartbeat();

    const auto requests = registry.requests();
    REQUIRE(requests.size() >= 3);
    // The first POST, the heartbeat that came back 404, and the
    // registration it triggered.
    CHECK(requests[1].find("/health/nodes/") != std::string::npos);
    CHECK(requests[2].find("POST /x-nmos/registration/v1.3/resource") == 0);
}

TEST_CASE("Registering again after a 404 says so, so the resources can follow") {
    // A registry that forgot the node forgot its device, senders and
    // receivers too, and so does one a failover reaches that never knew it.
    // Only the node goes back by itself; the owner of the resources has to
    // be told to post the rest, or they stay missing until a stream changes.
    NMOSRegistrationClient client(testNode());
    int calls = 0;
    client.onRegisteredAgain([&calls] { ++calls; });

    SUBCASE("a 404 that ends in a new registration calls it once") {
        FakeRegistry registry({answer("201 Created"), answer("404 Not Found"), answer("201 Created")},
                              answer("200 OK"));
        REQUIRE(registry.start());
        REQUIRE(client.registerWith({"127.0.0.1", registry.port(), "v1.3"}));
        CHECK(client.heartbeat());
        CHECK(calls == 1);
    }

    SUBCASE("an ordinary heartbeat does not") {
        FakeRegistry registry({answer("201 Created")}, answer("200 OK"));
        REQUIRE(registry.start());
        REQUIRE(client.registerWith({"127.0.0.1", registry.port(), "v1.3"}));
        CHECK(client.heartbeat());
        CHECK(calls == 0);
    }

    SUBCASE("a 404 whose registration fails does not") {
        FakeRegistry registry({answer("201 Created"), answer("404 Not Found")},
                              answer("500 Internal Server Error"));
        REQUIRE(registry.start());
        REQUIRE(client.registerWith({"127.0.0.1", registry.port(), "v1.3"}));
        CHECK_FALSE(client.heartbeat());
        CHECK(calls == 0);
    }
}

TEST_CASE("Unregistering Deletes The Node") {
    FakeRegistry registry(answer("204 No Content"));
    REQUIRE(registry.start());

    NMOSRegistrationClient client(testNode());
    client.registerWith({"127.0.0.1", registry.port(), "v1.3"});
    CHECK(client.unregister());
    CHECK_FALSE(client.isRegistered());

    const auto requests = registry.requests();
    REQUIRE(requests.size() == 2);
    CHECK(requests[1].find("DELETE /x-nmos/registration/v1.3/resource/nodes/"
                           "8c4a5f2e-0000-4000-8000-000000000001") == 0);
}

TEST_CASE("Stopping Without Starting Is Safe, And So Is Stopping Twice") {
    NMOSRegistrationClient client(testNode());
    client.stop();
    client.startHeartbeats();
    client.stop();
    client.stop();
}

TEST_CASE("Derived ids are stable, distinct, and version 5") {
    const std::string node = "8c4a5f2e-0000-4000-8000-000000000001";

    const std::string device = NMOSRegistrationClient::deriveId(node, "device");
    CHECK(device.size() == 36);
    CHECK(device[14] == '5');
    CHECK(std::string("89ab").find(device[19]) != std::string::npos);

    // The same input gives the same id, which is the whole point: a
    // registry keyed by fresh ids each launch accumulates copies of the
    // same stream.
    CHECK(NMOSRegistrationClient::deriveId(node, "device") == device);

    // Different names, different ids; and the same name under another
    // node is another id.
    CHECK(NMOSRegistrationClient::deriveId(node, "sender:Studio Mic 1") != device);
    CHECK(NMOSRegistrationClient::deriveId(node, "sender:Studio Mic 1") !=
          NMOSRegistrationClient::deriveId(node, "sender:Studio Mic 2"));
    CHECK(NMOSRegistrationClient::deriveId("8c4a5f2e-0000-4000-8000-000000000002", "device") !=
          device);
}

TEST_CASE("The resource bodies say what IS-04 expects") {
    NMOSSenderResource sender;
    sender.name = "Studio Mic 1";
    sender.multicastAddress = "239.69.0.1";
    sender.port = 5004;
    sender.sampleRate = 48000;
    sender.channels = 4;
    sender.encoding = "L24";

    SUBCASE("device") {
        const std::string body = NMOSRegistrationClient::buildDeviceBody(
            "dev-id", "node-id", "Studio Mac", {"snd-1"}, {"rcv-1"}, "", 1756000000, 0);
        CHECK(body.find("\"type\": \"device\"") != std::string::npos);
        CHECK(body.find("\"type\": \"urn:x-nmos:device:audio\"") != std::string::npos);
        CHECK(body.find("\"node_id\": \"node-id\"") != std::string::npos);
        CHECK(body.find("\"senders\": [\"snd-1\"]") != std::string::npos);
        CHECK(body.find("\"receivers\": [\"rcv-1\"]") != std::string::npos);
        // Nothing to point at, so nothing is advertised.
        CHECK(body.find("\"controls\": []") != std::string::npos);

        // And with a Connection API to point at, the control says which
        // one it is: a controller reads the type to know what it can do.
        const std::string withControl = NMOSRegistrationClient::buildDeviceBody(
            "dev-id", "node-id", "Studio Mac", {"snd-1"}, {"rcv-1"},
            "http://studio.local:8080/x-nmos/connection/v1.1/", 1756000000, 0);
        CHECK(withControl.find("urn:x-nmos:control:sr-ctrl/v1.1") != std::string::npos);
        CHECK(withControl.find("http://studio.local:8080/x-nmos/connection/v1.1/") !=
              std::string::npos);
    }

    SUBCASE("source names its channels") {
        const std::string body = NMOSRegistrationClient::buildSourceBody(
            "src-id", "dev-id", sender, 1756000000, 0);
        CHECK(body.find("\"format\": \"urn:x-nmos:format:audio\"") != std::string::npos);
        CHECK(body.find("\"device_id\": \"dev-id\"") != std::string::npos);
        CHECK(body.find("\"clock_name\": \"clk0\"") != std::string::npos);
        CHECK(body.find("Channel 1") != std::string::npos);
        CHECK(body.find("Channel 4") != std::string::npos);
        CHECK(body.find("Channel 5") == std::string::npos);
    }

    SUBCASE("flow carries the media type and the depth that goes with it") {
        const std::string l24 = NMOSRegistrationClient::buildFlowBody(
            "flow-id", "src-id", "dev-id", sender, 1756000000, 0);
        CHECK(l24.find("\"media_type\": \"audio/L24\"") != std::string::npos);
        CHECK(l24.find("\"bit_depth\": 24") != std::string::npos);
        CHECK(l24.find("\"numerator\": 48000") != std::string::npos);

        sender.encoding = "L16";
        const std::string l16 = NMOSRegistrationClient::buildFlowBody(
            "flow-id", "src-id", "dev-id", sender, 1756000000, 0);
        CHECK(l16.find("\"media_type\": \"audio/L16\"") != std::string::npos);
        CHECK(l16.find("\"bit_depth\": 16") != std::string::npos);
    }

    SUBCASE("sender names its flow and admits it has no HTTP manifest") {
        const std::string body = NMOSRegistrationClient::buildSenderBody(
            "snd-id", "flow-id", "dev-id", sender, 1756000000, 0);
        CHECK(body.find("\"flow_id\": \"flow-id\"") != std::string::npos);
        CHECK(body.find("\"transport\": \"urn:x-nmos:transport:rtp.mcast\"") !=
              std::string::npos);
        // The SDP is served over RTSP DESCRIBE, and manifest_href names an
        // HTTP URL: null beats pointing at something that will 404.
        CHECK(body.find("\"manifest_href\": null") != std::string::npos);
    }

    SUBCASE("receiver advertises what the RTP path can decode") {
        NMOSReceiverResource receiver;
        receiver.name = "Desk Return";
        receiver.active = true;
        const std::string body = NMOSRegistrationClient::buildReceiverBody(
            "rcv-id", "dev-id", receiver, 1756000000, 0);
        CHECK(body.find("\"media_types\": [\"audio/L16\", \"audio/L24\"]") !=
              std::string::npos);
    }

    SUBCASE("a receiver's subscription follows IS-05's master_enable, not stream existence") {
        // A receive stream can exist -- `active` above -- and still have
        // been switched off by a controller without being torn down.
        // Reporting the resource itself as always subscribed once a stream
        // exists is a lie the driver used to tell every registry: fixed to
        // read masterEnable/subscribedSenderId, which the caller now reads
        // from the real Connection API rather than assuming from existence.
        NMOSReceiverResource switchedOff;
        switchedOff.name = "Desk Return";
        switchedOff.active = true;         // a stream exists
        switchedOff.masterEnable = false;  // but a controller turned it off
        const std::string offBody = NMOSRegistrationClient::buildReceiverBody(
            "rcv-id", "dev-id", switchedOff, 1756000000, 0);
        CHECK(offBody.find("\"active\": false") != std::string::npos);
        CHECK(offBody.find("\"sender_id\": null") != std::string::npos);

        NMOSReceiverResource connected;
        connected.name = "Desk Return";
        connected.active = true;
        connected.masterEnable = true;
        connected.subscribedSenderId = "5cd71600-d803-50aa-a55c-d2489b9545e9";
        const std::string onBody = NMOSRegistrationClient::buildReceiverBody(
            "rcv-id", "dev-id", connected, 1756000000, 0);
        CHECK(onBody.find("\"active\": true") != std::string::npos);
        CHECK(onBody.find("\"sender_id\": \"5cd71600-d803-50aa-a55c-d2489b9545e9\"") !=
              std::string::npos);
    }

    SUBCASE("a sender's subscription follows IS-05's master_enable and receiver_id") {
        // buildSenderData used to hard-code "active": true unconditionally
        // -- a sender a controller switched off went on reporting itself
        // subscribed. sender.masterEnable defaults to true, matching that
        // old behavior for a caller with no Connection API to ask; a real
        // one overrides it.
        NMOSSenderResource idle = sender;
        idle.masterEnable = true;
        const std::string idleBody = NMOSRegistrationClient::buildSenderBody(
            "snd-id", "flow-id", "dev-id", idle, 1756000000, 0);
        CHECK(idleBody.find("\"active\": true") != std::string::npos);
        CHECK(idleBody.find("\"receiver_id\": null") != std::string::npos);

        NMOSSenderResource offSender = sender;
        offSender.masterEnable = false;
        const std::string offBody = NMOSRegistrationClient::buildSenderBody(
            "snd-id", "flow-id", "dev-id", offSender, 1756000000, 0);
        CHECK(offBody.find("\"active\": false") != std::string::npos);

        NMOSSenderResource connectedSender = sender;
        connectedSender.masterEnable = true;
        connectedSender.subscribedReceiverId = "9e6a9c9e-7f8c-4b2a-9e8e-1a2b3c4d5e6f";
        const std::string connectedBody = NMOSRegistrationClient::buildSenderBody(
            "snd-id", "flow-id", "dev-id", connectedSender, 1756000000, 0);
        CHECK(connectedBody.find(
                  "\"receiver_id\": \"9e6a9c9e-7f8c-4b2a-9e8e-1a2b3c4d5e6f\"") !=
              std::string::npos);
    }
}

TEST_CASE("A sync posts the whole tree, and the next one takes away what went") {
    FakeRegistry registry(answer("201 Created"));
    REQUIRE(registry.start());

    NMOSRegistrationClient client(testNode());
    REQUIRE(client.registerWith({"127.0.0.1", registry.port(), "v1.3"}));

    NMOSSenderResource first;
    first.name = "Studio Mic 1";
    first.channels = 2;
    NMOSSenderResource second;
    second.name = "Studio Mic 2";
    second.channels = 2;
    NMOSReceiverResource receiver;
    receiver.name = "Desk Return";

    CHECK(client.syncResources({first, second}, {receiver}));

    auto requests = registry.requests();
    // The node, the device, source/flow/sender twice, and the receiver:
    // nine in all, with the device before anything it names.
    REQUIRE(requests.size() == 9);
    CHECK(requests[1].find("\"type\": \"device\"") != std::string::npos);
    CHECK(requests[2].find("\"type\": \"source\"") != std::string::npos);
    CHECK(requests[3].find("\"type\": \"flow\"") != std::string::npos);
    CHECK(requests[4].find("\"type\": \"sender\"") != std::string::npos);
    CHECK(requests[5].find("\"type\": \"source\"") != std::string::npos);
    CHECK(requests[8].find("\"type\": \"receiver\"") != std::string::npos);

    // One stream goes away: what the registry still holds for it has to
    // go with it, or a controller is sent after a stream nobody sends.
    CHECK(client.syncResources({first}, {receiver}));

    requests = registry.requests();
    std::string deletes;
    for (const std::string& request : requests) {
        if (request.rfind("DELETE ", 0) == 0) deletes += request.substr(0, request.find(' ', 7));
    }
    CHECK(deletes.find("/sources/") != std::string::npos);
    CHECK(deletes.find("/flows/") != std::string::npos);
    CHECK(deletes.find("/senders/") != std::string::npos);
    // The receiver stayed, so nothing of it was removed.
    CHECK(deletes.find("/receivers/") == std::string::npos);
}

TEST_CASE("A 200 on a resource, not just the node, deletes and reposts") {
    // postResource() used to accept 200 the same as 201, unlike postNode()'s
    // identical concern (IS-04 sec 4.2: a 200 may be a stale copy the
    // registry already holds). syncResources() re-POSTs every resource with
    // the same deterministic id on every call, so once a device resource
    // exists, changing it -- here, nothing has to change; the registry is
    // simply scripted to answer as if it already held one -- got 200 back
    // and the registry kept serving whatever it had.
    FakeRegistry registry({
        answer("201 Created"),  // node
        answer("200 OK"),       // device: "I already have this"
        answer("204 No Content"),  // device DELETE
        answer("201 Created"),  // device re-POST
    }, answer("201 Created"));  // source, flow, sender: nothing special
    REQUIRE(registry.start());

    NMOSRegistrationClient client(testNode());
    REQUIRE(client.registerWith({"127.0.0.1", registry.port(), "v1.3"}));

    NMOSSenderResource sender;
    sender.name = "Studio Mic 1";
    CHECK(client.syncResources({sender}, {}));

    const auto requests = registry.requests();
    // node, device (200), device DELETE, device (re-POST 201), source, flow,
    // sender: seven.
    REQUIRE(requests.size() == 7);
    CHECK(requests[1].find("\"type\": \"device\"") != std::string::npos);
    CHECK(requests[2].find("DELETE /x-nmos/registration/v1.3/resource/devices/") == 0);
    CHECK(requests[3].find("\"type\": \"device\"") != std::string::npos);
    CHECK(requests[4].find("\"type\": \"source\"") != std::string::npos);
}

TEST_CASE("Unregistering takes the tree down before the node") {
    FakeRegistry registry(answer("204 No Content"));
    REQUIRE(registry.start());

    NMOSRegistrationClient client(testNode());
    client.registerWith({"127.0.0.1", registry.port(), "v1.3"});

    NMOSSenderResource sender;
    sender.name = "Studio Mic 1";
    client.syncResources({sender}, {});

    CHECK(client.unregister());

    const auto requests = registry.requests();
    size_t nodeDelete = 0;
    size_t senderDelete = 0;
    for (size_t i = 0; i < requests.size(); i++) {
        if (requests[i].find("DELETE") == 0 && requests[i].find("/nodes/") != std::string::npos) {
            nodeDelete = i;
        }
        if (requests[i].find("DELETE") == 0 && requests[i].find("/senders/") != std::string::npos) {
            senderDelete = i;
        }
    }
    CHECK(senderDelete > 0);
    CHECK(senderDelete < nodeDelete);
}

TEST_CASE("a registration body is the bare resource wrapped in type and data") {
    NMOSNodeInfo node;
    node.id = "0f1e2d3c-4b5a-4697-8877-665544332211";
    node.hostname = "studio-mac";
    const std::string data = NMOSRegistrationClient::buildNodeData(node, 10, 20);
    CHECK(NMOSRegistrationClient::buildRegistrationBody(node, 10, 20) ==
          NMOSRegistrationClient::wrapResource("node", data));
    CHECK(data.front() == '{');
    CHECK(data.find("\"type\": \"node\"") == std::string::npos);
    CHECK(data.find("\"id\": \"0f1e2d3c-4b5a-4697-8877-665544332211\"") != std::string::npos);
}

TEST_CASE("a node with an API port lists it as an endpoint") {
    NMOSNodeInfo node;
    node.id = "0f1e2d3c-4b5a-4697-8877-665544332211";
    node.hostname = "studio-mac";
    CHECK(NMOSRegistrationClient::buildNodeData(node, 1, 0).find("\"endpoints\": []") !=
          std::string::npos);
    node.apiHost = "192.168.1.50";
    node.apiPort = 51234;
    const std::string data = NMOSRegistrationClient::buildNodeData(node, 1, 0);
    CHECK(data.find("\"endpoints\": [{ \"host\": \"192.168.1.50\", \"port\": 51234, "
                    "\"protocol\": \"http\" }]") != std::string::npos);
}

TEST_CASE("device, source, flow, sender and receiver bodies wrap their data") {
    NMOSSenderResource sender;
    sender.name = "Mix A";
    NMOSReceiverResource receiver;
    receiver.name = "Return 1";
    const std::vector<std::string> none;
    CHECK(NMOSRegistrationClient::buildDeviceBody("d", "n", "L", none, none, "", 1, 0) ==
          NMOSRegistrationClient::wrapResource(
              "device", NMOSRegistrationClient::buildDeviceData("d", "n", "L", none, none, "", 1, 0)));
    CHECK(NMOSRegistrationClient::buildSourceBody("s", "d", sender, 1, 0) ==
          NMOSRegistrationClient::wrapResource(
              "source", NMOSRegistrationClient::buildSourceData("s", "d", sender, 1, 0)));
    CHECK(NMOSRegistrationClient::buildFlowBody("f", "s", "d", sender, 1, 0) ==
          NMOSRegistrationClient::wrapResource(
              "flow", NMOSRegistrationClient::buildFlowData("f", "s", "d", sender, 1, 0)));
    CHECK(NMOSRegistrationClient::buildSenderBody("x", "f", "d", sender, 1, 0) ==
          NMOSRegistrationClient::wrapResource(
              "sender", NMOSRegistrationClient::buildSenderData("x", "f", "d", sender, 1, 0)));
    CHECK(NMOSRegistrationClient::buildReceiverBody("r", "d", receiver, 1, 0) ==
          NMOSRegistrationClient::wrapResource(
              "receiver", NMOSRegistrationClient::buildReceiverData("r", "d", receiver, 1, 0)));
}
